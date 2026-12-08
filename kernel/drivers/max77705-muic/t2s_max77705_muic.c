// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_max77705_muic.c - MAX77705 MUIC (USB-C PDIC) driver, DP-out M4.
 *
 * Phase 3 architecture mirrors vendor max77705_usbc/pd: MUIC firmware
 * runs CC/PD engines; AP talks to it via an opcode mailbox
 * (write block to reg 0x21, response posted to reg 0x51 block and
 * signalled via UIC_INT APCmdResI). Threaded IRQ on gpa1-6 (shared
 * with PMIC/charger cell) dispatches events:
 *  - APCmdResI: opcode response available in mailbox -> wake sync waiters
 *  - PDMsgI: PD_STATUS0 event code. SRC_CAP_RECEIVED (0x0B) -> fetch
 *    caps (GET_SRCCAP 0x31 mailbox post), select PDO1 (SRCCAP_REQUEST
 *    0x32). Sink_PD_PSRdy_received (0x01) -> contract established.
 *  - CC_INT: log CC attach state transitions.
 * Poll work remains as a slow fallback/status dump.
 *
 * Register map/opcodes: vendor max77705.h / max77705_usbc.c.
 * See docs/DP_OUT.md.
 */
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#define MUIC_HW_REV		0x00
#define MUIC_FW_REV		0x01
#define MUIC_UIC_INT		0x02
#define MUIC_CC_INT		0x03
#define MUIC_PD_INT		0x04
#define MUIC_VDM_INT		0x05
#define MUIC_USBC_STATUS1	0x06
#define MUIC_USBC_STATUS2	0x07
#define MUIC_BC_STATUS		0x08
#define MUIC_FW_MINOR		0x09
#define MUIC_CC_STATUS0		0x0a
#define MUIC_CC_STATUS1		0x0b
#define MUIC_PD_STATUS0		0x0c
#define MUIC_PD_STATUS1		0x0d
#define MUIC_UIC_INT_M		0x0e
#define MUIC_CC_INT_M		0x0f
#define MUIC_PD_INT_M		0x10
#define MUIC_VDM_INT_M		0x11
#define MUIC_OPCODE_READ	0x51
#define MUIC_OPCODE_BLOCK	33

#define MUIC_UIC_APCMDRESI	BIT(7)
#define MUIC_PD_PDMSG		BIT(7)

#define MUIC_OP_GET_SRCCAP	0x31
#define MUIC_OP_SRCCAP_REQUEST	0x32
#define MUIC_OP_SET_SRCCAP	0x33
#define MUIC_OP_SET_SNKCAP	0x2e
#define MUIC_OP_SET_ALTERNATEMODE 0x55
#define MUIC_OP_DETECT_SHORT	0x56
#define MUIC_OP_CCCTRL1_W	0x0c

struct t2s_muic {
	struct i2c_client *i2c;
	struct mutex lock;		/* serializes opcode sync + mailbox */
	struct mutex op_lock;
	wait_queue_head_t op_wq;
	u8 op_resp[MUIC_OPCODE_BLOCK];
	u8 op_seen;
	bool src_cap_pending;
	bool contract_done;
	struct delayed_work poll_work;
	struct work_struct pd_work;
	bool use_irq;
};

static int t2s_muic_read(struct t2s_muic *m, u8 reg)
{
	return i2c_smbus_read_byte_data(m->i2c, reg);
}

static int t2s_muic_bulk_read_opcode(struct t2s_muic *m, u8 *buf)
{
	u8 reg = MUIC_OPCODE_READ;
	struct i2c_msg msgs[2] = {
		{ .addr = m->i2c->addr, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = m->i2c->addr, .flags = I2C_M_RD,
		  .len = MUIC_OPCODE_BLOCK, .buf = buf },
	};

	return i2c_transfer(m->i2c->adapter, msgs, ARRAY_SIZE(msgs));
}

/* Vendor opcode mailbox write: [reg 0x21][opcode][data...], then
 * OPCODE_WRITE_END (0x41) = 0x00. */
static int t2s_muic_opcode_write(struct t2s_muic *m, u8 opcode,
				 const u8 *data, u8 len)
{
	u8 buf[34];
	struct i2c_msg msg;
	int ret;

	if (len > 32)
		return -EINVAL;
	buf[0] = 0x21;
	buf[1] = opcode;
	memcpy(buf + 2, data, len);
	msg.addr = m->i2c->addr;
	msg.flags = 0;
	msg.len = 2 + len;
	msg.buf = buf;
	ret = i2c_transfer(m->i2c->adapter, &msg, 1);
	if (ret < 0)
		return ret;
	return i2c_smbus_write_byte_data(m->i2c, 0x41, 0x00);
}

/* Synchronous opcode: write, then wait for APCmdResI-posted response
 * with matching opcode echo (IRQ handler fills op_resp), with a
 * direct mailbox re-read as fallback on timeout. */
static int t2s_muic_opcode_sync(struct t2s_muic *m, u8 opcode,
				const u8 *data, u8 len, u8 *resp)
{
	int ret;

	mutex_lock(&m->op_lock);
	m->op_seen = 0;
	ret = t2s_muic_opcode_write(m, opcode, data, len);
	if (ret) {
		mutex_unlock(&m->op_lock);
		return ret;
	}
	/* Drop op_lock while waiting: the IRQ handler needs it to post
	 * the response. Holding it across the wait deadlocks until
	 * timeout (observed: every sync burned 3s, PD events processed
	 * seconds late -> FW HardReset). */
	mutex_unlock(&m->op_lock);
	ret = wait_event_timeout(m->op_wq, m->op_seen == opcode,
				 msecs_to_jiffies(3000));
	mutex_lock(&m->op_lock);
	if (ret > 0 || m->op_seen == opcode) {
		if (resp)
			memcpy(resp, m->op_resp, MUIC_OPCODE_BLOCK);
		ret = 0;
	} else {
		u8 buf[MUIC_OPCODE_BLOCK];

		ret = t2s_muic_bulk_read_opcode(m, buf);
		if (ret >= 0 && buf[0] == opcode) {
			if (resp)
				memcpy(resp, buf, MUIC_OPCODE_BLOCK);
			ret = 0;
		} else {
			dev_info(&m->i2c->dev, "opcode 0x%02x sync timeout (mailbox op=0x%02x)\n",
				 opcode, ret >= 0 ? buf[0] : 0xff);
			ret = -ETIMEDOUT;
		}
	}
	mutex_unlock(&m->op_lock);
	return ret;
}

static void t2s_muic_dump_status(struct t2s_muic *m, const char *tag)
{
	dev_info(&m->i2c->dev,
		 "%s HS=%02x FW=%02x.%02x U1=%02x U2=%02x BC=%02x CC0=%02x CC1=%02x PD0=%02x PD1=%02x\n",
		 tag,
		 t2s_muic_read(m, MUIC_HW_REV), t2s_muic_read(m, MUIC_FW_REV),
		 t2s_muic_read(m, MUIC_FW_MINOR),
		 t2s_muic_read(m, MUIC_USBC_STATUS1),
		 t2s_muic_read(m, MUIC_USBC_STATUS2),
		 t2s_muic_read(m, MUIC_BC_STATUS),
		 t2s_muic_read(m, MUIC_CC_STATUS0),
		 t2s_muic_read(m, MUIC_CC_STATUS1),
		 t2s_muic_read(m, MUIC_PD_STATUS0),
		 t2s_muic_read(m, MUIC_PD_STATUS1));
}

static const char *t2s_muic_op_name(u8 op)
{
	switch (op) {
	case 0x32: return "SRCCAP_REQUEST";
	case 0x30: return "CURRENT_SRCCAP";
	case 0x31: return "GET_SRCCAP";
	case 0x34: return "SEND_GET_REQUEST";
	case 0x35: return "READ_RESPONSE_GET_REQUEST";
	case 0x48: return "VDM_SET_VDM_REQ";
	case 0x4b: return "VDM_GET_VDM_RESP";
	case 0x4d: return "GET_PD_MESSAGE";
	case 0x55: return "SET_ALTERNATEMODE";
	case 0x56: return "ENABLE_DETECTING_SHORT";
	default: return "?";
	}
}

/* PD event work: SourceCap arrived -> fetch caps, select PDO1. */
static void t2s_muic_pd_work(struct work_struct *work)
{
	struct t2s_muic *m = container_of(work, struct t2s_muic, pd_work);
	u8 resp[MUIC_OPCODE_BLOCK];
	int num, ret;

	if (!m->src_cap_pending)
		return;
	m->src_cap_pending = false;

	/* FW posts GET_SRCCAP unsolicited on SourceCap receipt; use the
	 * captured post if present, else request it explicitly. */
	mutex_lock(&m->op_lock);
	if (m->op_seen == MUIC_OP_GET_SRCCAP) {
		memcpy(resp, m->op_resp, MUIC_OPCODE_BLOCK);
		ret = 0;
	} else {
		ret = -EAGAIN;
	}
	mutex_unlock(&m->op_lock);
	if (ret) {
		ret = t2s_muic_opcode_sync(m, MUIC_OP_GET_SRCCAP, NULL, 0, resp);
		if (ret) {
			dev_info(&m->i2c->dev, "GET_SRCCAP sync ret %d\n", ret);
			return;
		}
	}
	num = resp[1] >> 5;
	dev_info(&m->i2c->dev, "SRCCAPS num=%d pdos=%*ph\n", num,
		 num * 4 > 28 ? 28 : num * 4, resp + 2);
	/* resp[2..5] = PDO1 LE; 0xFF.. / all-zero = no caps cached. */
	if (num > 7 || (resp[2] == 0xff && resp[3] == 0xff)) {
		dev_info(&m->i2c->dev, "SRCCAPS empty (ff), skip select\n");
		return;
	}
	if (num > 0) {
		u8 sel = 0x01;

		ret = t2s_muic_opcode_sync(m, MUIC_OP_SRCCAP_REQUEST, &sel, 1, resp);
		dev_info(&m->i2c->dev, "SRCCAP_REQUEST select ret %d result=0x%02x\n",
			 ret, ret ? 0xff : resp[1]);
	}
}

/* Shared event dispatch: called from threaded IRQ and from poll work
 * (fallback). Reads (and thus clears) MUIC interrupt registers. */
static bool t2s_muic_dispatch(struct t2s_muic *m)
{
	int uic = t2s_muic_read(m, MUIC_UIC_INT);
	int cc = t2s_muic_read(m, MUIC_CC_INT);
	int pd = t2s_muic_read(m, MUIC_PD_INT);
	int vdm = t2s_muic_read(m, MUIC_VDM_INT);
	bool handled = false;

	if (uic < 0 && cc < 0 && pd < 0 && vdm < 0)
		return false;

	if ((pd & MUIC_PD_PDMSG)) {
		int ev = t2s_muic_read(m, MUIC_PD_STATUS0);
		int tries = 0;

		/* FW asserts PDMsgI before latching the event code;
		 * observed ev=0x00 on first read at plug-in. */
		while (ev == 0 && tries++ < 5) {
			msleep(10);
			ev = t2s_muic_read(m, MUIC_PD_STATUS0);
		}

		handled = true;
		dev_info(&m->i2c->dev, "PD event 0x%02x\n", ev);
		if (ev == 0x0b) {	/* SRC_CAP_RECEIVED */
			m->src_cap_pending = true;
			schedule_work(&m->pd_work);
		} else if (ev == 0x01) {	/* Sink_PD_PSRdy_received */
			m->contract_done = true;
			dev_info(&m->i2c->dev, "PD CONTRACT established (PS_RDY)\n");
		}
	}
	if ((uic & MUIC_UIC_APCMDRESI) || vdm) {
		u8 buf[MUIC_OPCODE_BLOCK];

		handled = true;
		msleep(20);
		if (t2s_muic_bulk_read_opcode(m, buf) >= 0) {
			mutex_lock(&m->op_lock);
			memcpy(m->op_resp, buf, MUIC_OPCODE_BLOCK);
			m->op_seen = buf[0];
			mutex_unlock(&m->op_lock);
			dev_info(&m->i2c->dev, "opcode post op=0x%02x (%s) data=%32ph\n",
				 buf[0], t2s_muic_op_name(buf[0]), buf + 1);
			wake_up(&m->op_wq);
		}
	}
	if (cc > 0 || vdm > 0 || uic > 0) {
		handled = true;
		dev_info(&m->i2c->dev, "ints UIC=%02x CC=%02x PD=%02x VDM=%02x\n",
			 uic, cc, pd, vdm);
	}
	return handled;
}

static irqreturn_t t2s_muic_irq(int irq, void *data)
{
	struct t2s_muic *m = data;

	return t2s_muic_dispatch(m) ? IRQ_HANDLED : IRQ_NONE;
}

static void t2s_muic_poll(struct work_struct *work)
{
	struct t2s_muic *m = container_of(work, struct t2s_muic, poll_work.work);

	t2s_muic_dispatch(m);
	/* Poll-dispatch always at 100ms: IRQ line delivery on this
	 * platform is unreliable (muxed EINT), mailbox posts are sticky. */
	schedule_delayed_work(&m->poll_work, msecs_to_jiffies(100));
}


static int t2s_muic_regs_show(struct seq_file *s, void *v)
{
	struct t2s_muic *m = s->private;
	static const struct { u8 reg; const char *name; } regs[] = {
		{ MUIC_HW_REV, "HW_REV" }, { MUIC_FW_REV, "FW_REV" },
		{ MUIC_UIC_INT, "UIC_INT" }, { MUIC_CC_INT, "CC_INT" },
		{ MUIC_PD_INT, "PD_INT" }, { MUIC_VDM_INT, "VDM_INT" },
		{ MUIC_USBC_STATUS1, "USBC_STATUS1" },
		{ MUIC_USBC_STATUS2, "USBC_STATUS2" },
		{ MUIC_BC_STATUS, "BC_STATUS" },
		{ MUIC_FW_MINOR, "FW_MINOR" },
		{ MUIC_CC_STATUS0, "CC_STATUS0" },
		{ MUIC_CC_STATUS1, "CC_STATUS1" },
		{ MUIC_PD_STATUS0, "PD_STATUS0" },
		{ MUIC_PD_STATUS1, "PD_STATUS1" },
		{ MUIC_UIC_INT_M, "UIC_INT_M" }, { MUIC_CC_INT_M, "CC_INT_M" },
		{ MUIC_PD_INT_M, "PD_INT_M" }, { MUIC_VDM_INT_M, "VDM_INT_M" },
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(regs); i++)
		seq_printf(s, "%s (0x%02x) = 0x%02x\n", regs[i].name, regs[i].reg,
			   t2s_muic_read(m, regs[i].reg));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_muic_regs);

/* Debugfs opcode experiment (phase 2 tool, kept for bring-up). */
static ssize_t t2s_muic_opcode_write_file(struct file *f, const char __user *ubuf,
					  size_t len, loff_t *pos)
{
	struct t2s_muic *m = f->private_data;
	char buf[128];
	u8 data[32] = { 0 };
	u8 op = 0;
	int n = 0, ret;
	char *p, *end;
	long v;

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	p = buf;
	while (n < 33 && *p) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			break;
		v = simple_strtol(p, &end, 16);
		if (end == p)
			break;
		if (n == 0)
			op = (u8)v;
		else
			data[n - 1] = (u8)v;
		n++;
		p = end;
	}
	if (n < 1)
		return -EINVAL;
	ret = t2s_muic_opcode_sync(m, op, data, n - 1, NULL);
	dev_info(&m->i2c->dev, "opcode experiment op=0x%02x len=%d ret=%d\n",
		 op, n - 1, ret);
	return ret ? ret : len;
}

static const struct file_operations t2s_muic_opcode_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_muic_opcode_write_file,
};

static int t2s_muic_probe(struct i2c_client *i2c)
{
	struct t2s_muic *m;
	struct dentry *dbg;
	int ret, irq;

	m = devm_kzalloc(&i2c->dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->i2c = i2c;
	mutex_init(&m->lock);
	mutex_init(&m->op_lock);
	init_waitqueue_head(&m->op_wq);
	INIT_DELAYED_WORK(&m->poll_work, t2s_muic_poll);
	INIT_WORK(&m->pd_work, t2s_muic_pd_work);
	i2c_set_clientdata(i2c, m);

	ret = t2s_muic_read(m, MUIC_HW_REV);
	if (ret < 0)
		return dev_err_probe(&i2c->dev, ret, "MUIC not responding\n");
	dev_info(&i2c->dev, "MUIC present HW_REV=0x%02x FW=0x%02x.%02x\n", ret,
		 t2s_muic_read(m, MUIC_FW_REV), t2s_muic_read(m, MUIC_FW_MINOR));

	/* Vendor init masks (REG_*_INT_M_INIT = Android readback values
	 * UIC=04 CC=20 PD=00 VDM=F0; the probe's later PD_M=0x1C write
	 * is not the running config per Android reg dump). */
	i2c_smbus_write_byte_data(i2c, MUIC_UIC_INT_M, 0x04);
	i2c_smbus_write_byte_data(i2c, MUIC_CC_INT_M, 0x20);
	i2c_smbus_write_byte_data(i2c, MUIC_PD_INT_M, 0x00);
	i2c_smbus_write_byte_data(i2c, MUIC_VDM_INT_M, 0xF0);
	t2s_muic_dump_status(m, "after-intm-init:");

	/* Request threaded IRQ (shared PMIC line gpa1-6) if available;
	 * slow poll remains as fallback either way. */
	irq = i2c->irq;
	if (irq > 0) {
		ret = devm_request_threaded_irq(&i2c->dev, irq, NULL,
						t2s_muic_irq,
						IRQF_ONESHOT | IRQF_SHARED,
						"t2s-max77705-muic", m);
		if (ret)
			dev_warn(&i2c->dev, "IRQ %d request failed (%d), polling only\n",
				 irq, ret);
		else
			m->use_irq = true;
	}
	dev_info(&i2c->dev, "irq mode: %s\n", m->use_irq ? "threaded" : "poll-only");

	/* Vendor init opcodes in pd_init/init_opcode order:
	 * disable_auto_vbus (FACTORY_TEST 0x54=0), FW_AUTOIBUS AT_OFF
	 * (0x57=1), CCCTRL1_W, altmode, short-detect, caps. */
	{
		u8 ccctrl1 = 0x1f;
		u8 mode = 0x08;
		u8 detect_short = 0x07;
		u8 zero = 0x00;
		u8 autoibus_off = 0x01;
		static const u8 snkcap[] = {
			0x04, 0x2c, 0x91, 0x01, 0x36, 0xc8, 0xd0, 0x02,
			0x00, 0xc8, 0x90, 0x41, 0x8b, 0x37, 0x21, 0xdc, 0xc0,
		};
		u8 srccap[] = { 0x01, 0x96, 0x90, 0x01, 0x36 };

		ret = t2s_muic_opcode_write(m, 0x54 /*FACTORY_TEST auto_vbus off*/,
					    &zero, 1);
		dev_info(&i2c->dev, "DISABLE_AUTO_VBUS ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, 0x57 /*FW_AUTOIBUS AT_OFF*/,
					    &autoibus_off, 1);
		dev_info(&i2c->dev, "FW_AUTOIBUS_AT_OFF ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_CCCTRL1_W, &ccctrl1, 1);
		dev_info(&i2c->dev, "CCCTRL1_W ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_SET_ALTERNATEMODE, &mode, 1);
		dev_info(&i2c->dev, "SET_ALTERNATEMODE ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_DETECT_SHORT, &detect_short, 1);
		dev_info(&i2c->dev, "ENABLE_DETECTING_SHORT ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_SET_SNKCAP, snkcap, sizeof(snkcap));
		dev_info(&i2c->dev, "SET_SNKCAP ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_SET_SRCCAP, srccap, sizeof(srccap));
		dev_info(&i2c->dev, "SET_SRCCAP ret %d\n", ret);
	}

	dbg = debugfs_create_dir("t2s-muic", NULL);
	if (!IS_ERR(dbg)) {
		debugfs_create_file("regs", 0444, dbg, m, &t2s_muic_regs_fops);
		debugfs_create_file("opcode", 0200, dbg, m, &t2s_muic_opcode_fops);
	}

	schedule_delayed_work(&m->poll_work, msecs_to_jiffies(5000));
	return 0;
}

static void t2s_muic_remove(struct i2c_client *i2c)
{
	struct t2s_muic *m = i2c_get_clientdata(i2c);

	cancel_delayed_work_sync(&m->poll_work);
	cancel_work_sync(&m->pd_work);
}

static const struct of_device_id t2s_muic_match[] = {
	{ .compatible = "t2s,max77705-muic" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_muic_match);

static struct i2c_driver t2s_muic_driver = {
	.probe = t2s_muic_probe,
	.remove = t2s_muic_remove,
	.driver = {
		.name = "t2s-max77705-muic",
		.of_match_table = t2s_muic_match,
	},
};
module_i2c_driver(t2s_muic_driver);

MODULE_DESCRIPTION("MAX77705 MUIC PDIC driver (DP-out M4)");
MODULE_LICENSE("GPL");

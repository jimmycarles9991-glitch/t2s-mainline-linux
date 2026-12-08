// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_max77705_muic.c - MAX77705 MUIC observer (DP-out M4 phase 1).
 *
 * The MUIC (USB-C PDIC, I2C 0x25 on the PMIC bus) runs Samsung's PD
 * firmware: attach detection, PD contract and alt-mode VDM exchange
 * are opcode RPCs between AP and MUIC FW (vendor max77705_usbc.c
 * opcode queue). DP Alt Mode entry (needed before AUX reaches a
 * sink) happens in that exchange. This phase-1 driver only:
 *  - reads ID/FW/CC/PD status registers,
 *  - writes the vendor INT_M init masks (MFD probe values),
 *  - polls PD/VDM interrupt regs and dumps opcode-response blocks
 *    the FW posts to the OPCODE_READ mailbox (0x51).
 * No PD responses are sent yet. See docs/DP_OUT.md.
 *
 * Register map: vendor include/linux/usb/typec/maxim/max77705.h.
 */
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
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
#define MUIC_OPCODE_BLOCK	33	/* 1 opcode byte + 32 data */

struct t2s_muic {
	struct i2c_client *i2c;
	struct mutex lock;
	struct delayed_work poll_work;
	bool suspended;
};

static int t2s_muic_read(struct t2s_muic *m, u8 reg)
{
	return i2c_smbus_read_byte_data(m->i2c, reg);
}

/* Vendor opcode mailbox write (max77705_i2c_opcode_write): block write
 * to OPCODE_WRITE (0x21) = [opcode, data...], then OPCODE_WRITE_END
 * (0x41) = 0x00. */
static int t2s_muic_opcode_write(struct t2s_muic *m, u8 opcode,
				 const u8 *data, u8 len)
{
	u8 buf[34];
	struct i2c_msg msg;
	int ret;

	if (len > 32)
		return -EINVAL;
	buf[0] = 0x21;	/* OPCODE_WRITE reg */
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

#define MUIC_OPCODE_SET_ALTERNATEMODE	0x55
#define MUIC_ALTERNATE_MODE_START		0x08	/* 1 << 3 */

static int t2s_muic_bulk_read_opcode(struct t2s_muic *m, u8 *buf)
{
	u8 reg = MUIC_OPCODE_READ;
	struct i2c_msg msgs[2] = {
		{ .addr = m->i2c->addr, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = m->i2c->addr, .flags = I2C_M_RD, .len = MUIC_OPCODE_BLOCK,
		  .buf = buf },
	};

	return i2c_transfer(m->i2c->adapter, msgs, ARRAY_SIZE(msgs));
}

static void t2s_muic_dump_status(struct t2s_muic *m, const char *tag)
{
	dev_info(&m->i2c->dev,
		 "%s HW_REV=%02x FW=%02x.%02x USBC_STAT1=%02x USBC_STAT2=%02x BC=%02x CC0=%02x CC1=%02x PD0=%02x PD1=%02x INT(uic/cc/pd/vdm)=%02x/%02x/%02x/%02x INTM=%02x/%02x/%02x/%02x\n",
		 tag,
		 t2s_muic_read(m, MUIC_HW_REV),
		 t2s_muic_read(m, MUIC_FW_REV),
		 t2s_muic_read(m, MUIC_FW_MINOR),
		 t2s_muic_read(m, MUIC_USBC_STATUS1),
		 t2s_muic_read(m, MUIC_USBC_STATUS2),
		 t2s_muic_read(m, MUIC_BC_STATUS),
		 t2s_muic_read(m, MUIC_CC_STATUS0),
		 t2s_muic_read(m, MUIC_CC_STATUS1),
		 t2s_muic_read(m, MUIC_PD_STATUS0),
		 t2s_muic_read(m, MUIC_PD_STATUS1),
		 t2s_muic_read(m, MUIC_UIC_INT),
		 t2s_muic_read(m, MUIC_CC_INT),
		 t2s_muic_read(m, MUIC_PD_INT),
		 t2s_muic_read(m, MUIC_VDM_INT),
		 t2s_muic_read(m, MUIC_UIC_INT_M),
		 t2s_muic_read(m, MUIC_CC_INT_M),
		 t2s_muic_read(m, MUIC_PD_INT_M),
		 t2s_muic_read(m, MUIC_VDM_INT_M));
}

static void t2s_muic_poll(struct work_struct *work)
{
	struct t2s_muic *m = container_of(work, struct t2s_muic, poll_work.work);
	int pd_int = t2s_muic_read(m, MUIC_PD_INT);
	int uic_int = t2s_muic_read(m, MUIC_UIC_INT);
	int vdm_int = t2s_muic_read(m, MUIC_VDM_INT);
	int cc_int = t2s_muic_read(m, MUIC_CC_INT);

	if (pd_int > 0 || uic_int > 0 || vdm_int > 0 || cc_int > 0) {
		u8 buf[MUIC_OPCODE_BLOCK];
		int ret;

		dev_info(&m->i2c->dev, "poll: PD=%02x UIC=%02x VDM=%02x CC=%02x\n",
			 pd_int, uic_int, vdm_int, cc_int);

		/* Vendor pdmsg_irq reads PD_STATUS0 (event code) first;
		 * that appears to ack/release the FW mailbox post. */
		if (pd_int & 0x80) {
			int ev = t2s_muic_read(m, MUIC_PD_STATUS0);
			const char *evname = "?";

			switch (ev) {
			case 0x00: evname = "Nothing_happened"; break;
			case 0x01: evname = "Sink_PD_PSRdy_received"; break;
			case 0x04: evname = "Source_PD_PSRdy_Sent"; break;
			case 0x0b: evname = "SRC_CAP_RECEIVED"; break;
			case 0x11: evname = "VDM_Attention"; break;
			case 0x16: evname = "HARDRESET_RECEIVED"; break;
			case 0x19: evname = "HARDRESET_SENT"; break;
			}
			dev_info(&m->i2c->dev, "PD event 0x%02x (%s)\n", ev, evname);
			if (ev == 0x0b) {	/* SRC_CAP_RECEIVED: fetch caps */
				ret = t2s_muic_opcode_write(m, 0x31, NULL, 0);
				dev_info(&m->i2c->dev, "GET_SRCCAP write ret %d\n", ret);
			}
		}

		if ((uic_int & 0x80) || vdm_int || (pd_int & 0x80)) {
			msleep(20);
			ret = t2s_muic_bulk_read_opcode(m, buf);
			if (ret >= 0) {
				const char *opname = "?";

				switch (buf[0]) {
				case 0x32: opname = "SRCCAP_REQUEST"; break;
				case 0x30: opname = "CURRENT_SRCCAP"; break;
				case 0x31: opname = "GET_SRCCAP"; break;
				case 0x34: opname = "SEND_GET_REQUEST"; break;
				case 0x35: opname = "READ_RESPONSE_GET_REQUEST"; break;
				case 0x48: opname = "VDM_DISCOVER_SET_VDM_REQ"; break;
				case 0x4b: opname = "VDM_GET_VDM_RESP"; break;
				case 0x4d: opname = "GET_PD_MESSAGE"; break;
				case 0x55: opname = "SET_ALTERNATEMODE"; break;
				case 0x56: opname = "ENABLE_DETECTING_SHORT"; break;
				}
				dev_info(&m->i2c->dev, "opcode block op=0x%02x (%s) data=%32ph\n",
					 buf[0], opname, buf + 1);

				if (buf[0] == 0x31) {	/* GET_SRCCAP response */
					int num = buf[1] >> 5;
					u8 sel = 0x01;
					int r2;

					dev_info(&m->i2c->dev, "SRCCAPS num=%d pdos=%*ph\n",
						 num, num * 4 > 28 ? 28 : num * 4, buf + 2);
					if (num > 0) {
						r2 = t2s_muic_opcode_write(m, 0x32, &sel, 1);
						dev_info(&m->i2c->dev,
							 "SRCCAP_REQUEST select PDO1 ret %d\n", r2);
					}
				} else if (buf[0] == 0x32) {
					dev_info(&m->i2c->dev,
						 "SRCCAP_REQUEST result=0x%02x (0=ok FE=SinkTxNg FF=NotReady)\n",
						 buf[1]);
				} else if (buf[0] == 0x4d) {
					u16 hdr = buf[1] | (buf[2] << 8);
					int type = hdr & 0x1f;
					int nobj = (hdr >> 12) & 7;

					dev_info(&m->i2c->dev,
						 "PDMSG type=%d nobj=%d hdr=0x%04x objs=%*ph\n",
						 type, nobj, hdr, nobj * 4, buf + 3);
					if (type == 1 && nobj > 0) {
						u8 sel = 0x01;
						int r2;

						r2 = t2s_muic_opcode_write(m, 0x32, &sel, 1);
						dev_info(&m->i2c->dev,
							 "SRCCAP_REQUEST select PDO1 ret %d\n", r2);
					}
				}
			}
		}
		t2s_muic_dump_status(m, "poll-status:");
	}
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

/* Live opcode experiment: write hex bytes "op d0 d1 ..." to
 * /sys/kernel/debug/t2s-muic/opcode - sends opcode+data to the MUIC
 * mailbox, then logs the response block from dmesg. */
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
	ret = t2s_muic_opcode_write(m, op, data, n - 1);
	dev_info(&m->i2c->dev, "opcode experiment op=0x%02x len=%d ret=%d\n",
		 op, n - 1, ret);
	if (!ret) {
		u8 rbuf[MUIC_OPCODE_BLOCK];

		msleep(100);
		ret = t2s_muic_bulk_read_opcode(m, rbuf);
		if (ret >= 0)
			dev_info(&m->i2c->dev, "opcode resp op=0x%02x data=%32ph\n",
				 rbuf[0], rbuf + 1);
	}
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
	int ret;

	m = devm_kzalloc(&i2c->dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->i2c = i2c;
	mutex_init(&m->lock);
	i2c_set_clientdata(i2c, m);
	INIT_DELAYED_WORK(&m->poll_work, t2s_muic_poll);

	ret = t2s_muic_read(m, MUIC_HW_REV);
	if (ret < 0)
		return dev_err_probe(&i2c->dev, ret, "MUIC not responding\n");
	dev_info(&i2c->dev, "MUIC present HW_REV=0x%02x FW=0x%02x.%02x\n", ret,
		 t2s_muic_read(m, MUIC_FW_REV), t2s_muic_read(m, MUIC_FW_MINOR));

	/* Vendor init masks: MFD stage (REG_*_INT_M_INIT) then USBC
	 * probe final PD_M=0x1C / VDM_M=0xFF. */
	i2c_smbus_write_byte_data(i2c, MUIC_UIC_INT_M, 0x04);
	i2c_smbus_write_byte_data(i2c, MUIC_CC_INT_M, 0x20);
	i2c_smbus_write_byte_data(i2c, MUIC_PD_INT_M, 0x1C);
	i2c_smbus_write_byte_data(i2c, MUIC_VDM_INT_M, 0xFF);
	t2s_muic_dump_status(m, "after-intm-init:");

	/* Phase 2b: vendor max77705_init_opcode(reset=1) sequence:
	 * CCCTRL1_W (op_ctrl1_w = SrcSnk|SnkSrc|DetEn|DbgEn|AudEn = 0x1F),
	 * SET_ALTERNATEMODE START, ENABLE_DETECTING_SHORT 0x07.
	 * (auto_vbus factory opcode skipped - not needed for DP.) */
	{
		u8 ccctrl1 = 0x1f;
		u8 mode = MUIC_ALTERNATE_MODE_START;
		u8 detect_short = 0x07;

		ret = t2s_muic_opcode_write(m, 0x0c /*CCCTRL1_W*/, &ccctrl1, 1);
		dev_info(&i2c->dev, "CCCTRL1_W(0x1f) ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OPCODE_SET_ALTERNATEMODE,
					    &mode, 1);
		dev_info(&i2c->dev, "SET_ALTERNATEMODE ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, 0x56 /*ENABLE_DETECTING_SHORT*/,
					    &detect_short, 1);
		dev_info(&i2c->dev, "ENABLE_DETECTING_SHORT ret %d\n", ret);

		/* Phase 2e: advertise SinkCaps (vendor max77705_set_snkcap:
		 * DT blob verbatim - count byte + 4 PDO LE words). Without
		 * this the FW reports "not in SNK ready state" (0xFF) to
		 * SRCCAP_REQUEST selects. Then SourceCaps as before. */
		{
			static const u8 snkcap[] = {
				0x04, 0x2c, 0x91, 0x01, 0x36, 0xc8, 0xd0, 0x02,
				0x00, 0xc8, 0x90, 0x41, 0x8b, 0x37, 0x21, 0xdc, 0xc0,
			};
			u8 srccap[] = { 0x01, 0x96, 0x90, 0x01, 0x36 };

			ret = t2s_muic_opcode_write(m, 0x2e /*SET_SNKCAP*/,
						    snkcap, sizeof(snkcap));
			dev_info(&i2c->dev, "SET_SNKCAP ret %d\n", ret);
			ret = t2s_muic_opcode_write(m, 0x33 /*SET_SRCCAP*/,
						    srccap, sizeof(srccap));
			dev_info(&i2c->dev, "SET_SRCCAP ret %d\n", ret);
		}
	}

	dbg = debugfs_create_dir("t2s-muic", NULL);
	if (!IS_ERR(dbg)) {
		debugfs_create_file("regs", 0444, dbg, m, &t2s_muic_regs_fops);
		debugfs_create_file("opcode", 0200, dbg, m, &t2s_muic_opcode_fops);
	}

	schedule_delayed_work(&m->poll_work, msecs_to_jiffies(500));
	return 0;
}

static void t2s_muic_remove(struct i2c_client *i2c)
{
	struct t2s_muic *m = i2c_get_clientdata(i2c);

	cancel_delayed_work_sync(&m->poll_work);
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

MODULE_DESCRIPTION("MAX77705 MUIC observer (DP-out M4 phase 1)");
MODULE_LICENSE("GPL");

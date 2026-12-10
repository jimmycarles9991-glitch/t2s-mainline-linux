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
#define MUIC_OP_CCCTRL1_W	0x0c
#define MUIC_OP_CTRLREG3_R	0x1c
#define MUIC_OP_CTRLREG3_W	0x1d
#define MUIC_OP_SET_VDM_REQ	0x48
#define MUIC_OP_GET_VDM_RESP	0x4b
#define MUIC_OP_SET_ALTERNATEMODE 0x55
#define MUIC_OP_DETECT_SHORT	0x56

/* SET_ALTERNATEMODE payloads (vendor MAXIM_ENABLE_ALTERNATE_*) */
#define MUIC_ALTMODE_SRCCAP	0x01
#define MUIC_ALTMODE_VDM	0x02
#define MUIC_ALTMODE_SRC_VDM	0x03

/* VDM command ids for GET_VDM_RESP fetches (vendor max77705_vdm_list) */
#define MUIC_VDM_DISCOVER_ID	0x01
#define MUIC_VDM_DISCOVER_SVIDS	0x02
#define MUIC_VDM_DISCOVER_MODES	0x03
#define MUIC_VDM_ENTER_MODE	0x04
#define MUIC_VDM_DP_STATUS	0x10
#define MUIC_VDM_DP_CONFIGURE	0x11

/* PD event codes (vendor max77705_pdmsg) */
#define MUIC_PD_PSRDY		0x01
#define MUIC_PD_SRC_CAP		0x0b
#define MUIC_PD_ATTENTION	0x11

struct t2s_muic {
	struct i2c_client *i2c;
	struct mutex lock;		/* serializes opcode sync + mailbox */
	struct mutex op_lock;
	wait_queue_head_t op_wq;
	u8 op_resp[MUIC_OPCODE_BLOCK];
	u8 op_seen;
	bool src_cap_pending;
	bool contract_done;
	bool vdm_started;
	u8 dp_pin;		/* selected DP pin assignment letter */
	struct delayed_work poll_work;
	struct work_struct pd_work;
	struct work_struct attn_work;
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

/* Sync opcode with one retry on timeout: FW posts can take >3s
 * while the contract is still settling. */
static int t2s_muic_sync_retry(struct t2s_muic *m, u8 opcode,
			       const u8 *data, u8 len, u8 *resp)
{
	int ret = t2s_muic_opcode_sync(m, opcode, data, len, resp);

	if (ret == -ETIMEDOUT) {
		msleep(200);
		ret = t2s_muic_opcode_sync(m, opcode, data, len, resp);
	}
	return ret;
}

static void t2s_muic_vdm_run(struct t2s_muic *m);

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
static void t2s_muic_dp_notify(void);

static void t2s_muic_pd_work(struct work_struct *work)
{
	struct t2s_muic *m = container_of(work, struct t2s_muic, pd_work);
	u8 resp[MUIC_OPCODE_BLOCK];
	int num, ret;
	bool need_caps = m->src_cap_pending;

	m->src_cap_pending = false;
	if (!need_caps && !m->contract_done)
		return;

	/* Caps fetch+select only when we still owe the FW a selection.
	 * If FW already auto-contracted (PS_RDY seen first), skip to
	 * the VDM sequence — running both works concurrently races
	 * the single FW mailbox and times everything out. */
	if (need_caps && !m->contract_done) {
		/* FW posts GET_SRCCAP unsolicited on SourceCap receipt;
		 * use the captured post if present, else request it. */
		mutex_lock(&m->op_lock);
		if (m->op_seen == MUIC_OP_GET_SRCCAP) {
			memcpy(resp, m->op_resp, MUIC_OPCODE_BLOCK);
			ret = 0;
		} else {
			ret = -EAGAIN;
		}
		mutex_unlock(&m->op_lock);
		if (ret)
			ret = t2s_muic_sync_retry(m, MUIC_OP_GET_SRCCAP,
						  NULL, 0, resp);
		if (ret) {
			dev_info(&m->i2c->dev, "GET_SRCCAP sync ret %d\n", ret);
			goto check_contract;
		}
		num = resp[1] >> 5;
		dev_info(&m->i2c->dev, "SRCCAPS num=%d pdos=%*ph\n", num,
			 num * 4 > 28 ? 28 : num * 4, resp + 2);
		/* resp[2..5] = PDO1 LE; 0xFF.. = no caps cached. */
		if (num > 7 || (resp[2] == 0xff && resp[3] == 0xff)) {
			dev_info(&m->i2c->dev, "SRCCAPS empty (ff), skip select\n");
			goto check_contract;
		}
		if (num > 0) {
			u8 sel = 0x01;
			u32 best_mv = 0;
			int i;

			/* Pick highest fixed PDO <=15V/>=1A (9V/15V fast
			 * charge); spec parse, fallback PDO2 (typical 9V). */
			for (i = 0; i < num && i < 7; i++) {
				u32 pdo = resp[2 + i * 4] |
					  (resp[3 + i * 4] << 8) |
					  (resp[4 + i * 4] << 16) |
					  (resp[5 + i * 4] << 24);
				u32 type = pdo >> 30;
				u32 volt_mv = ((pdo >> 20) & 0x3ff) * 10;
				u32 curr_ma = ((pdo >> 10) & 0x3ff) * 10;

				if (!type && volt_mv >= 5000 && volt_mv <= 15000 &&
				    curr_ma >= 1000 && volt_mv > best_mv) {
					best_mv = volt_mv;
					sel = i + 1;
				}
			}
			if (!best_mv && num >= 2)
				sel = 0x02;
			dev_info(&m->i2c->dev, "PDO select %u best_mv=%u\n",
				 sel, best_mv);

			ret = t2s_muic_opcode_sync(m, MUIC_OP_SRCCAP_REQUEST, &sel, 1, resp);
			dev_info(&m->i2c->dev, "SRCCAP_REQUEST select ret %d result=0x%02x\n",
				 ret, ret ? 0xff : resp[1]);
			/* Vendor retries on SinkTxNg(0xFE)/NotReady(0xFF):
			 * first select right after SourceCap races FW. */
			if (!ret && (resp[1] == 0xfe || resp[1] == 0xff)) {
				dev_info(&m->i2c->dev, "SRCCAP_REQUEST retry\n");
				msleep(300);
				ret = t2s_muic_opcode_sync(m, MUIC_OP_SRCCAP_REQUEST,
							   &sel, 1, resp);
				dev_info(&m->i2c->dev, "SRCCAP_REQUEST retry ret %d result=0x%02x\n",
					 ret, ret ? 0xff : resp[1]);
			}
		}
	}

check_contract:
	if (m->contract_done && !m->vdm_started) {
		m->vdm_started = true;
		t2s_muic_vdm_run(m);
	}
}

/* GET_VDM_RESP fetch: response block is
 * [0x4b][cmd][0x8f][len][vdm_header(4)][VDO1(4)]...  VDO1 at resp[8]. */
static u32 t2s_muic_vdm_vdo1(const u8 *resp)
{
	return resp[8] | (resp[9] << 8) | (resp[10] << 16) | (resp[11] << 24);
}

static int t2s_muic_vdm_fetch(struct t2s_muic *m, u8 cmd_id, u8 *resp)
{
	return t2s_muic_sync_retry(m, MUIC_OP_GET_VDM_RESP, &cmd_id, 1, resp);
}

/* DP alt-mode entry sequence (vendor max77705_alternate.c process flow):
 * SET_ALTERNATEMODE(SRC_VDM) -> Discover Identity -> Discover SVIDs ->
 * Discover Modes -> Enter Mode -> fetch DP Status -> Configure (pin
 * from status multi-function preference + modes support mask). */
static void t2s_muic_vdm_run(struct t2s_muic *m)
{
	u8 resp[MUIC_OPCODE_BLOCK];
	u8 mode;
	u32 modes_vdo = 0, status_vdo = 0;
	u8 pin_mask, w_data = 0;
	int ret;

	/* Enable FW alt-mode VDM path (without this, SET_VDM_REQ TX
	 * returns SinkTxNg 0xFE). */
	mode = MUIC_ALTMODE_SRC_VDM;
	ret = t2s_muic_sync_retry(m, MUIC_OP_SET_ALTERNATEMODE, &mode, 1, resp);
	dev_info(&m->i2c->dev, "ALT_MODE SRC_VDM ret %d\n", ret);

	/* Discover Identity: byte=NumVDO1|ACK<<3=0x09, hdr 0xFF008001 */
	{
		static const u8 pl[] = { 0x09, 0x01, 0x80, 0x00, 0xff };

		ret = t2s_muic_sync_retry(m, MUIC_OP_SET_VDM_REQ, pl, sizeof(pl), resp);
		if (ret) {
			dev_info(&m->i2c->dev, "VDM DiscoverId ret %d\n", ret);
			return;
		}
		ret = t2s_muic_vdm_fetch(m, MUIC_VDM_DISCOVER_ID, resp);
		if (!ret)
			dev_info(&m->i2c->dev, "VDM Identity VID=0x%04x\n",
				 t2s_muic_vdm_vdo1(resp) & 0xffff);
	}

	/* Discover SVIDs: hdr 0xFF008002; look for DP SVID 0xFF01 */
	{
		static const u8 pl[] = { 0x09, 0x02, 0x80, 0x00, 0xff };

		ret = t2s_muic_sync_retry(m, MUIC_OP_SET_VDM_REQ, pl, sizeof(pl), resp);
		if (ret) {
			dev_info(&m->i2c->dev, "VDM DiscoverSVIDs ret %d\n", ret);
			return;
		}
		ret = t2s_muic_vdm_fetch(m, MUIC_VDM_DISCOVER_SVIDS, resp);
		if (!ret)
			dev_info(&m->i2c->dev, "VDM SVIDs VDO1=0x%08x\n",
				 t2s_muic_vdm_vdo1(resp));
	}
	msleep(50);

	/* Discover Modes (DP SVID, objpos1): hdr 0xFF018103 */
	{
		static const u8 pl[] = { 0x09, 0x03, 0x81, 0x01, 0xff };

		ret = t2s_muic_sync_retry(m, MUIC_OP_SET_VDM_REQ, pl, sizeof(pl), resp);
		if (ret) {
			dev_info(&m->i2c->dev, "VDM DiscoverModes ret %d\n", ret);
			return;
		}
		ret = t2s_muic_vdm_fetch(m, MUIC_VDM_DISCOVER_MODES, resp);
		if (!ret) {
			modes_vdo = t2s_muic_vdm_vdo1(resp);
			dev_info(&m->i2c->dev, "VDM Modes VDO=0x%08x\n", modes_vdo);
		}
	}

	/* Enter DP mode: hdr 0xFF018104 */
	{
		static const u8 pl[] = { 0x09, 0x04, 0x81, 0x01, 0xff };

		ret = t2s_muic_sync_retry(m, MUIC_OP_SET_VDM_REQ, pl, sizeof(pl), resp);
		if (ret) {
			dev_info(&m->i2c->dev, "VDM EnterMode ret %d\n", ret);
			return;
		}
		ret = t2s_muic_vdm_fetch(m, MUIC_VDM_ENTER_MODE, resp);
		dev_info(&m->i2c->dev, "VDM EnterMode fetch ret %d\n", ret);
	}
	msleep(100);

	/* DP Status (dock posts it via Attention after Enter Mode). */
	ret = t2s_muic_vdm_fetch(m, MUIC_VDM_DP_STATUS, resp);
	if (!ret) {
		status_vdo = t2s_muic_vdm_vdo1(resp);
		dev_info(&m->i2c->dev, "DP Status VDO=0x%08x conn=%d en=%d multi=%d hpd=%d/%d\n",
			 status_vdo, status_vdo & 3, (status_vdo >> 3) & 1,
			 (status_vdo >> 4) & 1, (status_vdo >> 7) & 1,
			 (status_vdo >> 8) & 1);
	}

	/* Pin selection, vendor order: multi -> D,B,F,C,E,A;
	 * else C,E,A,D,B,F. Mask from Modes VDO DFP(byte2)|UFP(byte3). */
	pin_mask = ((modes_vdo >> 8) & 0xff) | ((modes_vdo >> 16) & 0xff);
	{
		static const u8 pref_multi[] = { 0x08, 0x02, 0x20, 0x04, 0x10, 0x01 };
		static const u8 pref_single[] = { 0x04, 0x10, 0x01, 0x08, 0x02, 0x20 };
		const u8 *pref = ((status_vdo >> 4) & 1) ? pref_multi : pref_single;
		int i;

		for (i = 0; i < 6; i++) {
			if (pin_mask & pref[i]) {
				w_data = pref[i];
				break;
			}
		}
		if (!w_data)
			w_data = 0x08;	/* fallback: pin D */
		m->dp_pin = 'A' + (31 - __builtin_clz(w_data));
	}
	dev_info(&m->i2c->dev, "DP Configure pin %c (mask=0x%02x w_data=0x%02x)\n",
		 m->dp_pin, pin_mask, w_data);

	/* Configure: NumVDO2|ACK<<3=0x0A, hdr 0xFF018111,
	 * cfg VDO = SEL=2 | DPv1.3(bit2) | pin<<8(UFP_U_as_UFP_D). */
	{
		u8 pl[] = { 0x0a, 0x11, 0x81, 0x01, 0xff, 0x06, w_data, 0x00, 0x00 };

		ret = t2s_muic_sync_retry(m, MUIC_OP_SET_VDM_REQ, pl, sizeof(pl), resp);
		if (ret) {
			dev_info(&m->i2c->dev, "VDM Configure ret %d\n", ret);
			return;
		}
		ret = t2s_muic_vdm_fetch(m, MUIC_VDM_DP_CONFIGURE, resp);
		dev_info(&m->i2c->dev, "DP ALT MODE CONFIGURED pin %c (fetch ret %d)\n",
			 m->dp_pin, ret);
		t2s_muic_dp_notify();
	}
}

/* Attention arrived: refresh DP Status and log HPD state. */
static void t2s_muic_attn_work(struct work_struct *work)
{
	struct t2s_muic *m = container_of(work, struct t2s_muic, attn_work);
	u8 resp[MUIC_OPCODE_BLOCK];
	u32 st;
	int ret;

	ret = t2s_muic_vdm_fetch(m, MUIC_VDM_DP_STATUS, resp);
	if (ret) {
		dev_info(&m->i2c->dev, "Attention status fetch ret %d\n", ret);
		return;
	}
	st = t2s_muic_vdm_vdo1(resp);
	dev_info(&m->i2c->dev, "DP Attention Status=0x%08x conn=%d en=%d multi=%d HPD=%d IRQ=%d\n",
		 st, st & 3, (st >> 3) & 1, (st >> 4) & 1, (st >> 7) & 1,
		 (st >> 8) & 1);
}

/* Shared event dispatch: called from threaded IRQ and from poll work
 * (fallback). Reads (and thus clears) MUIC interrupt registers. */
static void t2s_muic_dp_notify(void);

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
		if (ev == MUIC_PD_SRC_CAP) {
			m->src_cap_pending = true;
			schedule_work(&m->pd_work);
		} else if (ev == MUIC_PD_PSRDY) {
			m->contract_done = true;
			dev_info(&m->i2c->dev, "PD CONTRACT established (PS_RDY)\n");
			schedule_work(&m->pd_work);
		} else if (ev == MUIC_PD_ATTENTION) {
			schedule_work(&m->attn_work);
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
	if (cc > 0) {
		/* CC detach (CCStat field bits2:0 == 0): reset PD state
		 * so the next attach re-runs contract + VDM sequence. */
		int cc0 = t2s_muic_read(m, MUIC_CC_STATUS0);

		if (!m->contract_done && !(cc0 & 0x07)) {
			/* already detached, nothing to reset */
		} else if (cc0 >= 0 && !(cc0 & 0x07)) {
			dev_info(&m->i2c->dev, "CC detach, reset PD state\n");
			m->contract_done = false;
			m->vdm_started = false;
			t2s_muic_dp_notify();
		}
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

static struct t2s_muic *t2s_muic_inst;

extern void t2s_dp_ext_hotplug(void) __attribute__((weak));

bool t2s_muic_dp_connected(void)
{
	return t2s_muic_inst && t2s_muic_inst->contract_done;
}
EXPORT_SYMBOL_GPL(t2s_muic_dp_connected);

static void t2s_muic_dp_notify(void)
{
	if (t2s_dp_ext_hotplug)
		t2s_dp_ext_hotplug();
}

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
	INIT_WORK(&m->attn_work, t2s_muic_attn_work);
	i2c_set_clientdata(i2c, m);
	t2s_muic_inst = m;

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
	 * (0x57=1), CCCTRL1_W, short-detect, caps. Altmode (0x55) is
	 * sent later at contract time with SRC_VDM payload (0x03);
	 * the raw ALTERNATE_MODE_START bitmask (0x08) is not a valid
	 * FW payload and silently disables VDM TX (SinkTxNg). */
	{
		u8 ccctrl1 = 0x1f;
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
		ret = t2s_muic_opcode_write(m, MUIC_OP_DETECT_SHORT, &detect_short, 1);
		dev_info(&i2c->dev, "ENABLE_DETECTING_SHORT ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_SET_SNKCAP, snkcap, sizeof(snkcap));
		dev_info(&i2c->dev, "SET_SNKCAP ret %d\n", ret);
		ret = t2s_muic_opcode_write(m, MUIC_OP_SET_SRCCAP, srccap, sizeof(srccap));
		dev_info(&i2c->dev, "SET_SRCCAP ret %d\n", ret);
	}

	/* Vendor probe end: pdic_manual_ccopen_request(0) clears the
	 * CTRLREG3 lock_error_en bit. If left set, the FW CC engine
	 * never latches an attach (observed live 2026-12-08). */
	{
		u8 resp[MUIC_OPCODE_BLOCK];
		u8 clr;

		ret = t2s_muic_opcode_sync(m, MUIC_OP_CTRLREG3_R, NULL, 0, resp);
		if (!ret && (resp[1] & 0x02)) {
			u8 was = resp[1];

			clr = was & ~0x02;
			ret = t2s_muic_opcode_sync(m, MUIC_OP_CTRLREG3_W,
						   &clr, 1, resp);
			dev_info(&i2c->dev, "CTRLREG3 lock clear ret %d (was 0x%02x)\n",
				 ret, was);
		} else {
			dev_info(&i2c->dev, "CTRLREG3 lock bit clear (val=0x%02x ret=%d)\n",
				 ret ? 0 : resp[1], ret);
		}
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
	cancel_work_sync(&m->attn_work);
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

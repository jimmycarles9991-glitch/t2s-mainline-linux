// SPDX-License-Identifier: GPL-2.0
/*
 * Secure RPMB proxy for Exynos 2100 (t2s) on mainline Linux.
 *
 * Ported from Samsung's drivers/scsi/scsi_srpmb.c (GPL-2.0). The secure
 * world's RPMB driver does not touch UFS itself: the AP performs the RPMB
 * transfers. EL3 receives the physical address of a shared request buffer
 * and the RPMB interrupt number through SMC_SRPMB_WSM; the SWd then raises
 * the IRQ, the AP executes the request on the UFS RPMB well-known LUN and
 * posts the status back into the shared buffer.
 *
 * Without this proxy the SWd has no trusted storage, ACSD cannot start and
 * file-based TAs (e.g. FINGER) fail verification.
 */

#define pr_fmt(fmt) "t2s-srpmb: " fmt

#include <linux/arm-smccc.h>
#include <linux/blkdev.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>
#include <scsi/scsi.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_eh.h>
#include <scsi/scsi_host.h>

/* EL3 service: set up the RPMB work shared memory (addr, hwirq, 0). */
#define SMC_SRPMB_WSM		0x82003811UL

/* The UFS RPMB well-known LUN shows up as a SCSI device with this LUN. */
#define SDA_BLOCK_NAME		"/dev/sda"
#define RPMB_SCSI_LUN		0xc144

#define GET_WRITE_COUNTER	1
#define WRITE_DATA		2
#define READ_DATA		3

#define RPMB_PACKET_SIZE	512
#define RPMB_REQRES		510
#define RPMB_RESULT		508
#define RPMB_BUF_MAX_SIZE	(64 * 1024)

#define WRITE_COUNT_LEN_ERROR		0x601
#define WRITE_COUNT_SEC_OUT_ERROR	0x602
#define WRITE_COUNT_SEC_IN_ERROR	0x603
#define WRITE_DATA_LEN_ERROR		0x604
#define WRITE_DATA_SEC_OUT_ERROR	0x605
#define WRITE_DATA_RESULT_SEC_OUT_ERROR	0x606
#define WRITE_DATA_SEC_IN_ERROR		0x607
#define READ_LEN_ERROR			0x608
#define READ_DATA_SECURITY_OUT_ERROR	0x609
#define READ_DATA_SECURITY_IN_ERROR	0x60a
#define RPMB_INVALID_COMMAND		0x60b

#define RPMB_IN_PROGRESS		0xdcdc
#define RPMB_PASSED			0xbaba

#define SCSI_IOCTL_SECURITY_PROTOCOL_IN	7
#define SCSI_IOCTL_SECURITY_PROTOCOL_OUT	8
#define SECU_PROT_UFS			0xec
#define SECU_PROT_SPEC_CERT_DATA	0x0001

struct rpmb_packet {
	u16 request;
	u16 result;
	u16 count;
	u16 address;
	u32 write_counter;
	u8 nonce[16];
	u8 data[256];
	u8 key_mac[32];
	u8 stuff[196];
} __packed;

typedef struct rpmb_req {
	u32 cmd;
	volatile u32 status_flag;
	u32 type;
	u32 data_len;
	u32 inlen;
	u32 outlen;
	u8 rpmb_data[];
} Rpmb_Req;

struct rpmb_irq_ctx {
	struct device *dev;
	int irq;
	u8 *vir_addr;
	dma_addr_t phy_addr;
	struct work_struct work;
	struct workqueue_struct *srpmb_queue;
	spinlock_t lock;
};

static void update_rpmb_status_flag(struct rpmb_irq_ctx *ctx, Rpmb_Req *req, u32 status)
{
	unsigned long flags;

	spin_lock_irqsave(&ctx->lock, flags);
	req->status_flag = status;
	spin_unlock_irqrestore(&ctx->lock, flags);
}

static int srpmb_scsi_ioctl(struct scsi_device *rpmb, Rpmb_Req *req)
{
	u8 cdb[16] = {};
	unsigned int t_len;
	struct scsi_exec_args args = { .sshdr = NULL };
	blk_opf_t opf;
	int ret;

	if (!rpmb)
		return -ENXIO;
	if (!scsi_block_when_processing_errors(rpmb))
		return -ENODEV;

	t_len = (req->cmd == SCSI_IOCTL_SECURITY_PROTOCOL_IN) ? req->inlen : req->outlen;
	cdb[0] = (req->cmd == SCSI_IOCTL_SECURITY_PROTOCOL_IN) ?
		SECURITY_PROTOCOL_IN : SECURITY_PROTOCOL_OUT;
	cdb[1] = SECU_PROT_UFS;
	cdb[2] = (SECU_PROT_SPEC_CERT_DATA >> 8) & 0xff;
	cdb[3] = SECU_PROT_SPEC_CERT_DATA & 0xff;
	cdb[6] = (t_len >> 24) & 0xff;
	cdb[7] = (t_len >> 16) & 0xff;
	cdb[8] = (t_len >> 8) & 0xff;
	cdb[9] = t_len & 0xff;

	opf = (req->cmd == SCSI_IOCTL_SECURITY_PROTOCOL_IN) ? REQ_OP_DRV_IN : REQ_OP_DRV_OUT;
	ret = scsi_execute_cmd(rpmb, cdb, opf, req->rpmb_data, t_len, 30 * HZ, 5, &args);
	if (ret < 0)
		return ret;

	return 0;
}

static struct scsi_device *srpmb_get_rpmb_sdev(struct device *dev)
{
	struct scsi_device *sdev, *rpmb = NULL;
	struct file *bfile;

	bfile = bdev_file_open_by_path(SDA_BLOCK_NAME, BLK_OPEN_READ, dev, NULL);
	if (IS_ERR(bfile)) {
		dev_err(dev, "cannot open %s: %ld\n", SDA_BLOCK_NAME, PTR_ERR(bfile));
		return NULL;
	}
	/* SCSI devices keep their scsi_device in the request queue's queuedata. */
	sdev = file_bdev(bfile)->bd_disk->queue->queuedata;
	if (sdev)
		rpmb = scsi_device_lookup(sdev->host, 0, 0, RPMB_SCSI_LUN);
	fput(bfile);
	if (!rpmb)
		dev_err(dev, "RPMB scsi device (lun 0x%x) not found\n", RPMB_SCSI_LUN);
	return rpmb;
}

static void srpmb_worker(struct work_struct *data)
{
	struct rpmb_irq_ctx *ctx = container_of(data, struct rpmb_irq_ctx, work);
	struct scsi_device *rpmb;
	struct rpmb_packet packet;
	Rpmb_Req *req;
	int ret;

	if (!ctx->dev || !ctx->vir_addr)
		return;
	req = (Rpmb_Req *)ctx->vir_addr;
	rpmb = srpmb_get_rpmb_sdev(ctx->dev);
	if (!rpmb) {
		update_rpmb_status_flag(ctx, req, RPMB_INVALID_COMMAND);
		return;
	}

	update_rpmb_status_flag(ctx, req, RPMB_IN_PROGRESS);

	switch (req->type) {
	case GET_WRITE_COUNTER:
		if (req->data_len != RPMB_PACKET_SIZE) {
			update_rpmb_status_flag(ctx, req, WRITE_COUNT_LEN_ERROR);
			break;
		}
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_OUT;
		req->outlen = RPMB_PACKET_SIZE;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, WRITE_COUNT_SEC_OUT_ERROR);
			break;
		}
		memset(req->rpmb_data, 0, req->data_len);
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_IN;
		req->inlen = req->data_len;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, WRITE_COUNT_SEC_IN_ERROR);
			break;
		}
		update_rpmb_status_flag(ctx, req, RPMB_PASSED);
		break;

	case WRITE_DATA:
		if (req->data_len < RPMB_PACKET_SIZE || req->data_len > RPMB_PACKET_SIZE * 64) {
			update_rpmb_status_flag(ctx, req, WRITE_DATA_LEN_ERROR);
			break;
		}
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_OUT;
		req->outlen = req->data_len;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, WRITE_DATA_SEC_OUT_ERROR);
			break;
		}
		/* Read the result of the write. */
		memset(req->rpmb_data, 0, req->data_len);
		memset(&packet, 0, RPMB_PACKET_SIZE);
		packet.request = cpu_to_be16(5);	/* result read */
		memcpy(req->rpmb_data, &packet, RPMB_PACKET_SIZE);
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_OUT;
		req->outlen = RPMB_PACKET_SIZE;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, WRITE_DATA_RESULT_SEC_OUT_ERROR);
			break;
		}
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_IN;
		req->inlen = RPMB_PACKET_SIZE;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, WRITE_DATA_SEC_IN_ERROR);
			break;
		}
		update_rpmb_status_flag(ctx, req, RPMB_PASSED);
		break;

	case READ_DATA:
		if (req->data_len != RPMB_PACKET_SIZE) {
			update_rpmb_status_flag(ctx, req, READ_LEN_ERROR);
			break;
		}
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_OUT;
		req->outlen = req->data_len;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, READ_DATA_SECURITY_OUT_ERROR);
			break;
		}
		memset(req->rpmb_data, 0, req->data_len);
		req->cmd = SCSI_IOCTL_SECURITY_PROTOCOL_IN;
		req->inlen = req->data_len;
		ret = srpmb_scsi_ioctl(rpmb, req);
		if (ret) {
			update_rpmb_status_flag(ctx, req, READ_DATA_SECURITY_IN_ERROR);
			break;
		}
		update_rpmb_status_flag(ctx, req, RPMB_PASSED);
		break;

	default:
		update_rpmb_status_flag(ctx, req, RPMB_INVALID_COMMAND);
		break;
	}

	scsi_device_put(rpmb);
}

static irqreturn_t rpmb_irq_handler(int irq, void *data)
{
	struct rpmb_irq_ctx *ctx = data;
	Rpmb_Req *req = (Rpmb_Req *)ctx->vir_addr;

	if (!req)
		return IRQ_HANDLED;
	update_rpmb_status_flag(ctx, req, RPMB_IN_PROGRESS);
	queue_work(ctx->srpmb_queue, &ctx->work);
	return IRQ_HANDLED;
}

static int srpmb_setup(struct device *dev, int virq)
{
	struct rpmb_irq_ctx *ctx;
	struct arm_smccc_res res;
	irq_hw_number_t hwirq;
	int ret;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	ctx->dev = dev;
	ctx->irq = virq;
	spin_lock_init(&ctx->lock);

	/* the SCSI device chain carries no DMA configuration: use the first parent that has one */
	{
		struct device *dma_dev = dev;
		while (dma_dev && !dma_dev->dma_mask)
			dma_dev = dma_dev->parent;
		if (dma_dev)
			dev = dma_dev;
	}
	ctx->vir_addr = dma_alloc_coherent(dev, sizeof(Rpmb_Req) + RPMB_BUF_MAX_SIZE,
					  &ctx->phy_addr, GFP_KERNEL);
	if (!ctx->vir_addr) {
		dev_err(dev, "dma_alloc_coherent failed on %s\n", dev_name(dev));
		return -ENOMEM;
	}

	ctx->srpmb_queue = alloc_workqueue("srpmb_wq", WQ_MEM_RECLAIM | WQ_UNBOUND | WQ_HIGHPRI, 1);
	if (!ctx->srpmb_queue)
		return -ENOMEM;
	INIT_WORK(&ctx->work, srpmb_worker);

	hwirq = irqd_to_hwirq(irq_get_irq_data(virq));

	ret = request_irq(virq, rpmb_irq_handler, IRQF_TRIGGER_RISING, "srpmb", ctx);
	if (ret) {
		dev_err(dev, "request_irq(%d) failed: %d\n", virq, ret);
		return ret;
	}

	arm_smccc_smc(SMC_SRPMB_WSM, ctx->phy_addr, hwirq, 0, 0, 0, 0, 0, &res);
	if (res.a0) {
		dev_err(dev, "SMC_SRPMB_WSM failed: 0x%lx\n", (unsigned long)res.a0);
		free_irq(virq, ctx);
		return -EIO;
	}

	dev_info(dev, "secure RPMB proxy ready (virq %d hwirq %ld buf %pad)\n",
		 virq, (unsigned long)hwirq, &ctx->phy_addr);
	return 0;
}

/* GIC SPI for the secure RPMB handshake; 225 on t2s, so hwirq = 225 - 32 = 193. */
static int hwirq = 193;
module_param(hwirq, int, 0444);
MODULE_PARM_DESC(hwirq, "GIC SPI hardware number for the secure RPMB interrupt");

static int __init t2s_srpmb_init(void)
{
	struct of_phandle_args oargs = { .args_count = 3 };
	struct scsi_device *sdev;
	struct device_node *gic;
	struct file *bfile;
	int virq, ret;

	bfile = bdev_file_open_by_path(SDA_BLOCK_NAME, BLK_OPEN_READ, NULL, NULL);
	if (IS_ERR(bfile)) {
		pr_err("%s: cannot open %s: %ld\n", __func__, SDA_BLOCK_NAME, PTR_ERR(bfile));
		return PTR_ERR(bfile);
	}
	sdev = file_bdev(bfile)->bd_disk->queue->queuedata;
	pr_info("%s: sda sdev %px\n", __func__, sdev);
	if (!sdev || scsi_device_get(sdev)) {
		fput(bfile);
		return -ENODEV;
	}
	fput(bfile);

	gic = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (!gic) {
		pr_err("%s: no gic node\n", __func__);
		scsi_device_put(sdev);
		return -ENODEV;
	}
	oargs.np = gic;
	oargs.args[0] = 0;                /* GIC_SPI */
	oargs.args[1] = hwirq;
	oargs.args[2] = IRQ_TYPE_LEVEL_HIGH;
	virq = irq_create_of_mapping(&oargs);
	pr_info("%s: mapped hwirq %d -> virq %d\n", __func__, hwirq, virq);
	of_node_put(gic);
	if (!virq) {
		scsi_device_put(sdev);
		return -ENOMEM;
	}

	ret = srpmb_setup(&sdev->sdev_gendev, virq);
	if (ret)
		scsi_device_put(sdev);
	return ret;
}

static void __exit t2s_srpmb_exit(void)
{
}

module_init(t2s_srpmb_init);
module_exit(t2s_srpmb_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Secure RPMB proxy for Exynos 2100 (t2s)");

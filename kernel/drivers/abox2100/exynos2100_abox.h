/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Messages exchanged with the firmware of the Exynos2100 ABOX audio DSP.
 *
 * Adapted from nyl's exynos2400 implementation (same Calliope IPC ABI;
 * IOVA bases verified identical against the E2100 vendor abox.h).
 */

#ifndef __LINUX_REMOTEPROC_EXYNOS2100_ABOX_H
#define __LINUX_REMOTEPROC_EXYNOS2100_ABOX_H

#include <linux/sizes.h>
#include <linux/types.h>

struct rproc;

/* Identifiers of the messages, in the first word of a message. */
enum abox_ipc_id {
	ABOX_IPC_RECEIVED,
	ABOX_IPC_SYSTEM,
	ABOX_IPC_PCMPLAYBACK,
	ABOX_IPC_ABOX_CONFIG = 10,
};

/* Types of the system messages. */
enum abox_system_msg {
	ABOX_SYSTEM_SUSPEND = 1,
	ABOX_SYSTEM_RESUME,
	ABOX_SYSTEM_BOOT_DONE,
	ABOX_SYSTEM_CHANGE_GEAR,
	ABOX_SYSTEM_CHANGED_GEAR = 9,
	ABOX_SYSTEM_REPORT_LOG = 0x10,
	ABOX_SYSTEM_REPORT_DUMP = 0x20,
	ABOX_SYSTEM_REPORT_FAULT = 0xfa,
};

/* System message that the firmware is told to be in recovery with */
#define ABOX_SYSTEM_RECOVERY_ACTIVE	0xdf

/*
 * Types of the configuration messages, the SIFS n is for the n-th playback
 * input of the mixer. E2100 (universal2100 abox_ipc.h): SIFS0-6 rates 1-7,
 * SIFM0-7 rates 8-15, SET_SIFS0_FORMAT = 0x11. (E2400 uses 21+n because it
 * has 12 SIFM rates first; nyl's macro must not be copied verbatim.)
 */
#define ABOX_CONFIG_SIFS_RATE(n)	(1 + (n))
#define ABOX_CONFIG_SIFS_FORMAT(n)	(0x11 + (n))

/* Types of the PCM playback/capture messages. */
enum abox_pcm_msg {
	ABOX_PCM_OPEN = 11,
	ABOX_PCM_CLOSE = 12,
	ABOX_PCM_HW_PARAMS = 14,
	ABOX_PCM_PREPARE = 16,
	ABOX_PCM_TRIGGER = 17,
	ABOX_PCM_POINTER = 18,
	ABOX_PCM_CONFIG = 20,
};

/* Address of the buffer of the n-th RDMA in the address space of the DSP */
#define ABOX_IOVA_RDMA_BUFFER(n)	(0x91000000 + SZ_1M * (n))

#define ABOX_IPC_BUNDLE_SIZE	740

struct abox_ipc_system_msg {
	u32 msgtype;
	s32 param1;
	s32 param2;
	s32 param3;
	u8 bundle[ABOX_IPC_BUNDLE_SIZE];
};

struct abox_ipc_pcm_msg {
	u32 msgtype;
	u32 pcm_id;
	u32 param1;
	u32 param2;
	u32 param3;
	u32 param4;
	u8 reserved[ABOX_IPC_BUNDLE_SIZE - 8];
};

/**
 * struct abox_ipc_msg - message of the firmware
 * @ipcid: one of enum abox_ipc_id
 * @task_id: task the message is for, 0 for the system messages
 * @system: body of a system message
 * @pcm: body of a PCM message
 */
struct abox_ipc_msg {
	u32 ipcid;
	u32 task_id;
	union {
		struct abox_ipc_system_msg system;
		struct abox_ipc_pcm_msg pcm;
	};
};

typedef void (*abox_ipc_handler_t)(void *priv, const struct abox_ipc_msg *msg, size_t size);

int abox_ipc_send(struct rproc *rproc, const struct abox_ipc_msg *msg, size_t size);
int abox_ipc_register_handler(struct rproc *rproc, u32 ipcid, abox_ipc_handler_t handler,
			      void *priv);
void abox_ipc_unregister_handler(struct rproc *rproc, u32 ipcid, abox_ipc_handler_t handler);
int abox_map_buffer(struct rproc *rproc, u32 iova, phys_addr_t pa, size_t size);
void abox_unmap_buffer(struct rproc *rproc, u32 iova, size_t size);

#endif /* __LINUX_REMOTEPROC_EXYNOS2100_ABOX_H */

/* SPDX-License-Identifier: GPL-2.0 */
/*
 * PMU / secure monitor shim for the Exynos 2100 (EVT1) integrated modem.
 *
 * Replaces the vendor cal-if (pmucal_cp) and exynos-smc interfaces used by
 * the CP interface driver. Sequences are taken from the vendor kernel's
 * drivers/soc/samsung/cal-if/exynos2100/pmucal_cp_exynos2100.h.
 */
#ifndef __P3S_CAL_CP_H__
#define __P3S_CAL_CP_H__

#include <linux/types.h>

/* Secure monitor calls used by the CP interface */
#define SMC_ID		0x82000700
#define SMC_ID_CLK	0x82001011
#define SSS_CLK_ENABLE	0
#define SSS_CLK_DISABLE	1

int p3s_cal_cp_setup(void);

/* All of these return 0 or a negative errno (cal_cp_status: 0/1 or errno) */
int cal_cp_init(void);
int cal_cp_status(void);
int cal_cp_reset_assert(void);
int cal_cp_reset_release(void);
int cal_cp_enable_dump_pc_no_pg(void);
int cal_cp_disable_dump_pc_no_pg(void);

/* True once this module has changed anything in the CP power registers */
bool p3s_cal_cp_touched(void);

/* Read-only register dump for debugging (debugfs) */
struct seq_file;
void p3s_cal_cp_dump(struct seq_file *m);

unsigned long exynos_smc(unsigned long cmd, unsigned long arg1,
			 unsigned long arg2, unsigned long arg3);

#endif /* __P3S_CAL_CP_H__ */

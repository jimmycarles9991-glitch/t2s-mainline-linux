/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Glue between the CP interface driver and the kernel it is loaded on:
 * module parameters, the platform device the module creates for itself and
 * the GIC interrupt mapping.
 */
#ifndef __P3S_PLATFORM_H__
#define __P3S_PLATFORM_H__

#include <linux/types.h>

struct platform_driver;

/* Map a GIC SPI (level, active high) to a Linux interrupt; <= 0 on error */
int p3s_map_spi(u32 spi);

/* Module parameters (p3s_main.c) */
extern int p3s_param_mem_map_on_cp;
extern int p3s_param_hw_rev;

/* modem_main.c */
extern struct platform_driver cpif_driver;

#endif /* __P3S_PLATFORM_H__ */

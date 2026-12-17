# Modem (CP) bring-up on t2s - survey and plan

Status: M0 survey (2026-12-17). Nothing written to CP hardware yet.

## What the modem stack is

Exynos 2100 has a Shannon CP (S5123) that runs its own firmware. The AP
only talks to it through shared memory + mailbox interrupts:

- AP2CP config/status SRAM: `0x14020000` (SBI status bits, mailboxes,
  kernel time, capability - see the stock `cpif` DT node)
- CP shared memory (DRAM): `cp_rmem1` = `0x8_90000000`, 160 MiB
  (pktproc queues, boot upload region)
- Mailbox IRQs: GIC SPI 476 (RESET_REQ), 477 (CP_ACTIVE)
- CP firmware lives in the `radio` partition (sda16); CP-side NV/EFS
  is `cpefs` on sdd1
- The CP is connected over PCIe (`s51xx_pcie` in stock cpif)

## Kernel interfaces the userspace stack needs

From PhialsBasement/s21-modem (p3s, Exynos 2100, downstream kernel):

- `/dev/umts_boot0` - CP boot device (firmware upload + boot handshake)
- `/dev/umts_ipc0` - IPC 4.1 channels to CP
- `/dev/umts_rfs0` - NV/RFS server
- `rmnet*` netdevs - mobile data

Their userspace (`rfsd.py`, `cpboot.py`, `modemd.py`, `mm_bridge.py`,
`ims_agent.py`) is device-agnostic enough to reuse once the kernel side
exists. It runs on the same Exynos 2100 Shannon modem family.

## Stock source map (reference/samsung-stock-kernel)

- `drivers/soc/samsung/cpif/` - ~26k lines:
  - `cp_btl.c` - boot device (fw upload, `/dev/umts_boot0`)
  - `modem_main.c`, `modem_utils.c`, `modem_variation.c` - glue
  - `ipc_io_device.c`, `modem_io_device.c` - char devices
  - `shm_ipc.c`, `link_device_memory*.c`, `link_rx/tx_pktproc.c` - shmem rings
  - `s51xx_pcie.c` - CP PCIe link
  - `modem_ctrl_s5100.c`, `modem_ctrl_s5000ap.c` - CP power/reset control
- PMU CP block registers (exynos9630 code path shows the layout):
  `0x3200` CP_CONFIGURATION, `0x3204` CP_STATUS, `0x3220` CP_OUT,
  `0x3224` CP_IN, `0x3240..` CP_INT_* - exact offsets for 2100 TBD
- Stock DT `cpif` node holds the whole SBI/mailbox/shmem layout.

## Milestones

- M0 survey - DONE (this doc)
- M1 (in progress): CP power/clock/reset bring-up.
  Read-only PMU CP block captured on #604 (2026-12-17):
  +0x3200 CP_CONFIGURATION=0x1, +0x3204 CP_STATUS=0x1,
  +0x3208 CP_STATES=0x10, +0x320c CP_OPTION=0x0,
  +0x3210 CP_CTRL_NS=0x0, +0x3220 CP_OUT=0x60, +0x3224 CP_IN=0x0.
  RESOLVED (from Android's live DT via adb+su, 2026-12-17): there are
  no CP power/reset GPIOs on t2s - CP control is mailbox-based:
  - cp_mailbox: reg 0x15940000 (0x200), 10 shared regs at +0x100,
    use_sw_reset_reg=0, IRQs SPI 11, 12, 13 (level high)
  - cpif: ap2cp_cfg_addr 0x14020000, RESET_REQ/CP_ACTIVE IRQs
    SPI 476/477
  - cp_shmem: memory-region = <cp_rmem, cp_rmem1> (cp_rmem1 at
    0x8_90000000, 160 MiB)
  Full property dump saved: reference/stock-device-tree/android-live/
  modem-dt-dump.txt
  Mailbox comparison (mcu_ipc.c vs mainline exynos-mailbox.c):
  vendor INTGR0 @0x8 matches the exynos850 variant's doorbell, but
  the vendor block also has INTCR0 0xc / INTMR0 0x10 / INTSR0 0x14 /
  INTMSR0 0x18 and RX interrupts, while mainline's driver is
  polling/doorbell-only (mask at 0x24 for 850, IRQs handled by the
  mailbox consumer in vendor code). Plan: add a small t2s variant
  to exynos-mailbox (or a thin exynos-cp-mbox driver) exposing the
  RX IRQ through the standard mbox framework.
- M2 (started 2026-12-17): `/dev/umts_boot0` - firmware upload from `radio`,
  boot handshake.
  KEY FINDING: CP boot is an EL3 SMC service owned by the secure firmware
  (harx): SMC_ID 0x82000700 (+ SMC_ID_CLK 0x82001011 gate around it,
  0=enable 1=disable), modes from modem_prj.h (0 NORMAL, 1 DUMP,
  2 RE_INIT, 5 REQ_CP_RAM_LOGGING, 7 MANUAL, 11 EXT_BAAW, 12 VSS).
  HARDWARE-VERIFIED: t2s_cp_smc.ko (kernel/drivers/misc/t2s_cp_smc.c)
  loaded on #611: clk enable ret=0, mode 5 ret=0 (success),
  clk disable ret=0. The EL3 CP service is fully usable from mainline.
  SHMEM MAP (from Android live DT cp_shmem/regions):
    rmem0 = 0x8_80000000 (216 MiB): CP idx0 off 0 208MiB,
                                   VSS idx1 off 208Mi 8MiB
    rmem1 = 0x8_90000000 (160 MiB): IPC idx3 off 0 8MiB,
                                   PKTPROC idx6 off 8Mi 16MiB,
                                   PKTPROC_UL idx7 off 24Mi 16MiB,
                                   L2B idx2 off 40Mi 86MiB,
                                   BTL idx5 off 126Mi 32MiB
  IPC header init ported (t2s_cp_shmem_init in t2s_cp_smc.c) exactly per
  stock link_device.c: offset table +0x60..0x70 = cmsg 0xc0, srinfo
  0x300, clk_table 0x200, buff_desc 0xc00, capability 0xa0; capability
  words zeroed. VERIFIED on #611: readback table[0x60]=0xc0.
  Repeated mode-5 SMC returns 0x10 = CP_ALREADY_ENABLE_CPMEM_ON
  (stateful EL3 service; benign).
  CP FIRMWARE (radio sda16, read-only TOC decoded 2026-12-17):
    TOC header (6 entries) + entries: BOOT (bl, size 0x3b3c), MAIN
    (~64 MiB), VSS, NV, OFFSET, INFO - each with CP-view offset,
    size, CRC and id.
  COMPLETE BOOT FLOW (stock, now fully mapped):
    1. userspace cpboot parses the TOC and pushes chunks via
       IOCTL_LOAD_CP_IMAGE (struct cp_image{binary,size,m_offset,
       len,mode}) - kernel copies them into SHMEM_CP
       (link_load_cp_image, link_device.c:2362).
    2. IOCTL_START_CP_BOOTLOADER(NORMAL) -> start_normal_boot ->
       EL3 SMC mode 0, param2 = CP base + bl_size, param3 = CP base.
    3. EL3 verifies the signature, powers the CP, releases reset.
    4. CP handshake over SBI status; IOCTL_COMPLETE_NORMAL_BOOTUP.
  Next: implement the minimal version in t2s_cp_smc (map SHMEM_CP,
  copy BOOT+MAIN from radio, SMC mode 0) and observe the CP come
  alive - the CP has its own power domain, so AP risk stays low.
- M3: shmem IPC channels, `/dev/umts_ipc0`, `/dev/umts_rfs0`.
- M4: rmnet data path.
- M5: userspace stack bring-up (rfsd/cpboot/modemd).
- M6: IMS/VoLTE (s21-modem's ims_agent).

## Safety rules

- Never write a register unless the value/sequence comes from stock
  source or a live stock trace.
- Keep unrelated PMU blocks untouched (the 0x14e22000 lesson).
- The phone must keep booting Linux after every step; no CP change
  may touch the AP power/reset path.

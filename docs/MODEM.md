# Modem (CP) bring-up on t2s

Status 2026-12-18: **modem ONLINE on mainline**.

Working setup: the full stock cpif stack as an out-of-tree module ported
by the unboundsrv project (`reference/unboundsrv`, GPL-2.0,
`modules/p3s-cpif`), plus the s21-modem userspace stack (`rfsd`,
`cpboot`, `modemd`, `radio_on`). Verified on t2s:

- CP boots, UDL handshake, `COMPLETE_NORMAL_BOOTUP`, `modem_state ONLINE`
- SBD rings work in both directions: AP->CP FMT/RFS frames are fully
  consumed by the CP (sbd/status rp == wp), CP messages received, NV
  served (read/write), and the CP file request for `FLL.bin` served
- SIM access works (ICCID/IMSI/MSISDN readable). Identity values are
  deliberately NOT recorded anywhere in this project's docs.
- NOT registered on a network yet (`signal 0`, PLMN `000000`): the
  remaining open item.

Earlier milestone (superseded but documented): CP boot from mainline via
the EL3 SMC service (power/reset, TOC/VSS/MAIN signature checks, mode 0)
was reverse-engineered and verified with our own loadable module
`kernel/drivers/misc/t2s_cp_smc.c`. The CP firmware analysis (main.bin)
is documented in the RE sections below.

Overall modem progress ~65%.

## Reproducing the working modem setup

Phone (Linux rootfs, root):

1. `insmod /root/p3s_cpif.ko` (build from `kernel/cpif-p3s`)
2. `cd /root/stack`
3. `rfsd.py --nv /root/nv_data.bin --file-dir /root/efs-files &`
   (the file service serves EFS files the CP asks for, e.g. `FLL.bin`
   from `/efs/root/FLL.bin`; source: `tools/modem/rfsd.py`)
4. `cpboot.py --nv /root/nv_data.bin --radio /dev/sda16`
5. `modemd.py --dev /dev/umts_ipc0 &` (and `umts_ipc1` for slot 1)
6. `radio_on.py --slot 0`

Module build (host):

```
cd kernel/cpif-p3s
make -C /home/tom/s21/linux M=$PWD ARCH=arm64 \
     CROSS_COMPILE=aarch64-linux-gnu- KERNELRELEASE=7.3.0-rc5 modules
```

Check state with `/sys/devices/platform/cpif/modem_state` and
`/sys/devices/platform/cpif/sbd/status`.

## Hardware

- Exynos 2100 + Shannon S5123 CP. The CP runs its own firmware; the AP
  talks to it over shared memory + mailbox interrupts.
- CP shmem: `cp_rmem` 0x8_80000000 (CP 208 MiB, VSS 8 MiB at +0xd000000),
  `cp_rmem1` 0x8_90000000 (IPC 8 MiB, pktproc, L2B, BTL 32 MiB).
- AP2CP_CFG 0x14020000 (must be 1 before the CP proceeds), cp_mailbox
  0x15940000 (doorbells, IRQ SPI 11-13), cpif IRQs SPI 476 (RESET_REQ) /
  477 (CP_ACTIVE). The AP/CP control messages live in IPC DRAM at
  cmsg (+0xc0), not in the SRAM.
- CP firmware in `radio` (sda16), CP NV/EFS in `cpefs`.
- CP power block: PMU 0x15860000, CP regs +0x3900..0x3944 (layout from
  stock `pmucal_cp_exynos2100.h`); CP_CTRL_S/NS are only writable via
  the EL3 SMC (READ_CTRL=3, WRITE_CTRL=4).

## Kernel interfaces needed

`/dev/umts_boot0` (boot), `/dev/umts_ipc0`, `/dev/umts_rfs0`, `rmnet*`.
Userspace reference: PhialsBasement/s21-modem (cpboot/modemd/rfsd).

## EL3 CP SMC (harx service)

SMC_ID 0x82000700, clock gate 0x82001011 (0=enable, 1=disable).
Modes (modem_prj.h): 0 NORMAL, 1 DUMP, 2 RE_INIT, 5 RAM_LOGGING,
7 MANUAL/TOC, 12 VSS; 8 = CHECK_CONTINUE, 0x100 = still checking.

VERIFIED boot order on t2s (every step returns 0):

1. PMU power init: CP_CTRL_S bit3, SYSTEM_OUT bit9, wait VGPIO bit29,
   CP_OUT bit22, CP_CONFIGURATION=1, wait CP_STATUS bit0/CP_IN bit4.
2. mode 5 - CP memory window.
3. mode 2 - RE_INIT.
4. load BOOT + MAIN from radio into SHMEM_CP.
5. mode 7 - TOC check (p2=CP base+boot size, p3=main size).
6. mode 12 - VSS (p2=CP base+boot size, p3=(vss size<<32)|main size).
7. mode 0|CP base - normal boot (p2=boot size, p3=main size):
   returns 0x100, then poll mode 8 until 0x0.

Missing any precondition made EL3 reset the AP (mode 0 earlier,
mode 12 returned 0x1f). CP power/reset also verified on hardware
(PMU CP block + CP_CTRL SMC sequence from stock pmucal).

## Next: mailbox + IPC

From disassembling the CP bootloader (BOOT TOC entry, ARM):

- It reads 8-byte messages and expects word[1] = 0x900D, replies
  0xA00D (byte1 0xD7 = boot channel); then expects 0x9F00 (not
  0x0F00), replies 0xAF00. Ring: tx head/tail IPC+0x20/0x24, buffer
  IPC+0x3000 (0x1fd000); rx head/tail +0x28/0x2c, buffer +0x200000.
- It branches on the magic at IPC+0: "BOOT" (0x424f4f54) enters the
  UDL handshake, 0xbdbd the normal IPC loop.
- AP2CP/CP2AP control messages live in IPC DRAM at cmsg (+0xc0:
  msg 0x0/0x4, united_status 0x8/0xc, kerneltime 0x34..); doorbell
  through cp_mailbox.
- Correct IPC offset-table values from the live DT: cmsg 0xc0,
  srinfo 0xf800, clk_table 0x200, buff_desc 0x800, capability 0xa0.
- The CP bootloader log ring is at IPC+0x7ff000 (count + chars); it
  is only written if the count is cleared before boot.

Mailbox: CMU_ALIVE is at 0x15800000 (the 0x18200000 cmu_id belongs to
pd_embedded_ssp - poking it reset the AP). Forcing MANUAL|CG_VAL on the
mailbox gates at 0x15802074/2084/2088/2094/20a0/20b8 works, INTMR0/
INTCR0 = 0xffff0000 arms the CP2AP IRQ (INTGR0 bit16, SPI 11), and the
AP2CP doorbell is INTGR at +0x1c bit0. Verified: CP status bit set,
CP2AP interrupt received (SR=0x10000). The next layer is the SIPC5
channel protocol on the rings (/dev/umts_boot0 etc.).

Plan: minimal mailbox driver (t2s variant of exynos-mailbox or a thin
cp-mbox driver) + legacy IPC rings + `/dev/umts_boot0`.

## SBD / IPC channel config (live DT, for the next step)

SBD region (stock sbd.h, IPC shmem): CTRL 0x0/0x400, CMD 0x400/0x400,
DESC 0x800/0xf800, buffers at 0x10000. Global desc {version,
num_channels, rpwp_array_offset}, then u16 rpwp[4][num_channels], then
per channel/dir buff_pos[]/buff_len[] arrays and the buffer area.

Channels (ch: format, ul x size, dl x size):

    0xeb umts_ipc0 FMT 16x4k 32x4k      0xec umts_ipc1 FMT 16x4k 32x4k
    0xf5 umts_rfs0 RFS 16x2k 512x2k     0xd7 umts_boot0 BOOT
    0xe1 umts_ramdump0 DUMP             0xf4 ipc_loopback0 FMT
    0x23 umts_cass RAW 16x2k 16x2k      0x01 umts_csd RAW 32x2k 64x2k
    0x19 umts_router RAW 16x2k 16x2k    0x1a umts_ciq0 RAW 16x2k 128x2k
    0x1c umts_dm0 RAW 16x2k 128x2k      0x21 smd4 RAW 16x2k 128x2k
    0x00 multipdp MULTI 512x2k 1024x2k  0x00 multipdp_hiprio MULTI 256x2k 1024x2k
    0x0a..0x11 rmnet0..7 NET (no SBD rings)

CP crash after INIT_END: PAL_INVALID_SIZE at hw_Shm_SBD.c:1329 ->
the SBD descriptor region must match this layout before the CP can
initialise its channels.

## Next-session playbook (CP-side SBD/IPC RE)

Goal: find MAIN's SBD/IPC contract. Facts to start from:

- MAIN is the `MAIN` TOC entry (radio b_off 0x3f60, size 0x3cfebd4),
  loaded at CP 0x40010000; ARM/Thumb-2 mixed code.
- AP view: IPC = 0x8_90000000 = CP 0x50000000 (CP = AP - 0x840000000).
- After boot MAIN rewrites the SBD region (IPC+0x800) and rpwp area;
  observed entries like {u16 8, u16 0x13eb} and 0x8NN13xx sequences.
- IPC+0x00/0x04 hold what look like CP timestamps (us).
- The CP never consumed AP-written UL FMT frames in our SBD layout.
- CP log ring IPC+0x7ff000 is a rolling ASCII log (clear count first).

Useful tools: Ghidra 11.x headless (ghwork container has the LK/ELF
setup), ShannonLoader (FirmWire) for Shannon image structure, the
s21-modem repo (reference/s21-modem) for the AP-side protocol, and the
CP's log ring as a live oracle.

Done 2026-12-18 (Ghidra 11.4 headless slices + full-image scans).
Anchors found in main.bin (VA, image base 0x40010000):

- hw_Shm_SBD.c source path string: 0x4096c532
- SBD debug-message table (with "[SHM SBD] The Number of Link
  Channel", "Check Magic Code", FMT/RAW ring messages): 0x4362d700
- hw_Shm_SBD code referencing it: functions around 0x40c76928
  (per-channel table entry 0x28 bytes, +4/+8 are u16 ring pointers,
  channel index via table 0x445efe82)
- PAL error string table (PAL_INVALID_SIZE etc.): 0x42bce1c8
- SBD string-table user code also at 0x40c5c06c, 0x4128f9a6,
  0x412b63f0

The IPC base 0x50000000 never appears in code as a direct
movw/movt/ldr literal - all occurrences are data tables. The CP
reaches the IPC through an internal config structure.

Ghidra decompilation of the CP SBD function at 0x40c76928 succeeded
(ARM:LE:32:v8, forced Thumb from the known start; saved as
artifacts/modem-work/decomp_40c76928.txt, 463 lines). Confirmed facts:

- per-channel SBD state structs at CP SRAM 0x461df494, stride 0x28:
  +0x18 read-index pointer, +0x1c write-index pointer, +0x20 ring
  size (u16), +0x22 buffer size (u16), +0x12/0x16 buffer pointers,
  channel lists are linked lists via the first word
- channel index map at 0x445efe82, channel struct table at
  0x4676bc00 (DMA descriptor area), buffers via secure DMA calls
- errors go through a PAL framework with the hw_Shm_SBD.c path and
  line numbers (e.g. 0x2df, 0x2e4, 0x30a, 0x319, 0x1720..)

Additional decompiled functions (pipeline in /home/tom/ghidra-work):
- 0x40c63bbe: SBD flow-control/space check
- 0x40cc964a: CP "active" handler - writes 0x83 (REQ_ACTIVE) to
  cmsg+4 (cp2ap_msg) and sets mailbox INTGR0 bit16. Later
  decompilation showed [ptr] is the cmsg base (0x500000c0), not the
  mailbox; it only writes, never reads ap2cp_msg (a status heartbeat).

The SBD-init function that parses the shared global descriptor is not
yet identified; the pipeline to do so is proven (slice + forced-Thumb
disassembly + DecompAt.java).

Steps:
1. Import main.bin into Ghidra as ARM (little endian), base 0x40010000.
2. Find stores to 0x50000000-range addresses (the IPC base is likely
   built via movw/movt in Thumb-2 or a literal pool).
3. Identify the SBD global descriptor writes (version/num_channels/
   rpwp_offset) and compare with stock sbd.h layout.
4. Identify the mailbox doorbell writes (the 0x83 value seen in the
   bootloader's mailbox helper) and the RX command parser.
5. Cross-check with the AP-side IPC4.1 frames captured from the FMT
   channel (main/sub/type sequences documented in PROJECT_STATUS).

## CP IPC base confirmed (2026-12-18)

Decompiled CP function 0x40c5bfe2 (hw_Shm_SBD.c) proves the CP reads the
same offset table the AP writes at IPC+0x60..0x70 (cmsg 0xc0, srinfo
0xf800, clk_table 0x200, buff_desc 0x800, capability 0xa0). The CP's
"active" handler (0x40cc964a) writes 0x83 (REQ_ACTIVE) to cmsg+4
(cp2ap_msg) and raises mailbox INTGR0 bit16. It never reads cmsg+0
(ap2cp_msg): it is a CP status heartbeat, not a request awaiting a
RES_ACTIVE answer. The remaining issue is the CP's FMT UL consumption
/ channel state. The IPC base itself lives in CP variable
0x42bcdff4 (set at run time from CP-internal config).

## Stock SBD capture (2026-12-18, Android ONLINE)

Captured from a working rooted stock boot (saved in
artifacts/modem-work/android_sbd_region.txt, _status.txt, _dmesg.txt,
_interrupts.txt):

- SBD: version 1, **num_channels 10**, rpwp_array_offset 0xF0C (matches
  the sbd.h layout math). ID order (CH: ULxSZ DLxSZ):
  0 cass 0x23 16/16, 1 ipc0 0xeb 16x4k/32x4k, 2 ipc1 0xec 16x4k/32x4k,
  3 rfs0 0xf5 16/512, 4 csd 0x01 32/64, 5 router 0x19 16/16,
  6 dm0 0x1c 16/128, 7 loopback 0xf4 16/32, 8 multiraw0 16->ch10
  256/1024, 9 multiraw1 ->ch11 512/1024.
  Earlier driver had 12 channels in DT order (smd4, ciq0 included,
  ipc0=ID2, rfs0=ID10) - every CP ring ID was shifted. FIXED in
  t2s_cp_smc.c.
- Mailbox IRQs in Android: cp_mbox_irq_0 = GIC SPI 11 (hwirq 43),
  irq_1 = SPI 12, irq_2 = SPI 13, cp_wdt = SPI 508.
- dmesg has the full working AP<->CP IPC exchange (LNK-TX/RX frames),
  useful as the protocol reference.

## Registration blocker (2026-12-18): CP hears no networks

Stock Android on the same phone/SIM registers (`08/03` reply reg_state HOME
within ~40 s of boot), so the hardware, SIM and antennas are fine. On
mainline the CP runs but measures nothing:

- `NET_PLMN_LIST` (0x08/04) scan returns count 0; `NET_REGIST` (0x08/05)
  reports reg_state none/limited; serving PLMN 000000; signal 0.
- RFS file service was incomplete: the CP opened `FLL.bin` (0x11), but our
  server answered with an NV-style reply and never handled `READ_FILE`
  (0x03 fd=1 len=0x90), so the file content never reached the CP. The file
  comes from `/efs/root/FLL.bin`. `tools/modem/rfsd.py` now implements the
  real file commands (open/read/write/lseek/close/get_file_info/
  get_handle_info) over `--file-dir`; verified serving FLL.bin live
  (open -> read 144 -> close).
- The CP log page (last 4 KB of IPC) can be captured: the p3s_cpif module
  dumps and clears it 10 s after boot, but `mif_info` is gated on the
  module parameter `verbose=1`. At that point it holds only the bootloader
  banner ("S5123AP EVT1.1 ... Ready => FIN. Run."), not MAIN's messages.
- Restoring the pristine EFS `nv_data.bin` changes nothing: the CP
  re-migrates it on first write and still does not register. Consecutive
  CP NV writes are normal incremental NV item updates (one-byte-shifted
  blocks, few real diffs), not a corruption loop.
- Also ruled out: SIM init (PIN status READY -> INIT_COMPLETE, IMSI/ICCID
  readable), CP time (kerneltime is only set on suspend/resume/LCD in
  stock), band selection (0x08/07 reports all-ones), mode 0x0b, attach 1.
  `NET_PLMN_SEL` reads 0x05 and SET auto/attach/manual get no CP reply.
- `MISC 0x0a/0x10` with `[01 xx 00]` reproducibly switches on the CP's
  NET status stream on umts_ipc1 (08/05, 08/3c, 08/03 every few s);
  0 frames without it. The stream shows reg_state none/limited
  (CS status 8, PS status 1), PLMN 000000, and 08/3c entries with
  rat 0xff/0x21 and u16 values 0x0578/0x1388 (not decoded).
- Requesting a PLMN scan wedges the CP's NET task: the scan reply never
  arrives afterwards and the periodic status stream stops. The CP is
  waiting on RF measurements that never complete.
- `NET_BAND_SEL`/`MODE_SEL`/`ACQ_ORDER` etc. are read-only guesses from
  libsamsung-ipc; the CP uses newer NET extension subs (0x36/0x38/0x3c).
- Manual PLMN selection to the SIM's home PLMN, mode auto, attach and
  SMS/PB device-ready commands change nothing.
- A full PLMN scan really does take ~130 s and then returns count 0 -
  the CP swept the bands and measured no network at all.
- RAT mode sweep (NET_MODE_SEL SET 0..12, read back per value) never
  changes the CP's reported RAT fields; valid values are 1,2,3,7,8..11.
- umts_atc0 (AT channel, ch 0x17, stock io_device_22) was added to the
  driver; the node appears but the CP never consumes the legacy RAW ring
  (TX head advances, tail stays 0), so no AT shell is available.
  The clk_table has no pending CP clock requests (parser "CT0", MIF 13 /
  CP 9 / MDM 3 levels written by the AP).
- Offset-table note: our board table uses srinfo 0xf800 / buff_desc 0x800
  while the stock t2s DT says srinfo 0x300 / buff_desc 0xc00 (both inside
  the SBD descriptor area anyway).

Open: RF init inside MAIN (can't read CP RAM from the AP: 0x880000000
reads as zeros; S2MPU-protected). Next options: CP firmware RE (Ghidra,
main.bin base 0x40010000), or more AP-CP protocol experiments. The phone
registers fine on Android, so this is a software gap, not hardware.

## CP firmware RE (2026-12-18, Ghidra)

Toolchain: Ghidra 11.4 at `/home/tom/ghidra-work/ghidra` (needs
`JAVA_HOME=/usr/lib/jvm/java-21-openjdk`). Import a slice of main.bin as
raw binary with `-loader BinaryLoader -loader-baseAddr <VA> -processor
ARM:LE:32:v8`, then force Thumb via the TMode context register and
disassemble/decompile (script `DecompMany.java`, saved in
artifacts/modem-work/re/ with one decompilation). VA = 0x40010000 +
file offset.

Useful tables found in main.bin (file offsets; VA = +0x40010000):

- 0x16ca00: GMC event name table, {char *name, u32 id} pairs, e.g.
  GMC_EV_PLMN_NET_SCAN_REQ/RESULT/DONE/ABORT/TMEXP, GMC_EV_PLMN_SEL_REQ.
- 0x16cb10: PLMN selection result names in order (PLMN_SEL_CAMPED_ON_PLMN,
  OUT_OF_COVERAGE, FORBIDDEN_PLMN, ... PLMN_LIST_EMPTY, ...).
- 0x16cb98: PLMN result dispatch table, 16-byte entries
  {u32 code, u32 f1, u32 f2, u32 f3}; f* are Thumb pointers into the
  PLMN controller code around 0x4243xxxx (e.g. code 0 -> 0x42439dd7).
  The controller at VA 0x42439dd6 decompiles to a large state machine.
- The CP also has a full RF calibration/NV subsystem: item names like
  RX_GAIN_CAL_*, TX_POWER_CAL_*, TX_APT_CAL_RANGE_*, CAL_DONE_RFIC1,
  and RFIC names S5710/S5630 appear as strings.

Protocol probe: `MISC 0x0a/0x10` with `[01 xx 00]` switches on the CP's
NET status stream on umts_ipc1 (08/05, 08/3c, 08/03) - reproducible,
but no variant produced text CP logs. AT commands on /dev/umts_dm0 get
no reply (the DM channel is not an AT interface in this state).

### ShannonLoader session (2026-12-18)

Proper loader setup (much better than raw slices): ShannonLoader from
artifacts/modem-work/ShannonLoader built against Ghidra 12.2 (REA's
install at ~/.local/ghidra/ghidra_12.2_PUBLIC, JDK 25 from
PrismLauncher's java-runtime-epsilon) and installed in
Ghidra/Extensions/ShannonLoader. The input is a full modem image,
modem_full.bin, assembled from the radio TOC plus BOOT (cpboot.bin),
MAIN (main.bin), VSS (read from sda16 at 0x3d02b40) and the INFO tail at
0x4252fc0. The loader recovers the MMU map and loads all sections.

ShannonTraceEntry.py (run through the PyGhidra launcher, venv at
~/.config/ghidra/ghidra_12.2_PUBLIC/venv) typed 193604 trace entries.
Auto-analysis + ShannonRename.py then name functions from the debug
strings. Helper scripts: artifacts/modem-work/re/FindRfFunctions.java
(dump named functions, list RF/PLMN/CAL ones) and DecompCp.java
(decompile the function at given addresses).

## CP RAM read from Linux (2026-12-18)

While the CP is powered the AP's view of cp_rmem (0x8_80000000, 208 MiB)
reads as zeros; after a warm reboot with the CP off, /dev/mem returns the
real content (the region is "reserved" in /proc/iomem and survives the
reboot). Read page-aligned (a 4 KiB probe first, then 64 KiB steps): a
first 4 KiB test returned the CP TOC, and a full 208 MiB sweep worked.
The region mixes the loaded MAIN image, CP runtime data and AP early-boot
leftovers (Android DT strings, the AP kernel cmdline), so offsets do not
map linearly to main.bin - use content matching, not offset math.
Strings from the whole region: artifacts/modem-work/cpram_strings.txt.
Never read it while the CP is running (vendor code warns a read may fault
once the CP owns the memory).

## Android reference boot (2026-12-18)

Full stock dmesg captured from a rooted Android boot over adb
(`su -c dmesg`): artifacts/modem-work/android_full_dmesg.txt (18614
lines, starts at 24.8 s because the stock ring buffer had wrapped).
Parsed with tools/modem/parse_lnk.py.

Key fact: at 25.33 s the very first NET query already returns
reg_state 0x02 (HOME) with a real PLMN - the CP registers on its own
during boot, before any AP RIL command. So the AP-side command sequence
is not the trigger; the difference on mainline is in the CP's boot
environment. Stock also dumps no CP boot log into dmesg.

## Other Shannon/S5123 Linux ports (web research, 2026-12-18)

- **Pixel 6 (gs101, same S5123), mainline**: M8's `tinycbd`
  (m8l8th814n-eng/tinycbd) boots the CP on mainline via `/dev/umts_boot0`
  ioctls; `TheNoswad/pixel6-mainline-nura` runs calls/SMS/data with
  ModemManager's Shannon plugin. Their RFS generation differs from ours
  (8-byte header `u16 cmd,u16 seq,u32 len`, split NV files
  nv_normal/nv_user/nv_protected, confpack carrier config) and their cbd
  sends a `HANDOVER_BLOCK_INFO` (platform/modem_sku/rf_sub/rf_config) that
  the S21-generation cpif does not have. The physical SIM answers on
  umts_ipc1 there.
- **Pixel 9a (Tensor G4, s5300), mainline**: marcus/exynos-modem answers
  the CP's vendor channels (GEMS/OEM on oem_ipc1, RFS, boot supervision)
  and provides a `samsung-sit` protocol codec; ModemManager now has a
  Samsung SIT plugin.
- **Galaxy S9 (starlte, Exynos 9810), ztOS on mainline 7.1**: modem
  registration/data/SMS/calls work, but the modem boot daemon is
  Samsung's own Android `cbd` run from a read-only Android root
  (`zrn-android-root`), not a reimplementation. Their known quirk: if the
  modem goes deaf after a crash/forced reboot, one pass through TWRP
  (Samsung's kernel) brings it back - i.e. stock kernel-side one-time
  hardware setup that mainline does not do. Restarting only the modem
  daemon leaves it deaf; the modem service must restart too.
- **Galaxy S22 (Exynos 2200, S5300)**: unumS22linux also runs stock `cbd`
  in a Bionic sandbox with a private EFS copy; SMS/data work.
- Observed here: all S2MPS23 rails marked always-on in the t2s DT are
  enabled at runtime (checked by reading PMIC registers over ACPM with a
  test module), so a missing main-PMIC rail is not the cause.
- `grant-h/shannon_S5123`: a source-tree skeleton of the S5123 firmware
  extracted from debug messages (useful for Ghidra symbol names).
- Nothing found describing a deaf-CP fix; the other ports all use modem
  firmware generations/platforms with a different RFS/SIT contract.

## DSDS observation (2026-12-18)

With modemd on both channels, umts_ipc0 reports the physical SIM's IMSI
while umts_ipc1 returns a stale different IMSI from NV (no second SIM is
present) - the CP runs two stacks in DSDS. Both report no service. In the
stock Android capture both stacks report HOME. ds_detect is 2 (dual) on
both, matching the tray GPIO config the stock driver uses.

## Milestones

- M0 survey - DONE
- M1 CP power/reset/PMU/mailbox - DONE
- M2 CP boot + boot device - DONE
- M3 IPC channels (`umts_ipc0`, `umts_rfs0`) - ~95% (full cpif stack
  via the p3s-cpif port; SBD rings verified both directions)
- M4 rmnet data path - ~25% (rmnet0-7 net devices exist, no data test)
- M5 userspace stack - ~40% (rfsd/modemd/cpboot/radio_on run, SIM read
  works; network registration open)
- M6 IMS/VoLTE - 0%

## Safety rules

- Never write a register unless the value comes from stock source or a
  live stock trace.
- CP mailbox 0x15940000 and AP2CP SRAM 0x14020000: only through a
  driver with the block clocks enabled (raw /dev/mem access reset the
  phone).
- CMU_ALIVE mailbox gates live at 0x15802074/2084/... (CMU_ALIVE is
  0x15800000). Forcing MANUAL|CG_VAL there is safe (verified 2026-12-18);
  the 0x18200000 block belongs to pd_embedded_ssp and poking it reset
  the AP.
- Never clear CP_CONFIGURATION while the CP runs: it reset the AP
  (2026-12-18). CP shutdown needs the stock reset sequence (mailbox,
  dump_pc_no_pg, CP_CTRL assert via SMC, mailbox reset).
- Keep the fsync'ed `/root/cpboot.log`; expect resets if a precondition
  is missing.
- The phone must keep booting Linux after every step.

## Session 2026-12-19 (registration blocker narrowing)

Symptom on mainline unchanged: CP ONLINE, SIM/EFS/IPC/RFS all fine, but
NET reports no RAT at all (`08/05` -> `ff 01 01`, both CS/PS domains, both
DSDS stacks), serving PLMN 000000, signal 0; a 300 s radio-on retry and a
slot-1 radio-on change nothing. In Android the same CP firmware is HOME
on LTE (`08/05` -> `21 03 02`) within ~25 s of boot, before any AP RIL
command.

New evidence gathered this session:

- AP<->CP handshake words are IDENTICAL in Android and mainline boots
  (cmsg @ IPC+0xc0: ap2cp_msg 0x81, cp2ap_msg 0x83, ap2cp_united_status
  0x4022, cp2ap_united_status 0x22). Not the differentiator.
- Live Android DT (/proc/device-tree pulled in full): NO modem/RFIC
  supply consumers exist - RF power is not AP-DT modelled. Android's
  regulator class shows ~80 rails (vdd_g3d/mif/int, many LDOs) vs the
  port's 10; none are referenced by modem nodes, so this does not by
  itself name a missing RF rail.
- IPC shmem contains RF cal JSON fragments (NR_TX*_TM, LC_TX*_TM...),
  not the CP log ring. The last-4K log page (IPC+0x7ff000) is empty in
  both Android and mainline captures.
- CP log dump via IOCTL_GET_LOG_DUMP now WORKS in our p3s_cpif port
  (ported from stock modem_dump.c: cp_get_log_dump + save_log_dump for
  LOG_IDX_SHMEM/ACPM). LOG_IDX_VSS on a LIVE CP resets the phone -
  do NOT repeat; other regions are only safe in a CP dump state.
- Android has no debugfs, no kexec, and the ramdump indices on stock
  t2s are the same six as p3s - no MAIN-RAM dump region exists there
  either. CP main log ring remains unreadable.
- Ghidra RE (main.bin @ 0x40010000, ARM v8, forced Thumb; project
  cp_re in /home/tom/ghidra-work): PLMN result table fully decoded
  (34 named results, 3 handler ptrs each @ 0x4017cb98, dispatcher
  0x418dc316), GMC event table decoded (ids 0x34..0x72 incl.
  PLMN_NET_SCAN_REQ/RESULT/DONE/ABORT/TMEXP), PLMN state machine and
  service-mode command registry decompiled. RF debug strings have no
  32-bit pointer refs anywhere in the image (dead or table-indirected),
  so string-anchored RE cannot reach RF init directly. Helper scripts:
  DecompAt2.java, RefsTo.java in /home/tom/ghidra-work/scripts.

Remaining paths: CP crash-dump tooling (dump state only), or continued
MAIN RE of the L1 measurement request/complete/timeout path.

## Session 2026-12-20 (Android reference capture, PMIC, CP RAM, vendor-kernel attempt)

Captured the working Android boot as reference and attacked the registration
blocker from the remaining angles. Nothing registers yet; many hypotheses
are now retired.

**Android reference capture.** Built a Magisk module
(tools/modem/magisk-modem-capture, v1.1) that records dmesg, logcat, every
exec, cpif sysfs, regulators, interrupts, snapshots, init rc files and vendor
logs. Two runs pulled (artifacts/modem-work/android-capture-20261220*). Key
facts: the CP registers entirely on its own (NET indications from 11.3 s,
HOME 21 03 02 at 20.2 s) before the AP's first NET query (20.17 s), so the AP
command sequence is not the trigger. cbd boots the CP with
`cbd -d -t ss310 -P by-name/radio -bm -mm -B umts_boot0 -D umts_ramdump0
-n /mnt/vendor/efs -o s -o v`, staging TOC/BOOT/MAIN/VSS/NV/OFFSET
(NV from /mnt/vendor/efs/nv_data.bin, OFFSET = 512 KiB at CP+0).

**OFFSET explained, not retried.** Stock's `cpboot_spi_load_cp_image` sends
images over SPI; the bootloader consumes them as a stream and ignores
`m_offset`. Our port stages images in shmem at the TOC `m_offset`, so loading
OFFSET at CP+0 overwrites the staged BOOT image - loading it reset the phone
once (unproven but consistent). `cpboot.py`'s skip heuristic is correct for
the shmem path; stock cannot be copied 1:1 here. (The 512 KiB OFFSET region is
a slice of MAIN inside the radio partition.)

**AP-side commands: no effect.** On the port, NET 08/3a gets only a generic
ACK (0x80/0x80) and does not start the CP stream (stock does). Replaying
stock's init exchanges (0f/3a, 0f/3b, 26/02, 13/01, 11/28, 0a/70, 26/01,
0a/26) is accepted or ACKed but changes no state. NET field diff vs stock:
08/38 `01 80` vs `21`, 08/3b `05 80` vs `21 32 33 34 31`, 08/3c `01 80` vs
`01 00 00 00 02`, 08/07 all-ones vs `01 00 00 00 40` - the NET task answers,
its RF/L1 layer produces nothing.

**NV content retired.** Booting with the byte-identical stock EFS NV
(/root/nv_data.pristine.bin = artifacts/modem-work/nv_data.bin, md5 40f9817d)
changes nothing: reg_state 1, PLMN 000000.

**PMIC (S2MPS23).** New debugfs tool kernel/drivers/acpm-pmic/t2s_pmic_regs.c
(ACPM PMIC read/write). Enable field is bits 7:6: 0 off, 1 on-standby,
2 on-MIF, 3 on-normal; the PMIC has separate normal/standby register pages.
Enabled every S2MPS23 rail stock has on and the port had off - no change in
the CP's RF answers. Registers restored.

**cpif comparison with the Pixel 6 (gs101) port** (M8's modem/ driver, branch
gs101-7.2): no RF code on either side (nor in the vendor 5.4 kernel).
kerneltime is only set on suspend/resume/LCD in both. Our port carries more
CP power-path fixes than theirs (mailbox arm, reset release after power-down).
The cpif DT offset table matches stock exactly (cmsg 0xc0, srinfo 0xf800/
0x800, clk_table 0x200, buff_desc 0x800, capability 0xa0).

**Hardware side.** Mainline registers only ~10 regulators vs 46 enabled on
stock; vdd_mcu_1p8 turned out to be the SSP sensorhub rail, not RF. The clock
tree registers only a handful of clocks; unregistered CP clocks keep their
bootloader state. No RFIC supply or driver exists in the stock DT or kernel
either - the RFIC is entirely CP-controlled.

**CP RAM differential: blocked.** New tool kernel/drivers/acpm-pmic/
t2s_physmem.c (debugfs, ioremap plus memremap fallback) reads physical memory
without /dev/mem. Results: cpram_android.bin is all zeros (0/53248 pages) -
no valid Android reference exists; the port dump holds only the boot staging
mirror of the radio partition at CP+0 (~14 MiB); CP runtime memory is
S2MPU-protected (TCP/BTL regions return EFAULT); the ram console regions
(0x91200000, 0x92400000) hold nothing from our boots. A forced CP crash via
do_cp_crash is handled cleanly (WDT_RESET, phone stays up, modem recovers).
tools/modem/read_kcore.py noted: this kernel has no /proc/kcore.

**Vendor 5.4 kernel experiment (to fork kernel vs userspace): incomplete.**
Built the stock 5.4.242 kernel from reference/samsung-stock-kernel (scratch
copy /home/tom/vendor-kbuild, in-tree clang 11, local Kconfig stubs). New
tool bootloader/swap_ramdisk.py packs a kernel/ramdisk into a Samsung boot.img
v3 with AVB footer fixup. Extracted the 277 vendor modules (incl.
ufs-exynos-core, cpif) from the vendor_boot ramdisk and built a 48-module
initramfs closure. Attempts: (1) stock kernel + our C init + modules -
did not boot; (2) busybox-sh init + modules - bootloop; (3) kexec into the
vendor kernel from running mainline (patched kexec-tools with a KEXEC_VA_BITS
override) - instruction aborts because kexec-tools' arm64 placement cannot
determine the layout without /proc/kcore (target kernel is 39-bit VA,
running kernel 52 configured / 48 runtime). The boot partition was restored
from backup each time. No usable post-mortem channel yet: the stock ram
console regions readable from Linux contain no output of these boots.

**Web research (other Shannon/S5123 ports).** Pixel 6 mainline (M8's
tinycbd + oriole-rfsd + ModemManager Shannon plugin) is the only mainline
S5123 with registration: NV from EFS plus replay_region.bin from
modem_userdata, carrier config selection from confpack/cfg.db via SIT, and a
radio cycle recovers a stalled modem. PhialsBasement/s21-modem reports
registration/VoLTE/data working only on the downstream 5.4 kernel
(linux-samsung-p3s). unboundsrv (p3s mainline) boots and answers, no
registration tested (no SIM). Older ports run stock cbd inside an Android
rootfs (ztOS S9, unumS22linux). Mainline Exynos 2100 S5123 registration is
unproven everywhere.

Next: a working post-mortem channel for the vendor-kernel boot (fix
kexec-tools placement, or identify the real ram console), then finish the
kernel-vs-userspace fork. Alternatively MAIN RE of the 08/38/08/3c 0x80
error path.

## Session 2026-12-21 (Android boot hw trace, CP crash attempt)

Captured the working Android boot's hardware-side modem activity with the
Magisk capture module v2 and mined the stock cpif source. Evidence:
artifacts/modem-work/android-boot-trace-20261221.

- **Module v2** (tools/modem/magisk-modem-capture): new `hw` worker in
  collector.sh traces, from post-fs-data onward and without debugfs
  (Android has no debugfs; tracefs is mounted), the `clk:clk_*`,
  `regulator:regulator_*` and `power:power_domain_target` tracepoints plus
  kprobes (module-qualified `MODULE:sym`) on the CP power/boot path
  (`cpif:power_*`, `link_*`, `shmem_*`, `mcu_ipc:cp_mbox_*`,
  `cmupmucal:cal_clk_*`/`pmucal_cp_*`, `exynos_pd:*`). Config:
  `TRACE_HW`, `KPROBE_MODEM`, `HW_BUFFER_KB`. Analyzer:
  `tools/modem/analyze_hw_trace.py`.
- **Result: the AP kernel switches on NO modem clocks and NO modem
  regulators for the CP - neither at boot nor on a cbd restart.** The clk
  framework trace (whole boot to boot_complete) shows only unrelated
  consumers (UFS, PERIC, DPUB, MFC, AUD...). cpif performs CP PMU
  power-on/reset, mailbox arming, shmem and SBD init only. `cal_clk` IDs
  seen in the trace are CPU/MIF DVFS mux/div toggles, not CP.
- The stock cpif source (reference/samsung-stock-kernel/drivers/soc/samsung/cpif)
  confirms this: the AP only writes the clock-level table
  (`write_clk_table_to_shmem`, parser "CT0", MIF/CP/MDM tables) into shmem
  when FMT+RFS are opened. There is no AP-side clock-request handler; CP
  clock control happens on the CP side / ACPM, not in the AP driver.
  (`kernel/cpif-p3s` is the same driver ported.)
- CP power PMU sequences are `pmucal_cp_exynos2100.h` (init/status/reset/
  release/active-clear) - identical to what t2s_cp_smc implements;
  `pmucal_cp_initialize()` runs at boot from cmupmucal (dmesg 1.0 s).
- **Forced CP crash attempt** (do_cp_crash, write-only sysfs, approved by
  the user): handled as "CP Crash by USER" - CP_CRASH_REQ -> CP_CRASH_ACK ->
  CRASH_EXIT -> cbd restarts the CP in ~1 s. The CP recovered ONLINE and
  both DSDS stacks re-registered. **cbd did not collect a dump** in this
  production config (no files under /data/vendor/log/cbd, ramdump empty).
  The dump path needs a CP dump boot, which the forced-user crash does not
  take.
- `umts_dm0` (EXYNOS_CH_ID_CPLOG, ch 81) reads no data - CP logging is off,
  CP internal logs remain inaccessible without a dump.
- File-open kprobe (`r:tget getname_flags name=+0(+0($retval)):string`)
  works for per-process tracing. On a warm CP restart cbd opens only
  nv_data.bin/factory.prop itself; rild owns rfs0 and no FLL.bin open was
  observed (CP RAM survives a warm reset, so the CP likely reuses its EFS
  cache). Useful for cold-boot comparisons.
- Conclusion: AP-side RF supplies/clocks are not the differentiator
  between Android and mainline. The remaining gap is CP-internal (RF init,
  cal data) or state the bootloader leaves behind. Next: CP firmware RE, or
  a real CP dump (dump-boot path, not the forced-user crash).

### CP diagnostic (SDM) channel, same session

- `tools/modem/sdm_capture.c` (static aarch64 helper, runs on the phone):
  opens `/dev/umts_dm0` (EXYNOS_CH_ID_CPLOG, ch 81) and writes an SDM
  session (frame format + command tables from SCAT and the Flock-You
  SHANNON_INTEGRATION notes). Both the classic SCAT sequence (magic
  0x41414141) and the Exynos 5400 vendor-daemon sequence (bare stop,
  open-session, magic 0x006f6f47) were tried.
- The CP consumes the SDM packets (SBD TX rp advances with wp on dm0) but
  never answers: RX rp/wp stay 0, no CONTROL_START_RESPONSE, no frames.
- cbd derives the CP debug level from the boot cmdline
  (`androidboot.debug_level=0x4f4c sec_debug.level=0`, -> `cp_debug=0`) and
  the `persist.vendor.cbd.debug_cp_opt` property overrides it
  (`check_debug_cp_opt: cp_debug=1 overwritten by prop=1`). Values 1 and
  255 were accepted, but dm0 still stayed silent after a cbd restart - the
  property alone does not start the CP diag/log task.
- BTL: ShannonBaseband's btltool can decode BTL logs from CP dumps, but
  our CP RAM dumps contain no BTL container (no BTL:/SLOG/CBUF/BUF1
  magic) - only a "BBTL" coincidence inside compressed data.

Resources for the CP side: grant-h/shannon_S5123 (S5123 code skeleton
from debug strings, for Ghidra names), grant-h/ShannonBaseband
(ShannonLoader + scripts + BTL tool), FirmWire (full-system modem
emulation; a copy already lives in artifacts/modem-work/FirmWire),
SyNSec-den/Loris (stateful baseband fuzzing framework).

### Web research follow-up (same session)

- SCAT issue #27: Samsung's START DIAG magic check is strict and the
  magic is firmware-specific; SCAT's default is 0x41414141 and the real
  magic is "available on the baseband firmware itself" by disassembly.
  6grok (native SDM capture, Rust, adapted from SCAT) also just uses
  0x41414141 as DEFAULT_START_MAGIC. The S5123 magic is not published.
- Service-mode debug menu (XDA): `ro.cp_debug_level=[0x5500,0x55FF]`
  toggles "MODEM CP Ram Dump"; the phone has 0x494d ("MI" = mid).
  `resetprop ro.cp_debug_level 0x5500` + cbd restart does NOT change
  cbd's cp_debug (it is derived from sec_debug.level / cmdline and
  persist.vendor.cbd.debug_cp_opt only) - dead end, property restored.
- The cp_debug partition is a ZIP with the CP debug database for this
  exact firmware: const.bin (12.7 MiB) and trace.bin (13.6 MiB, DBT:
  trace database). Extracted to artifacts/modem-work/cp_debug-20261221/
  - usable with SCAT's trace decoder if CP trace data is ever captured.
- BTL: a Pixel 9 Shannon RE write-up confirms CONFIG_CP_BTL needs
  baseband-side changes before log data is sent to the AP; matches our
  dumps having no BTL container.
- ModemServiceMode.apk (service mode app) references CP_RAMDUMP and
  /data/misc/radio/ramdumpmode.txt (file absent); cbd does not read it.
  The CP-based-log / forced-dump menu path is not reproduced from it.
- DM (diagnostic monitor) source paths exist in main.bin
  (HIU/UtilityAgent/DM/Code/Src/dmControlMsgHandler.c etc.) plus strings
  "@[DM]Magic code: %x UE Config: %x", "@[DM] Invalid Magic Code",
  "@[DM]Magic code sequence check enabled". The format-string VAs have
  no direct 32-bit literal references in main.bin, so the magic check has
  to be located through the ShannonLoader memory map / trace table, not
  by naive string xrefs.

## Session 2026-12-22 (Shannon task table + DM magic)

New standalone tools in tools/modem/ (no Ghidra needed):

- `parse_trace_entries.py` - extracts all TraceEntry records ("DBT:"
  structs, 28 bytes) from a ShannonLoader ELF: 188689 entries in
  modem_s5123.elf -> artifacts/modem-work/trace_entries.txt
  (address, level, module, file:line, message).
- `elf_slice.py` - focused VA-range ELF slice for Ghidra (keeps
  original addresses, drops section headers).
- `find_string_refs.py` - resolves Thumb-2/ARM movw/movt pairs to
  target addresses; the trace macro builds message pointers this way,
  so 32-bit literal searches miss them. 233 of the 188k message
  strings are referenced this way; DM/HDLC strings are not.

**Task table recovered from static data** (task struct layout:
+0x0c TaskID, +0x10 stackbase, +0x24 name ptr, +0x2c stacksize,
+0x30 main fn, +0x34 pre-main fn; structs at 0x42bd23c0 stride 0x240).
Notable entries: DM main 0x4239de2d (pre 0x423ba0dd), DM_TX
0x4239e0ab, LTE_DM 0x423aad5d, BTL 0x4239c9fd, PacketHandler
0x423b1517, LteRrc 0x423ab92d, NR_MTM 0x423afdf1.

**DM magic check decoded** (dmProcDmStartReq at 0x420e253e, called
from the control dispatch at 0x420d671c for group 0 cmd 0):
the 4-byte magic at message payload offset 0 is compared against a
sorted set of constants (as the CP reads them LE): the AP-sent byte
strings are `TEMS`, `PART`, `FoIn`, `34dc12fe`, `STI\0`, `PST\0`,
`a5804c3e`, `ANTE`, `INNO`. A match starts the trace session
(0x41d8fxxx trace control); anything else logs "Invalid Magic Code".

**Live probe result:** with the full modem stack up (CP ONLINE) all
magics - and non-magic commands (trace table get 0x56, status get 0x54,
trace start 0x50) - are consumed by the CP (umts_dm0 TX rp==wp
advances) but NOTHING is ever sent back (RX rp/wp stays 0). The gate
is below the magic compare: HDLC delivery or DM task state. Also
the umts_atc0 legacy RAW ring is never consumed by the CP - AT and DM
both silent suggests HIU utility tasks may not be running.

Ghidra headless on the ARM slice is being used for the DM code
(dmControlMsgHandler 0x420d671c, dmStartMsgProc 0x420e253e); note
Ghidra 12 needs PyGhidra for Python scripts, so the ShannonLoader
python scripts only run through the pyghidra launcher
(~/.config/ghidra/ghidra_12.2_PUBLIC/venv).

## Session 2026-12-22 (stock cbd on mainline; CP address-space corrections)

The big new capability: **Samsung's own `cbd` runs on mainline** and boots the
CP. cbd + libs were already on the phone (/vendor/bin/cbd, bionic root at /,
from the 2026-12-20 pull). `cbd -d -t ss310 -P by-name/radio -bm -mm
-B umts_boot0 -D umts_ramdump0 -n /mnt/vendor/efs -o s -o v` needs:
chmod 666 on /dev/sda16, /dev/umts*, nv_data.bin(.md5), 777 /mnt/vendor/efs,
/data/vendor/log/cbd, and /mnt/vendor/efs/factory.prop with
ro.multisim.simslotcount=2. It loads TOC/BOOT/MAIN/VSS/NV/OFFSET over the UDL
protocol (stages 1-5), runs the same security_req sequence (7, c, 0), does the
0x900D/0x9F00 handshake and COMPLETE_NORMAL_BOOTUP.

**Result: still not registered** (NET 08/05 reg_state 1, PLMN 000000, signal 0)
even under stock cbd. So the userspace boot path is ruled out; the remaining
difference between Android and mainline is kernel/EL3-side state. One noted
difference: under cbd the 08/05 RAT byte reads 0x21 (stock-like) instead of
0xff seen under cpboot.py; unexplained.

Other findings:
- DM stays silent under both boots (all accepted magics + full SCAT
  sequence). The CP trace/log output is gated in production firmware
  (debug level 0); dmProcDmStartReq itself sends no start response, trace
  data would only flow once the trace engine is configured.
- CP memory is in a 36-bit address space: cp_rmem 0x8_80000000,
  cp_rmem1 0x8_90000000 (nine hex digits!). /proc/iomem on the live phone:
  880000000-88d7fffff reserved (cp_rmem), 890000000-899ffffff reserved
  (cp_rmem1), 89a800000-89cffffff reserved. Previous notes that dropped a
  digit read ordinary low RAM instead. /dev/mem cannot read cp_rmem1 while
  the CP runs; use the t2s_physmem debugfs module (ioremap/memremap in
  kernel space): insmod /root/t2s_physmem.ko; echo "<phys> <size>" >
  /sys/kernel/debug/t2s-physmem/map; dd if=.../data.
- BTL (0x896e00000, 32 MiB) is genuinely empty; the CP RAM logging SMC
  (mode 5) returns 0 when the CP is off but does not make the CP log.
- The IPC bootloader log ring at IPC+0x7ff000 holds real text only when
  the ring count is cleared before boot (stock cbd does): under cbd it shows
  the bootloader's NV decompression lines ("Normal Un_compress ok",
  "Protected Un_compress ok", "Version 661214434 CheckVersion ... nvStatus 0",
  "UpTimer Init: Complete.", LOTID ...). MAIN does not log there.
- OFFSET (TOC entry, 512 KiB at radio+0x80000) is a zero-filled duplicate
  slice of MAIN (CP VA 0x4008c0a0); ShannonLoader skips it as informative,
  stock cbd stages it harmlessly in the UDL path. Not a registration factor.
- cbd source: LineageOS android_hardware_samsung_slsi-linaro_exynos
  cpboot_v3/ (BootDumpModap, BootDump, ProtocolSipc, Srinfo, main...).

### CP dump path attempted (same session)

Goal: make stock cbd collect a CP RAM dump so CP RF state becomes visible.
The dump in cbd is gated in status_loop() (main.cpp): it only runs when
debug_level != DBG_LOW and debug_cp_opt == DBG_CP_NORMAL. Log::check_debug_level
reads ro.boot.debug_level, or /proc/cmdline "sec_debug.level="/"sec_debug.enable=".
No properties are served on our bionic root, so the cmdline was faked for cbd
only: unshare -m; mount --bind of a file containing the real cmdline plus
sec_debug.level=1 over /proc/cmdline; then start cbd. This worked (cbd logged
debug_level != DBG_LOW and took the dump path on a forced CP crash via
/sys/devices/platform/cpif/do_cp_crash).

What happened: cbd dumped SHMEM and L2B regions (0 bytes each), power_reset
CP_BOOT_MODE_DUMP ok, loaded TOC+BOOT in dump mode, then
"std_security_req: security_req: 1:3b3c:0:0" -> bootdump_ioctl security_req()
error 13 (EACCES) -> "dump: ERR! security check fail". EL3 rejects SMC mode 1
(CP_BOOT_MODE_DUMP) on this device; the CP was left in CRASH_EXIT and was
recovered with cpboot.py. Do not poke EL3 modes blind: a missing precondition
made EL3 reset the AP once.

CP memory visibility while powered: cp_rmem reads as zeros even in
CRASH_EXIT; cp_rmem1 is readable (t2s_physmem), the IPC region then holds the
DUMP magic from the attempt. Full CP RAM only becomes readable with the CP
powered off, which risks an AP reboot (it happened once when powering off a
live CP).

### CP dump channel WORKS (same session, after el3-dump research)

With the CP in CRASH_EXIT (forced crash, /sys/devices/platform/cpif/do_cp_crash):
power_reset(DUMP) -> power_on -> load TOC+BOOT (mode 1) ->
security_req(mode 1, p2=boot size, p3=main size) **succeeds** (the EL3 dump
window opens). The earlier EACCES=13 is CP_ALREADY_DUMP_MODE in the public
AP-side error table. RE_INIT (mode 2) before the DUMP request resets the AP -
never do that (two resets observed).

Dump receive protocol (from cbd ProtocolSipc/Protocol.cpp, reproduced in
tools/modem/cp_dump_try.py):
- write u32 0x9D00 (dump stage START) to /dev/umts_ramdump0, expect 0xAD00
- read struct std_uload_info (12 bytes: dump_size, num_steps, reason_len)
- read reason_len bytes of CP crash reason
- per step: write 0x9D00|step, then read frames
- finish with dump stage DONE
For an intentional (AP-requested) crash the CP reports dump_size=0,
num_steps=0 and only the reason text ("PAL_MISC_CRASH_BY_MIF_MDM_"), so no
CP memory is exported. A genuine CP fault (watchdog/illegal instruction)
would produce a real dump, which this collector can now receive.

# Mainline Linux on the Samsung Galaxy S21+ (Exynos 2100, "t2s")

A hand-built Arch Linux ARM system on a custom mainline kernel, running on the
Samsung Galaxy S21+ (SM-G996B, codename `t2s`, Exynos 2100). It boots to a
GPU-accelerated GNOME desktop with UFS root storage, multi-touch, Wi-Fi,
Bluetooth, USB networking/SSH, working speakers, NFC tag detection, DisplayPort
out, and a Shannon modem that boots and runs ONLINE.

This repository is the reproducible, shareable subset of the project: drivers,
patches, device trees, kernel config fragments, build/flash tooling, and full
technical write-ups in `docs/`.

No proprietary firmware or personal data is included. Samsung/Broadcom
firmware, NVRAM, partition dumps, IMEI/EFS and stock images are not in this
repo. See [`firmware/`](#firmware) for how to supply what you need from your own
device; `reference/` (gitignored, local only) holds the stock kernel tree and
dumps used while developing.

## Screenshots

<p align="center">
  <a href="docs/screenshots/mainline-screenshots.jpg">
    <img src="docs/screenshots/mainline-screenshots.jpg" width="720" alt="Left: terminal running fastfetch on EndeavourOS ARM over GNOME Resources. Right: GNOME Displays settings with the 59.98/119.97 Hz refresh-rate selector. Click for full size.">
  </a>
</p>

<p align="center"><em>Click to enlarge. Left: fastfetch + GNOME Resources. Right: Displays &mdash; 60/120 Hz switching. Full-resolution originals are in <code>docs/screenshots/</code>.</em></p>

<p align="center">
  <a href="docs/screenshots/dp-out-settings.jpg">
    <img src="docs/screenshots/dp-out-settings.jpg" width="720" alt="GNOME Settings (Displays) maximized on an external DisplayPort monitor (Unknown Display, 1920x1080).">
  </a>
</p>

<p align="center"><em>DisplayPort-out working: GNOME Settings on the external monitor.</em></p>

## Download

Latest release: **[v126](https://github.com/jimmycarles9991-glitch/t2s-mainline-linux/releases/tag/v126)** &mdash; `bootlinux.img` + checksum.

Flash the `boot` partition only:

```sh
fastboot flash boot bootlinux.img
```

Existing rootfs installs keep their userspace config.

## Status

Everything below is hardware-verified on SM-G996B unless marked otherwise.
`working` means the feature is usable day to day; caveats are listed with it.

### Core system

- **Mainline boot to Arch Linux ARM (systemd)** &mdash; working. Custom kernel +
  s21stub-packaged boot image + initramfs.
- **Suspend/resume** &mdash; working. Power button suspends via logind
  (`HandlePowerKey=suspend`), wakes on press.
- **Power-off** &mdash; working. Stays off even with a charger attached.

### Display and graphics

- **Display** &mdash; working, 1080&times;2400, 60/120 Hz switching. Exynos2100
  scanout driver over the bootloader-lit DSIM with vendor DCS rate sequences,
  and full vendor panel sleep/display-on on blank/suspend.
  - Fixed: a shutdown path that queued a bogus 48 Hz config onto the sleeping
    panel (white/green flash).
  - Fixed: flip completion events for superseded flips corrupted mutter's
    buffer-age damage tracking (whole-screen black strobing).
- **Brightness** &mdash; working. `s6e3fab-bl` backlight driver, vendor DBV table
  over DSIM command registers.
- **GPU (Mali-G78)** &mdash; working. Panfrost + Mesa G78 model (see `mesa/`);
  `/dev/dri` required for Wayland.
  - ACPM GPU clock provider (`clk-t2s-acpm-gpu`) + OPP table (130&ndash;858 MHz)
    feeding panfrost devfreq. Pinned to userspace 767 MHz (rapid transitions
    stall frames; `t2s-profile` switches 221/585/858), 2 GiB LZ4 ZRAM swap.
  - The custom Mesa build (`mesa/mesa-g78.tgz`) and session env are installed
    by `tools/pushroot.sh` + rootfs, so fresh installs get GPU accel out of
    the box. Bundled `nvtop (GPU)` shows the correct Mali-G78
    name/temp/utilization.
- **DisplayPort-out (USB-C Alt Mode)** &mdash; working. PD contract + alt-mode
  via MAX77705 MUIC, combo-PHY (gen2-v4) + HBR2 link training, DECON2/DPP2
  scanout, DPIF2/SST1 output at 1080p60.
  - DRM DisplayPort connector with a real vblank counter (hrtimer): plug-in
    hotplugs and mutter moves the live desktop to the monitor; dragging
    windows across displays works.
  - Caveats: rendering can be finicky on replug (link-training EQ may need a
    monitor power-cycle/replug or a reboot); don't toggle Primary Display in
    Settings; unplugging the dock can wedge a DP-1 commit (`flip_done timed
    out` &mdash; reboot recovers).
  - DisplayLink dongles also work via UDL over USB host.

### Storage and USB

- **Onboard UFS root/storage** &mdash; working. Custom `ufs-e2100` host driver
  (`kernel/drivers/ufs/`).
- **USB networking and SSH** &mdash; working. USB composite gadget; the recovery
  path if anything else breaks.
- **USB host (OTG)** &mdash; working. DWC3 `dr_mode=otg` + `usb-role-switch`,
  role flipped via `/sys/class/usb_role/*/role`; VBUS boost driven by the PHY
  driver through the MAX77705 charger (CNFG_00 BOOST|OTG). DualSense and
  phones enumerate as host devices.
- **USB audio** &mdash; in progress. `CONFIG_SND_USB_AUDIO=y`; a hub + C-Media
  DAC enumerated and probed as audio/HID but failed alt-setting selection
  (`cannot set freq`, reset loop) &mdash; likely a CM108 quirk, untested with a
  direct dongle.

### Input and feedback

- **Touch (S2DOS05)** &mdash; working. Display sub-PMIC LDOs on the second
  I2C/USI bus.
- **Power/volume keys** &mdash; working. S2MPS23 power key over ACPM,
  gpio-keys-polled volume keys.
- **Haptics** &mdash; working. CS40L2X driver + firmware packed in the initramfs.
- **Torch/flashlight (rear LED)** &mdash; working. S2MPB02 torch driver
  (`kernel/drivers/s2mpb02-flash/`, DTS v113), brightness 0&ndash;15 =
  0&ndash;300 mA/channel, BB buck enabled at probe.

### Connectivity

- **Wi-Fi (BCM4375)** &mdash; working. Exynos PCIe host + brcmfmac PCIe, in-tree.
- **Bluetooth (BCM4375)** &mdash; working. `hci_bcm` over UART
  (`kernel/config/t2s-bt.fragment`). A2DP audio-out is glitch-free via PipeWire
  (it bypasses the ABOX DSP); the HOST_WAKE_BT line (gpa2-3) is wired like
  stock, which fixed the periodic stutter.
- **NFC** &mdash; working (tag detection). NXP SN110U (DT name `pn547`) over
  hsi2c via mainline `nxp-nci`, hardware-verified 2026-12-15.
  - `pvdd` on S2MPS23 LDO26; VEN sequencing with a 300 ms PN547 cold-boot delay
    and header-read retries (patch 0300, which also fixed a COLD-mode IRQ
    `hard_fault` that masqueraded as I2C NACKs).
  - Stock Samsung RF board config (blocks 1&ndash;21 + A044/A062) written at
    DEV_UP in `nxp-nci` post_setup (0301). Runtime A003/A004/A020/A026
    clock/DPLL SET_CONFIGs are rejected on SN110U &mdash; the factory EEPROM
    config is used instead. Patch 0302 guards NCI core against PN547's
    duplicate CORE_RESET_NTF shifting request completions.
  - OSC_NFC = PMU_ALIVE CLKOUT1 TCXO (26 MHz), gated by the chip's `clk_req` in
    `exynos-s2mpu`. Two DT fixes were required: the `clk_req` GPIO polarity
    (the third `gpios` cell is flags, not IRQ type &mdash; `IRQ_TYPE_EDGE_BOTH`
    set ACTIVE_LOW and inverted the request) and a missing EINT pinmux group
    for gpa4-1 under `pinctrl_cmgpeint`.
  - Verified: DEV_UP/DOWN cycles clean, START_POLL &rarr; GET_TARGET returns
    ISO14443A targets (SENS_RES/SEL_RES/7-byte UID). Full tag reads need a
    userspace stack (neard, not included); eSE/card emulation is not expected
    to work.
- **Sensors (BCM47755 hub)** &mdash; partial. The hub is powered via S2MPS23
  LDO25 (`vdd_mcu_1p8`) and gyro/accel/light IIO channels exist. Stock Android
  `lhd` runs on the phone (`tools/android-root.tgz` + `tools/sensorhub/`
  shims) and syncs with the chip (autobaud/version OK), but the BBD
  application-patch download stalls (~8%, MCU asserts `ESW:CRASHED`) across
  all transport configs tried (PIO/DMA, bitrates, frame sizes, both patch
  variants), so no samples flow. GPS (same chip) is likewise blocked.
  Parked; details in git history.
  - v127 adds a driver for the separate AMS TSL2510 rear ALS/flicker sensor on
    the NFC bus (`kernel/drivers/light-tsl2510/`), but the chip does not answer
    I2C yet (open leads in `docs/PROJECT_STATUS.md`).

### Audio

- **Onboard speaker (ABOX)** &mdash; working via a firmware-less AP-direct path
  (RDMA8 &rarr; SIFS1 &rarr; UAIF2 &rarr; dual CS35L41, Calliope DSP never
  booted), on both amps through GNOME/PipeWire at OneUI levels.
  - Three EL2/SysMMU gates were the whole fight: (1) signed-firmware stage-2
    unlock (VERIFY `calliope_sram.bin` + `REQUEST_FW_STAGE2_AP(AUD)`, in-driver
    at first open), (2) exynos-iommu attach skipping `__sysmmu_enable` on a
    runtime-suspended SysMMU (rproc resumes it first), (3) SysMMU QCH clocks
    ungated in CMU_AUD (+0x3068/0x306c).
  - Plus firmware dummy-start/flush kicks in prepare, CS35L41 sysclk + TDM
    channel-map from the custom machine driver (`samsung,t2s-audio`, replaces
    simple-card &mdash; also fixes the top earpiece amp binding), `SP_RX_WL`
    clamp to 24 and S32 RX (patches 0006/0007).
  - Levels match OneUI (digital raw 790 &minus;3.4 dB ceiling, analog gain 14,
    both amps; PipeWire soft volume below), applied every boot by
    `t2s-audio.service`.
- **Mic capture** &mdash; implemented but parked. VTS SLIF &rarr; UAIF6 &rarr;
  NSRC1 &rarr; WDMA1 stream runs, but no signal crosses SLIF &rarr; UAIF6 yet
  (clocks/gates/decimator verified live; see `docs/AUDIO_STATUS.md`).
- **Calliope DSP firmware path** &mdash; parked. The SoC wedges ~1 s after core
  release.

### Power, thermal and CPU

- **Charging (USB-PD) + battery stats** &mdash; working. MAX77705 charger +
  max17042 fuel gauge (`CONFIG_CHARGER_MAX77705=y` in
  `kernel/config/t2s-v21.fragment`), AICL input-current adaptation &mdash;
  17 W PD charging observed. Full stats exposed (capacity, charge_full vs
  design = health %, cycle count, voltages/currents, temp, time-to-full/empty).
- **Thermal** &mdash; working. ACPM TMU zones (big/mid/little/g3d/isp/npu/cp)
  in the ACPM RTC driver, now registered through DT thermal zones (v125) so
  trips and cooling maps bind; v127 adds a hwmon bridge for the g3d zone
  (nvtop / lm-sensors).
- **CPU DVFS** &mdash; working (schedutil). `t2s_acpm_cpufreq` over ACPM DVFS
  ch5; `scaling_cur_freq` reports correctly. Live mode (`live_dvfs=1`, loaded
  by `t2s-cpufreq.service`) sets real frequencies (bench-verified). Early
  transition corruption (JVM fatals, gnome-shell segfaults) traced to a
  pipelined 2 ms step worker (now synchronous, mutex-serialized) and an ACPM
  log flood (silenced). Flicker-free, user-verified.

### Modem

- **Modem (Shannon CP)** &mdash; working. The CP fully boots from mainline and
  runs ONLINE with the s21-modem userspace stack, using the ported p3s-cpif
  driver (SBD rings, mailbox, boot device, PMU shim).
  - CP boot from mainline: Exynos2100 CP PMU layout, EL3 SMC services, TOC/BOOT/
    MAIN/VSS staged from the radio partition, UDL handshake, SIPC boot command
    exchange, SBD descriptor rings.
  - Working channels: FMT (`umts_ipc0`) and RFS (`umts_rfs0`); the NV/RFS
    server serves the CP's NV reads/writes and file requests; SIM access works
    through the stack. The CP dump channel also works (intentional crashes
    export no memory; a genuine CP fault would).
  - Still open: network registration. The CP measures no networks (PLMN scan
    count 0, signal 0), so there are no calls/data yet. Stock Android on the
    same phone/SIM registers fine, so the blocker is CP-side RF setup.
    Full write-up: [`docs/MODEM.md`](docs/MODEM.md).

### Not yet working

- **Cameras** &mdash; not working. CMU_CMGP master clocking cannot be
  reproduced under mainline; the CCF registration hangs boot. Details in
  `docs/PROJECT_STATUS.md`.
- **Fingerprint** &mdash; not working. The qbt2000 driver stage-1 is ported, but
  the FINGER TA is blocked on the secure-world trusted storage service (TSS).
  See [`docs/FINGERPRINT.md`](docs/FINGERPRINT.md).
- **Onboard mic / DSP audio path** &mdash; see the Audio section above.

## Repo layout

```
docs/                  Write-ups: PROJECT_STATUS.md, MODEM.md, AUDIO_STATUS.md,
                       DP_OUT.md, FINGERPRINT.md, PARTITIONS.md,
                       S21_Exynos2100.md, build-and-flash.md, screenshots/
kernel/
  patches/             Kernel deltas applied by the build: 0001-0005 small fixes,
                       0100-t2s-intree.patch (the working-tree delta: ABOX audio,
                       sensorhub, sec_input touch, CS40L2X, S2MPU, scanout,
                       PCIe Wi-Fi, modem drivers, ...)
  config/              Config fragments merged by tools/build.sh
  dts/                 Device trees (current: exynos2100-t2s-firstlight-v127.dts,
                       plus earlier revisions for reference)
  drivers/             Loose drivers copied into the kernel tree by build.sh:
                       acpm-pmic/, abox2100/, sound/, ufs/, usb-phy/,
                       display-backlight/, light-tsl2510/, sensorhub/,
                       fingerprint/, cpufreq/, dp-out/, max77705-muic/,
                       regulator-s2dos05/, s2mpb02-flash/, t2s-abox-bypass/, ...
  cpif-p3s/            p3s CP interface port (SBD rings, mailbox, boot device)
bootloader/            s21stub: boot-image stub packer (pack.py) and helpers
rootfs/                Initramfs: init.c (pid 1), rootfs.sh.in, initramfs.list
tools/                 build.sh, flash.sh, pushroot.sh, device-tests/, sensorhub/
                       (lhd runtime), nvtop, t2s-powerkeyd, t2s-profile, ...
firmware/              What firmware blobs are needed and where to get them
                       (no blobs shipped)
mesa/                  Mesa source tree for the Panfrost G78 model
artifacts/             Local build outputs (gitignored)
reference/             Local-only reference material (gitignored)
linux/                 Mainline working tree the build runs against
                       (gitignored; clone it fresh, see docs/build-and-flash.md)
```

## Build and flash

See [`docs/build-and-flash.md`](docs/build-and-flash.md). The short version:

```sh
# clone a mainline tree into linux/ (see docs/build-and-flash.md for the exact base)
./tools/build.sh     # needs a stock boot image: STOCK=~/shtuff/s21-safe/boot-stock.img by default
./tools/flash.sh     # flashes the built boot image from Android (adb + su + dd), reboot, USB NIC + NAT
./tools/pushroot.sh  # streams the Arch Linux ARM tarball to the phone on first boot
```

## Kernel base

The full base tree is not vendored here because it is large. Development uses
mainline `e767a4ea70a3992c37ed604157d32f0dfbf9b1e3` &mdash; clone it into
`linux/` and check that commit out first for a reproducible build
(`tools/build.sh` clones fresh stable into `linux/` if missing, which may drift
from the pinned base).

The build applies `kernel/patches/*.patch` (the small 0001-0005 fixes plus
`0100-t2s-intree.patch`, the working-tree delta of tracked modifications and
vendor drivers compiled into the build), copies `kernel/drivers/*` into the
tree, merges `kernel/config/*.fragment`, and builds `Image` plus the DTB from
`kernel/dts/`.

## Safety (device bring-up)

Only ever write the `boot` partition. Writing S-Boot, PIT, modem, or efs will
brick the device. Never publish efs, sec_efs, or IMEI data. Access is over USB
(`usb0` and serial), so keep it unmanaged &mdash; a bad rootfs or Wi-Fi change
must never lock you out.

## Firmware

No blobs are shipped (see `.gitignore`). The build packs the cs40l25a speaker
firmware from `firmware/cs40l25a/` into the initramfs; copy those files (and
the ABOX topology `abox_tplg.bin` plus BCM4375 Wi-Fi/BT firmware under
`firmware/`) from your own stock device. See
[`firmware/README.md`](firmware/README.md).

## License

Kernel and driver code here is derived from Linux and is GPL-2.0, see
[`LICENSE`](LICENSE). Documentation is shared under the same repo license for
simplicity. Proprietary firmware is not included and is not covered by this
license.

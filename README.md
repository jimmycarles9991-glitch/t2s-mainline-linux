# Mainline Linux on the Samsung Galaxy S21+

**`t2s` &middot; SM-G996B &middot; Exynos 2100 &middot; Arch Linux ARM + GNOME**

This is a hand-built Arch Linux ARM system running on a custom mainline kernel
on the Samsung Galaxy S21+ (SM-G996B, codename `t2s`, Exynos 2100). It boots to
a GPU-accelerated GNOME desktop with UFS root storage, multi-touch, Wi-Fi,
Bluetooth, USB networking/SSH, working speakers, NFC tag detection,
DisplayPort out, and a Shannon modem that boots and runs ONLINE.

This repository is the reproducible, shareable subset of the project: drivers,
patches, device trees, kernel config fragments, build/flash tooling, and full
technical write-ups in `docs/`.

No proprietary firmware or personal data is included. Samsung/Broadcom
firmware, NVRAM, partition dumps, IMEI/EFS and stock images are not in this
repo &mdash; see [Firmware](#firmware) for how to supply your own.

## Screenshots

<p align="center">
  <a href="docs/screenshots/mainline-screenshots.jpg">
    <img src="docs/screenshots/mainline-screenshots.jpg" width="720" alt="Left: fastfetch on EndeavourOS ARM over GNOME Resources. Right: GNOME Displays with the 59.98/119.97 Hz refresh selector.">
  </a>
</p>

<p align="center"><em>fastfetch + GNOME Resources, and Displays &mdash; 60/120 Hz switching. Click to enlarge.</em></p>

<p align="center">
  <a href="docs/screenshots/dp-out-settings.jpg">
    <img src="docs/screenshots/dp-out-settings.jpg" width="720" alt="GNOME Settings on an external DisplayPort monitor (1920x1080).">
  </a>
</p>

<p align="center"><em>DisplayPort out: GNOME Settings running on an external 1080p monitor.</em></p>

## Device

| | |
| --- | --- |
| Device | Samsung Galaxy S21+ 5G (`SM-G996B`) |
| Codename | `t2s` |
| SoC | Samsung Exynos 2100 |
| CPU | ARM64: Cortex-X1 + Cortex-A78 + Cortex-A55 |
| GPU | ARM Mali-G78 MC14 |
| RAM | 8 GiB |
| Storage | UFS (128/256 GiB) |
| Display | 1080&times;2400 AMOLED, 60/120 Hz |
| Battery | 4800 mAh |
| Modem | Shannon 5123 (CP) |
| Bootloader | Samsung S-Boot (boot image repacked with `s21stub`) |

## Status

Legend: ✅ working &middot; 🟡 partial or parked &middot; ❌ not working

| Feature | State | Notes |
| --- | :---: | --- |
| Boot &rarr; Arch Linux ARM (systemd) | ✅ | custom kernel + s21stub boot image + initramfs |
| Display (1080&times;2400, 60/120 Hz) | ✅ | scanout over the bootloader-lit DSIM |
| Brightness | ✅ | `s6e3fab-bl`, vendor DBV table |
| GPU (Mali-G78, Panfrost) | ✅ | Mesa G78 model, ACPM clock + OPP |
| Touch | ✅ | S2DOS05 display sub-PMIC |
| Power/volume keys | ✅ | PMIC over ACPM + gpio-keys |
| Haptics | ✅ | CS40L2X |
| Torch / rear LED | ✅ | S2MPB02 |
| Wi-Fi (BCM4375) | ✅ | Exynos PCIe host + brcmfmac |
| Bluetooth (BCM4375) | ✅ | `hci_bcm`; A2DP audio out |
| USB networking / SSH | ✅ | recovery path |
| USB host (OTG) | ✅ | DWC3 + MAX77705 VBUS boost |
| USB audio | 🟡 | enumerates; alt-setting selection fails on a CM108 hub DAC |
| NFC | ✅ | tag detection (SN110U via `nxp-nci`) |
| DisplayPort out | ✅ | 1080p60 over USB-C Alt Mode |
| Speakers | ✅ | firmware-less AP-direct ABOX path |
| Microphone | 🟡 | capture path runs, no signal SLIF&rarr;UAIF6 |
| Charging + battery stats | ✅ | MAX77705 + max17042, 17 W PD observed |
| Suspend / resume / power-off | ✅ | |
| Thermal | ✅ | DT zones, trips + cooling maps, hwmon |
| CPU DVFS | ✅ | `t2s_acpm_cpufreq`, schedutil |
| Modem (Shannon CP) | ✅ | CP ONLINE; network registration still open |
| Sensors (BCM47755 hub) | 🟡 | hub syncs; BBD patch download stalls |
| Cameras | ❌ | CMU_CMGP clocking not reproducible |
| Fingerprint | ❌ | blocked on TEE trusted storage |

<details>
<summary><b>Display &amp; GPU</b> &mdash; details</summary>

- Exynos2100 scanout driver over the bootloader-lit DSIM with vendor DCS rate
  sequences, plus full vendor panel sleep/display-on on blank/suspend.
- Fixed: a shutdown path that queued a bogus 48 Hz config onto the sleeping
  panel (white/green flash).
- Fixed: flip completion events for superseded flips corrupted mutter's
  buffer-age damage tracking (whole-screen black strobing).
- GPU: Panfrost + Mesa G78 model (see `mesa/`), fed by the ACPM GPU clock
  provider (`clk-t2s-acpm-gpu`) + OPP table (130&ndash;858 MHz). Pinned to
  userspace 767 MHz (rapid transitions stall frames; `t2s-profile` switches
  221/585/858), with 2 GiB LZ4 ZRAM swap.
- The custom Mesa build and session env are installed by `tools/pushroot.sh`,
  so fresh installs get GPU acceleration out of the box. Bundled
  `nvtop (GPU)` shows the correct Mali-G78 name/temp/utilization.

</details>

<details>
<summary><b>Audio</b> &mdash; details</summary>

- Speakers work through a firmware-less AP-direct ABOX path
  (RDMA8 &rarr; SIFS1 &rarr; UAIF2 &rarr; dual CS35L41; the Calliope DSP is
  never booted). Levels match OneUI, applied every boot by
  `t2s-audio.service`.
- Three EL2/SysMMU gates were the fight: signed-firmware stage-2 unlock,
  exynos-iommu attach on a runtime-suspended SysMMU, and SysMMU QCH clocks in
  CMU_AUD.
- Mic capture (VTS SLIF &rarr; UAIF6 &rarr; NSRC1 &rarr; WDMA1) is implemented
  but parked: the stream runs, yet no signal crosses SLIF &rarr; UAIF6. See
  [`docs/AUDIO_STATUS.md`](docs/AUDIO_STATUS.md).
- The Calliope DSP firmware path is parked (the SoC wedges ~1 s after core
  release).

</details>

<details>
<summary><b>NFC</b> &mdash; details</summary>

- NXP SN110U (DT name `pn547`) over hsi2c via mainline `nxp-nci`, verified
  2026-12-15.
- `pvdd` on S2MPS23 LDO26, VEN sequencing with a 300 ms cold-boot delay and
  header-read retries (0300), stock Samsung RF board config written at DEV_UP
  (0301), and an NCI core guard against duplicate `CORE_RESET_NTF` (0302).
- OSC_NFC is the PMU_ALIVE CLKOUT1 TCXO, gated by the chip's `clk_req` in
  `exynos-s2mpu` (two DT fixes: GPIO polarity and a missing EINT pinmux group).
- Verified: clean DEV_UP/DOWN, START_POLL &rarr; GET_TARGET returns ISO14443A
  targets (SENS_RES/SEL_RES/7-byte UID). Full tag reads need a userspace stack
  (neard, not included); eSE/card emulation is not expected to work.

</details>

<details>
<summary><b>DisplayPort out</b> &mdash; details</summary>

- PD contract + alt-mode via MAX77705 MUIC, combo-PHY (gen2-v4) + HBR2 link
  training, DECON2/DPP2 scanout, DPIF2/SST1 output at 1080p60.
- DRM DisplayPort connector with a real vblank counter: plug-in hotplugs and
  mutter moves the live desktop to the monitor; dragging windows across
  displays works. Compositing is GPU-accelerated via Mesa kmsro.
- Caveats: rendering can be finicky on replug (link-training EQ may need a
  monitor power-cycle or reboot); don't toggle Primary Display in Settings;
  unplugging the dock can wedge a DP-1 commit (`flip_done timed out`).
- DisplayLink dongles also work via UDL over USB host.

</details>

<details>
<summary><b>Modem</b> &mdash; details</summary>

- The Shannon CP fully boots from mainline and runs ONLINE with the s21-modem
  userspace stack, using the ported p3s-cpif driver (SBD rings, mailbox, boot
  device, PMU shim).
- CP boot: Exynos2100 CP PMU layout, EL3 SMC services, TOC/BOOT/MAIN/VSS staged
  from the radio partition, UDL handshake, SIPC boot commands, SBD descriptor
  rings.
- Working channels: FMT (`umts_ipc0`) and RFS (`umts_rfs0`); the NV/RFS server
  answers the CP's NV reads/writes and file requests; SIM access works through
  the stack; the CP dump channel works too.
- Still open: network registration. The CP measures no networks (PLMN scan
  count 0, signal 0), so there are no calls or data yet. Stock Android on the
  same phone/SIM registers fine, so the blocker is CP-side RF setup. Full
  write-up: [`docs/MODEM.md`](docs/MODEM.md).

</details>

<details>
<summary><b>Sensors</b> &mdash; details</summary>

- The BCM47755 hub is powered via S2MPS23 LDO25 (`vdd_mcu_1p8`) and
  gyro/accel/light IIO channels exist. Stock Android `lhd` runs on the phone
  (`tools/android-root.tgz` + `tools/sensorhub/` shims) and syncs with the chip
  (autobaud/version OK), but the BBD application-patch download stalls (~8%,
  MCU asserts `ESW:CRASHED`) across every transport config tried, so no
  samples flow. GPS (same chip) is likewise blocked. Parked.
- v127 adds a driver for the separate AMS TSL2510 rear ALS/flicker sensor on
  the NFC bus (`kernel/drivers/light-tsl2510/`), but the chip does not answer
  I2C yet (open leads in [`docs/PROJECT_STATUS.md`](docs/PROJECT_STATUS.md)).

</details>

<details>
<summary><b>Cameras &amp; fingerprint</b> &mdash; details</summary>

- Cameras: CMU_CMGP master clocking cannot be reproduced under mainline; CCF
  registration hangs boot. See `docs/PROJECT_STATUS.md`.
- Fingerprint: the qbt2000 driver stage-1 is ported, but the FINGER TA is
  blocked on the secure-world trusted storage service (TSS). See
  [`docs/FINGERPRINT.md`](docs/FINGERPRINT.md).

</details>

## Installation

Latest release: **[v126](https://github.com/jimmycarles9991-glitch/t2s-mainline-linux/releases/tag/v126)**
&mdash; `bootlinux.img` + checksum.

Flash the `boot` partition only:

```sh
fastboot flash boot bootlinux.img
```

Existing rootfs installs keep their userspace config. On a fresh install, push
the Arch Linux ARM rootfs with `tools/pushroot.sh` (first boot).

## Building

See [`docs/build-and-flash.md`](docs/build-and-flash.md) for the full guide.

```sh
# clone mainline into linux/ (exact base below), then:
./tools/build.sh     # needs a stock boot image: STOCK=~/shtuff/s21-safe/boot-stock.img by default
./tools/flash.sh     # flash from Android (adb + su + dd), reboot, USB NIC + NAT
./tools/pushroot.sh  # stream the Arch Linux ARM tarball to the phone on first boot
```

### Kernel base

Development uses mainline `e767a4ea70a3992c37ed604157d32f0dfbf9b1e3`. Clone it
into `linux/` and check that commit out first for a reproducible build
(`tools/build.sh` clones fresh stable if `linux/` is missing, which may drift
from the pinned base).

The build applies `kernel/patches/*.patch` (the small 0001-0005 fixes plus
`0100-t2s-intree.patch`, the working-tree delta of tracked modifications and
vendor drivers compiled into the build), copies `kernel/drivers/*` into the
tree, merges `kernel/config/*.fragment`, and builds `Image` plus the DTB from
`kernel/dts/`.

## Repository layout

```
docs/                  Write-ups: PROJECT_STATUS.md, MODEM.md, AUDIO_STATUS.md,
                       DP_OUT.md, FINGERPRINT.md, PARTITIONS.md,
                       TROUBLESHOOTING.md, S21_Exynos2100.md,
                       build-and-flash.md, screenshots/
kernel/
  patches/             Kernel deltas applied by the build: 0001-0005 small fixes,
                       0100-t2s-intree.patch (the working-tree delta)
  config/              Config fragments merged by tools/build.sh
  dts/                 Device trees (current: exynos2100-t2s-firstlight-v127.dts)
  drivers/             Loose drivers copied into the kernel tree by build.sh:
                       acpm-pmic/, abox2100/, sound/, ufs/, usb-phy/,
                       display-backlight/, light-tsl2510/, sensorhub/,
                       fingerprint/, cpufreq/, dp-out/, max77705-muic/,
                       regulator-s2dos05/, s2mpb02-flash/, t2s-abox-bypass/, ...
  cpif-p3s/            p3s CP interface port (SBD rings, mailbox, boot device)
bootloader/            s21stub: boot-image stub packer (pack.py) and helpers
rootfs/                Initramfs: init.c (pid 1), rootfs.sh.in, initramfs.list
tools/                 build.sh, flash.sh, pushroot.sh, device-tests/, sensorhub/,
                       nvtop, t2s-powerkeyd, t2s-profile, ...
firmware/              Which firmware blobs are needed and where to get them
mesa/                  Mesa source tree for the Panfrost G78 model
artifacts/             Local build outputs (gitignored)
reference/             Local-only reference material (gitignored)
linux/                 Mainline working tree the build runs against (gitignored)
```

## Safety

Only ever write the `boot` partition. Writing S-Boot, PIT, modem or efs will
brick the device. Never publish efs, sec_efs or IMEI data. Access is over USB
(`usb0` and serial), so keep it unmanaged &mdash; a bad rootfs or Wi-Fi change
must never lock you out.

If something breaks, [`docs/TROUBLESHOOTING.md`](docs/TROUBLESHOOTING.md) has
the common failure modes (no USB NIC, rootfs push, GPU/rendering, resets,
modules, modem, recovery to Android) and where to get logs.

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

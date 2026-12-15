# Mainline Linux on the Samsung Galaxy S21+ (Exynos 2100, "t2s")

A hand-built Arch Linux ARM system on a custom mainline kernel running on the
Samsung Galaxy S21+ (SM-G996B, codename `t2s`, Exynos 2100). It boots to a
GPU-accelerated desktop with internal UFS storage, multi-touch, Wi-Fi, and USB
networking/SSH as the recovery path. Onboard speaker audio works via a firmware-less AP-direct ABOX path
(RDMA8→SIFS1→UAIF2, Calliope DSP never booted) on both amps through
GNOME/PipeWire at OneUI levels; mic capture is implemented but parked
(no signal SLIF→UAIF6 yet — see `docs/AUDIO_STATUS.md`). NFC tag
detection also works (PN547/SN110U over I2C via mainline nxp-nci,
patches 0300–0303).

This repository is the reproducible, shareable subset of that project: the
drivers, patches, device tree, kernel config fragments, build and flash
tooling, and the full technical write-ups in `docs/`.

No proprietary firmware or personal data is included. Samsung/Broadcom
firmware, NVRAM, partition dumps, IMEI/EFS, and stock images are not in this
repo. See [`firmware/`](#firmware) for how to supply what you need from your
own device, and `reference/` (gitignored, local only) holds the stock kernel
tree and dumps used while developing.

## Screenshots

<p align="center">
  <a href="docs/screenshots/mainline-screenshots.jpg">
    <img src="docs/screenshots/mainline-screenshots.jpg" width="720" alt="Left: terminal running fastfetch on EndeavourOS ARM over GNOME Resources. Right: GNOME Displays settings with the 59.98/119.97 Hz refresh-rate selector. Click for full size.">
  </a>
</p>

<p align="center"><em>Click to enlarge. Left: fastfetch + GNOME Resources. Right: Displays — 60/120 Hz switching. Full-resolution originals are in <code>docs/screenshots/</code>.</em></p>

<p align="center">
  <a href="docs/screenshots/dp-out-settings.jpg">
    <img src="docs/screenshots/dp-out-settings.jpg" width="720" alt="GNOME Settings (Displays) maximized on an external DisplayPort monitor (Unknown Display, 1920x1080).">
  </a>
</p>

<p align="center"><em>DisplayPort-out working: GNOME Settings on the external monitor (see the DP-out row below).</em></p>

## Download

Latest release: **[v126](https://github.com/jimmycarles9991-glitch/t2s-mainline-linux/releases/tag/v126)** — `bootlinux.img` + checksum.
Flash the `boot` partition only: `fastboot flash boot bootlinux.img`. Existing rootfs installs keep their userspace config.

## What works

| Subsystem | Status | Key to making it work |
| --- | --- | --- |
| Mainline boot to Arch Linux ARM (systemd) | working | custom kernel + s21stub-packaged boot image + initramfs |
| Display (60/120 Hz switching) | working | Exynos2100 scanout driver over the bootloader-lit DSIM, vendor DCS rate sequences; full vendor panel sleep/display-on sequences on blank/suspend (a bug that queued a bogus 48 Hz config at shutdown — white/green flash — is fixed); flip completion events are queued truthfully (firing events for superseded flips corrupted mutter's buffer-age damage tracking — whole-screen black strobing when a frequently-repainting window forced recomposites — fixed) |
| Brightness | working | `s6e3fab-bl` backlight driver, vendor DBV table over DSIM command registers |
| GPU (Mali-G78) | working | Panfrost + Mesa G78 model (see `mesa/`), `/dev/dri` required for Wayland; ACPM GPU clock provider (`clk-t2s-acpm-gpu`) + OPP table (130-858 MHz) feeding panfrost devfreq, service-pinned to userspace 676 MHz (rapid transitions stall frames; `t2s-profile` switches 221/585/858), 2 GiB LZ4 ZRAM swap. The custom Mesa build (`mesa/mesa-g78.tgz`) and session env are installed by `tools/pushroot.sh` + rootfs, so fresh installs get GPU accel (apps + GNOME kmsro compositing) out of the box. Bundled `nvtop (GPU)` shows correct Mali-G78 name/temp/utilization (System Monitor/Mission Center enumerate GPUs via Vulkan, which G78 lacks) |
| Onboard UFS root/storage | working | custom `ufs-e2100` host driver (`kernel/drivers/ufs/`) |
| USB networking and SSH | working | USB composite gadget; the recovery path if anything else breaks |
| USB host (OTG) | working | DWC3 `dr_mode=otg` + `usb-role-switch`; role flipped via `/sys/class/usb_role/*/role`, VBUS boost driven by the PHY driver via the MAX77705 charger (CNFG_00 BOOST|OTG) — DualSense and phones enumerate as host devices |
| USB audio | in progress | `CONFIG_SND_USB_AUDIO=y` (USB DACs/dongles) — should work, but untested with a direct dongle (none available); a hub+C-Media DAC enumerated and probed as audio/HID, then failed alt-setting selection (`cannot set freq`, reset loop) — likely a CM108 quirk to look at later |
| Touch (S2DOS05) | working | display sub-PMIC LDOs on the second I2C/USI bus |
| Power/volume keys | working | S2MPS23 PMIC power key over ACPM, gpio-keys-polled volume keys |
| Wi-Fi (BCM4375) | working | Exynos PCIe host + brcmfmac PCIe, in-tree |
| Bluetooth (BCM4375) | working | BT over UART (`hci_bcm`), see `kernel/config/t2s-bt.fragment`; **audio-out works glitch-free** via PipeWire A2DP (bypasses the ABOX DSP) — the HOST_WAKE_BT line (gpa2-3) is wired like stock, which fixed periodic A2DP stutter |
| Charging (USB-PD) + battery stats | working | MAX77705 charger + max17042 fuel gauge (`CONFIG_CHARGER_MAX77705=y` in `kernel/config/t2s-v21.fragment`), AICL input-current adaptation — 17W PD charging observed; full stats exposed (capacity, charge_full vs design = health %, cycle count, voltages/currents, temp, computed time-to-full/empty estimates) |
| Suspend/resume | working | power button suspends via logind (`HandlePowerKey=suspend`), wakes on press |
| Thermal | working | ACPM TMU zones (big/mid/little/g3d/isp/npu/cp) registered as thermal zones in the ACPM RTC driver (`t2s_acpm_rtc.c`), temps in °C×1000 under `/sys/class/thermal` |
| Haptics | working | CS40L2X haptics driver + firmware (packed in the initramfs) |
| Gyroscope / sensors | in progress | sensorhub MCU (BCM47755) is powered via the S2MPS23 LDO25 (`vdd_mcu_1p8`) regulator and gyro/accel/light IIO channels exist. Stock Android `lhd` now runs on the phone (bundled minimal Android root in `tools/android-root.tgz` + `tools/sensorhub/` shim for binder-property/vdso quirks) and synchronizes with the chip (autobaud/version OK), but the BBD application patch download stalls at ~8% (MCU asserts `ESW:CRASHED`) across all transport configs tried (PIO/DMA, bitrates, frame sizes, both patch variants) — samples still don't flow, and GPS (same chip) is likewise blocked. Parked; details in `HANDOFF`-style notes in git history |
| DisplayPort-out (USB-C Alt Mode) | working | PD contract + alt-mode via MAX77705 MUIC, combo-PHY (gen2-v4) + HBR2 link training, DECON2/DPP2 scanout (DPP2 BASE = carveout physical, AFBC off for raw fb, XRGB8888) and DPIF2/SST1 output at 1080p60. DRM DisplayPort connector (manual CRTC with real vblank counter via hrtimer): plug-in hotplugs and mutter modesets the live desktop onto the monitor (window dragging across displays works). Panel 120Hz switching also fixed (v123 enable/disable restored; refresh-work reschedule after panel_on). Caveats: rendering can be finicky on replug/disconnect-reconnect (link-training EQ occasionally needs a monitor power-cycle/replug to recover, a full dock replug, or rebooting Linux on the phone); toggling Primary Display in Settings can hang - leave Built-in as primary; unplugging the dock can wedge a DP-1 commit (`flip_done timed out` freeze — reboot recovers). Compositing is GPU-accelerated via Mesa kmsro (render on Mali-G78/Panfrost, scanout on DECON2) with the mesa-g78 session env. DisplayLink dongles also work via UDL over USB host |
| NFC | working (tag detection) | NXP SN110U (DT name pn547) over hsi2c via mainline nxp-nci (2026-12-15, hardware-verified): pvdd on S2MPS23 LDO26, VEN sequencing with 300 ms PN547 cold-boot delay + header-read retries (0300, also fixes a COLD-mode IRQ `hard_fault` poisoning that masqueraded as I2C NACKs), stock Samsung RF board config (libnfc-nxp_RF.conf blocks 1–21 + A044/A062) written at DEV_UP in `nxp-nci` post_setup (0301; runtime A003/A004/A020/A026 clock/DPLL SET_CONFIGs are REJECTED on SN110U — factory EEPROM config used instead), NCI core guard against PN547's duplicate CORE_RESET_NTF shifting request completions (0302). OSC_NFC = PMU_ALIVE CLKOUT1 TCXO (26 MHz), gated by chip `clk_req` in exynos-s2mpu — required two DT fixes: clk_req GPIO polarity (third gpios cell is flags, not IRQ type; `IRQ_TYPE_EDGE_BOTH` set ACTIVE_LOW and inverted the request) and a missing EINT pinmux group for gpa4-1 under pinctrl_cmgpeint (without it the RF PLL never locked, NTF 0x121 every discovery cycle). Verified: DEV_UP/DOWN cycles clean, START_POLL → GET_TARGET returns ISO14443A targets (SENS_RES/SEL_RES/7-byte UID). Full tag reads need a userspace stack (neard, not included); eSE/card-emulation not expected to work |
| Torch/flashlight (rear LED) | working | S2MPB02 torch driver (`kernel/drivers/s2mpb02-flash/`, DTS v113, brightness 0–15 = 0–300 mA/channel, BB buck enabled at probe) |
| Audio (ABOX Calliope DSP) | working (speaker) | **Firmware-less AP-direct path works on both amps** (2026-12-14, hardware-verified in GNOME/Amberol): RDMA8→SIFS1→UAIF2→dual CS35L41, 48 kHz S32, Calliope DSP never booted. Three EL2/SysMMU gates were the whole fight: (1) signed-firmware stage-2 unlock (VERIFY `calliope_sram.bin` + `REQUEST_FW_STAGE2_AP(AUD)`, in-driver at first open), (2) exynos-iommu attach skipping `__sysmmu_enable` on a runtime-suspended SysMMU (rproc resumes it first), (3) SysMMU QCH clocks ungated in CMU_AUD (+0x3068/0x306c). Plus firmware dummy-start/flush kicks in prepare, CS35L41 sysclk + TDM channel-map from the custom machine driver (`samsung,t2s-audio`, replaces simple-card — also fixes the top earpiece amp binding), `SP_RX_WL` clamp to 24 and S32 RX (patches 0006/0007). Levels match OneUI (digital raw 790 −3.4 dB ceiling, analog gain 14, both amps; PipeWire soft volume below), applied every boot by `t2s-audio.service` (insmods from `/usr/local/lib`, installed by pushroot like cpufreq). Mic capture (VTS SLIF→UAIF6→NSRC1→WDMA1) is implemented but parked: stream runs, no signal crosses SLIF→UAIF6 yet (clocks/gates/decimator verified live; see `docs/AUDIO_STATUS.md`). DSP-firmware path remains parked (SoC wedges ~1 s after core release). |
| CPU DVFS | working (schedutil) | `t2s_acpm_cpufreq` over ACPM DVFS ch5: `scaling_cur_freq` reports correctly (an early table-units bug read 0.00 GHz). Live mode (`live_dvfs=1`, loaded by `t2s-cpufreq.service`) sets real frequencies — verified by benchmark (big cluster 6.1M→15.9M loop iterations at 1040→2808 MHz). Shipped config is dynamic: schedutil governor by default with heat-soak ceilings from `t2s-cpufreq.service`. Early transition corruption (JVM fatals, gnome-shell segfaults) traced to two causes, both fixed: a pipelined 2 ms step worker (replaced with synchronous mutex-serialized ACPM transitions) and a per-transfer ACPM log flood (~125 lines/s under schedutil) that stalled the compositor into display flicker — logging silenced. Flicker-free, smooth Shorts scrolling user-verified on kernel #503 |
| Modem, cameras | not done | — |

## Repo layout

```
docs/                  All write-ups: S21_Exynos2100.md (full notes), PROJECT_STATUS.md, AUDIO_STATUS.md, screenshots/
kernel/
  patches/             Kernel source deltas applied by the build (0001-0005 small fixes, plus 0100-t2s-intree.patch:
                       the working-tree delta — ABOX audio, sensorhub, sec_input touch, CS40L2X, S2MPU, scanout, PCIe Wi-Fi)
  config/              Kernel config fragments merged by tools/build.sh (t2s.fragment + per-version fragments)
  dts/                 Device tree: exynos2100-t2s-firstlight-v113.dts (current)
  drivers/
    acpm-pmic/         ACPM mailbox drivers: PMIC RTC, PMIC peek, power-off, PMIC power key, SMC trigger
    regulator-s2dos05/ S2DOS05 display sub-PMIC regulator (touch power)
    usb-phy/           Exynos2100 USB2 PHY driver
    display-backlight/ S6E3FA/B panel backlight driver (DSIM DCS)
    ufs/               Exynos2100 UFS host driver (plus stride128-good / final-candidate alternates)
bootloader/            s21stub: the boot-image stub packer (pack.py) and the aarch64 stub source
rootfs/                Initramfs: init.c (pid 1), rootfs.sh.in (tarball receiver), initramfs.list
tools/                 Build and flash tooling: build.sh, flash.sh, pushroot.sh, device-tests/, nvtop (GPU monitor), android-root.tgz (lhd runtime), sensorhub/ (lhd shim)
firmware/              What firmware blobs are needed and where to get them (no blobs shipped)
mesa/                  Mesa source tree used for the Panfrost G78 model (patch_mesa_g78.py at its root)
artifacts/             Local build outputs (boot images, Image, DTBs) — gitignored
reference/             Local-only reference material (stock kernel, stock DT dump, vendor zips) — gitignored
linux/                 Mainline working tree the build runs against — gitignored, clone it fresh (see docs/build-and-flash.md)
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

The full base tree is not vendored here because it is large. The base used
for development is mainline `e767a4ea70a3992c37ed604157d32f0dfbf9b1e3` —
clone it into `linux/` and check out that commit first for a reproducible
build (`tools/build.sh` clones fresh stable into `linux/` if missing, which
may drift from the pinned base). It applies `kernel/patches/*.patch` (the
small 0001-0005 fixes plus `0100-t2s-intree.patch`, the working-tree delta:
tracked modifications and the vendor drivers compiled into the build),
copies `kernel/drivers/*` into the tree, merges `kernel/config/*.fragment`,
and builds `Image` plus the DTB from `kernel/dts/`.

## Safety (device bring-up)

Only ever write the `boot` partition. Writing S-Boot, PIT, modem, or efs will
brick the device. Never publish efs, sec_efs, or IMEI data. Access is over USB
(`usb0` and serial), so keep it unmanaged so a bad rootfs or Wi-Fi change can
never lock you out.

## Firmware

No blobs are shipped (see `.gitignore`). The build packs the cs40l25a speaker
firmware from `firmware/cs40l25a/` into the initramfs; copy those files (and
the ABOX topology `abox_tplg.bin` plus BCM4375 Wi-Fi/BT firmware under
`firmware/`) from your own stock device. See [`firmware/README.md`](firmware/README.md).

## License

Kernel and driver code here is derived from Linux and is GPL-2.0, see
[`LICENSE`](LICENSE). Documentation is shared under the same repo license for
simplicity. Proprietary firmware is not included and is not covered by this
license.

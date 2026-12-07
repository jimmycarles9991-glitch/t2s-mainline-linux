# Galaxy S21+ Exynos 2100 Linux Bring-Up — Project Notes

**Updated:** 2026-10-24

**Current snapshot**
- Native Exynos2100 DRM/KMS scanout works at 1080×2400@60; display distortion is gone and touch works.
- Mali-G78 Panfrost acceleration is confirmed in the `labwc` desktop and Firefox.
- Android ↔ Linux boot switching works from the phone.
- PCIe Wi-Fi, Bluetooth, CPU clock control over ACPM, and the persistent loop-mounted Arch rootfs have working test results.
- Audio remains unresolved: ALSA exposes “Built-in Audio Stereo” and a PCM stream reaches RDMA trigger, but `aplay` stops with I/O error; Calliope/DSP startup/handshake and a suspected firmware init stall remain under investigation. Audible output is not proven.
- USB host enumeration remains broken (`-71`).
- GNOME battery (UPower) and Settings Bluetooth panel now work via userspace fixes (2026-10-24); reboot persistence of the `gsd-rfkill` user service is unconfirmed; see section 16.
- Windows ARM64 Setup boots after the in-memory `CNTFRQ` patch; see section 13.
- Start with the executive summary and safety rules. For current display status, see sections 11.43 and 15; for Wi-Fi, section 9.11; for boot switching, section 14.

sudo -u $U XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=$W DBUS_SESSION_BUS_ADDRESS=unix:path=$R/bus XDG_CURRENT_DESKTOP=GNOME gnome-control-center bluetooth 2>&1 | head -20  earlier: GPU: a GLES client now renders on the Mali inside a compositor: `cage` (wlroots) composites on Panfrost and scans out through simpledrm after a 64-byte dumb-buffer pitch patch (`patch_simpledrm_pitch.py`); `eglinfo` as a cage child reports `Mali-G78 MC14 (Panfrost)` on the Wayland platform; `weston-simple-egl` 190-229 fps, `js fault` 0; desktop GL 3.1 default, 3.3 with `PAN_MESA_DEBUG=gl3`; Minecraft is now a launcher/Java/input problem, section 11.34; earlier: GPU: zero-copy scanout works: Panfrost renders into a GBM linear XRGB8888 buffer that simpledrm imports via PRIME and scans out, with no compositor and no `glReadPixels`; 38.4 fps at 1080x2400, limited by simpledrm's own CPU copy (`SetCrtc` 25.9 ms), not the Mali (draw 6.0 ms); readback-to-dumb-buffer path 35.5 fps, so GNOME compositing was the earlier 30 fps wall, sections 11.32-11.33; earlier, 19:45: GPU: the window path is limited by GNOME's `wl_shm` commit (`UpdateWindowSurface` 20.8 ms of ~31 ms per frame), not the Mali (draw 0.9 ms + readback 3.7 ms), G3D 52-53 C under load, section 11.31; Mali renders inside a GNOME window and to the raw framebuffer; GNOME itself cannot use the Mali (no KMS device for the panel); GPU-only 682/206/60 fps at 1/8/32 octaves vs ~30 fps streamed, section 11.31; earlier: GPU: stage 1 + stage 2 (shader+tiler/vertex/fragment draw) pass; the stale-cache bug is fixed in kernel, but a residual ~1% failure rate remains and is NOT the cache clobber (job headers intact, A == B), section 11.30; earlier: GPU kernel fix: `patch_panfrost_wcflush.py` cleans BO pages at mmap; 10/10 clear+readback passes with no shim, 11.29; earlier: GPU ROOT CAUSE FOUND: stale dirty cache lines from kernel page zeroing clobber Mesa's descriptors; userspace `dc civac` flush after BO mmap makes the Mali-G78 render correctly 8/8 vs 8/8 failures without it; kernel fix still to write, section 11.28; earlier: GPU: first job faults at the first descriptor, 11.23; v32/v33 probes: the hypervisor accepts SET_S2MPU only for indices 7 (PCIE_GEN2) and 11 (PCIE_GEN4); G3D (10) and every other index get `0x702`, so the S2MPU-window route is closed and hypothesis 1 is demoted, section 11.25; v31 G3D S2MPU window built and booted but every G3D call rejected with `0x702`, section 11.24; earlier: GPU: Panfrost g78 patch and v30 DTS node built and booted; Panfrost probes cleanly, `renderD128` exists, no faults, section 11.18. Mesa reads all GET_PARAMs but falls back to `llvmpipe`, no hardware rendering proven, section 11.19. Roadmap in 11.20))
**Device:** Samsung Galaxy S21+ `SM-G996B`, Exynos 2100, ARM64
**Workspace:** `~/s21`
**Primary goals:** reliable internal UFS storage, persistent Arch rootfs boot, working ABOX/UAIF/CS35L41 audio, and ACPM/PMIC support on the custom Linux tree.

> **Read this first:** UFS enumeration, persistent storage use, and substantial read-only workloads are already working through the custom `ufs-e2100-drv.c` path. `/dev/sda34` is already used for Android userdata; preserve the working rootfs/loop-image workflow and never write raw Android UFS partitions (sole exception: the `boot` partition, only through the guarded swap scripts in section 14). Audio remains unresolved: both CS35L41 amplifiers time out before DMA starts; inspect exact timeout/IRQ/clock evidence rather than guessing registers. Bluetooth works at boot via the UART1/BCM4375B1 setup (section 8), though real-device pairing/coexistence testing remains. **PCIe Wi-Fi now works end-to-end on hardware (2026-10-15): PCIe link, firmware, DMA, scanning, association, WPA2 four-way handshake, DHCP and IPv4 internet ping all verified. The data path was enabled by writing the firmware `host_cap` value into the shared area (section 9.11). Reboots already work and Wi-Fi reconnects; the latest UI shows GNOME/NetworkManager connected. Remaining Wi-Fi work is cleanup/verification: confirm the NetworkManager reconnect on a clean cold boot, revert debug-only leftovers if not already done, test 5 GHz, and isolate required `host_cap` bits. **CPU DVFS now works (2026-10-16, section 10): ACPM channel 5 is a single-buffer channel, a dedicated transport reads and sets cluster clocks, and the cores now boot at A55 1066 / A78 1040 / X1 1040 MHz (1.8/2.08 GHz hit 68 C in 5 s under all-core load; this default plateaus at 54 C over 120 s). Temperatures read over ACPM TMU channel 9 (section 11.6); an experimental polling thermal governor is in 11.7, off by default.**

## Latest continuation update — DECON scanout, touch, and desktop status (2026-10-23)

This update records the latest phone-side results from the continuation after the original notes were written. The 2026-10-23 results now confirm active native DRM/KMS scanout; distinguish that confirmed live state from earlier register-only experiments.

- **DECON/DPP DMA scanout pattern: visually straight.** A live `/dev/mem` test switched DMA1 between the framebuffer at `0xfa000000` and a second slot at `0xfb000000`. The second slot was latched as source address `0xfb000000`, source-size/stride value `0x09600440` (2400 lines, pitch 4352 bytes), and the phone showed the white/red test lines straight—not slanted. Restoring slot 0 latched `0xfa000000` with `0x09600438`. This verifies the tested register latch and that this test pattern was not visibly distorted. It does **not** mean the custom native DECON DRM driver is finished; the driver/DT/IRQ/pipeline gaps in section 11.40 remain.
- **Framebuffer reservation safety:** `/proc/iomem` showed `0xfa000000-0xfb3fffff` reserved, but `0xfb400000-0xfeeeffff` was System RAM. The successful second-slot test wrote through `/dev/mem` beyond the old reservation. Do not repeat that write until the framebuffer pool is enlarged in the boot DT and the rebuilt DTB is confirmed active. A 32 MiB pool at `0xfa000000` would end at `0xfc000000` and reserve the tested second slot; confirm the resulting `reserved` range after boot.
- **Touch:** touch input works in the `S21 Mali` `labwc` Wayland session, including tapping the menu and dragging a `foot` window. This is a user-observed working path; USB keyboard/USB host enumeration remains a separate unresolved issue (section 12).
- **GPU-composited desktop:** GDM can reach the `S21 Mali` `labwc` session. `eglinfo` inside the session reports `Mali-G78 MC14 (Panfrost)` and the Wayland/GBM path works. This is the proven accelerated desktop path; it is not proof that GNOME Shell/Mutter itself is using Panfrost.
- **GNOME Settings renderer label:** the check for `org.gnome.SessionManager` returned `The name is not activatable`; the user session showed `gnome-shell`, but no `org.gnome.SessionManager` owner. `pacman -Ql gnome-session` produced no package-file matches. Therefore the Settings “software rendering” label is not a reliable GPU measurement in this session and appears to be a fallback caused by the absent GNOME SessionManager property/service. Treat this as a diagnosed cosmetic/reporting issue, **not** a confirmed fix to Mutter's renderer. Do not start or restructure `gnome-session` just to change the label.
- **Current desktop app verification still useful:** launch a GL application from the desktop and inspect its `/proc/<pid>/fdinfo/*` for `drm-driver: panfrost`. The existing compositor test proves the compositor path; it does not automatically prove every D-Bus-activated app inherits `/opt/mesa-g78` environment variables.

## Executive summary

| Area | Latest supported status | What remains |
|---|---|---|
| Custom Linux boot | Custom userspace boots; USB networking has worked | Verify exact running `Image`/DTB/source revision per test |
| Android <-> Linux boot swap (section 14) | **Works both ways from the phone (user-reported 2026-10-20).** Linux: "Boot Android" GNOME launcher, passwordless sudo for one script. Android: Magisk module action button (two taps). Both guard on SHA256, partition size and read-back verify before rebooting | Android-side partition name/size and device-check output were never recorded here; power-loss-mid-write recovery assumed (download mode), not tested; no pristine stock boot image saved |
| UFS enumeration | Custom Exynos2100 driver exposes `/dev/sda` and other UFS LUNs in a reported boot | Confirm repeatable enumeration across boots |
| UFS reads | Read-only F2FS access, real file reads, hashes, and multi-GiB sequential reads succeeded | Random/mixed workloads, error recovery, long-duration testing |
| UFS writes | **Working in practice**: Arch boots from a rootfs image stored in the Android userdata (`sda34`, F2FS) directory and attached with loop; the ext4 root is read-write and changes persist across reboots | Longer/mixed write stress and recovery testing; raw writes to Android partitions are still off-limits (see rules) |
| UFS root cause/history | Earlier manual data-in tests failed with `IS bit17`/ITMON DECERR; later kernel-driver results supersede that earlier failure state | Preserve the working driver/settings; no speculative descriptor/MMIO changes |
| ABOX/ALSA | “Built-in Audio Stereo” appears as an output device; ALSA PCM opens and a stream reaches UAIF/RDMA trigger. The observed run stopped after ~568 ms with `aplay` I/O error; Calliope startup/handshake and a suspected init stall are still under investigation | Establish a genuine firmware boot/IPC handshake, inspect the `0xe08ff100` access and its mapping, trace RDMA/PCM error path, then verify audible output |
| Speaker output | Not proven | Both amps must enable, DMA must run, and actual audible playback must be tested |
| Bluetooth (BCM4375B1 / UART1) | **Working at boot**: `samsung,clkreq-on` on the UART1 USI node plus the correct `.hcd`, with a post-rootfs rebind unit; 5/5 rebinds and one cold boot reached the patched firmware, scan finds devices. **DualSense (classic BR/EDR HID) now connects (2026-10-17):** pairing always worked, but the kernel had no `CONFIG_BT_HIDP`, so bluez could not open a HIDP socket and the controller disconnected itself after ~8 s; with `BT_HIDP`, `BT_RFCOMM`, `HID_PLAYSTATION` (+ LED/power-supply/FF deps) built in, `Connection successful`, `hid-playstation` is bound and three input devices exist (pad, motion sensors, touchpad) | Fixed BD address set (section 8, 2026-10-16). Remaining: confirm the controller **stays** connected and that buttons produce events (`evtest`), reconnect after power-cycling the pad and after a phone reboot, rumble/LED/battery, BT + Wi-Fi coexistence, an audio sink; optionally move the `.hcd` into the initramfs (section 8) |
| PCIe Wi-Fi (BCM4375 B1, DWC ch0) | **Working end-to-end (2026-10-15).** Link Gen1 x1; endpoint `14e4:4475`; patched brcmfmac + Samsung firmware. DMA works with 16 MiB `restricted-dma-pool` at `0x92400000` and `PCIE_GEN2` S2MPU window. `host_cap` write at shared-area offset 84 enables firmware data path (`0x00801407` read-back). `wlp1s0` connected to `Gigaclear_2B36` on 2.4 GHz; WPA2 handshake `COMPLETED` (CCMP), DHCP lease `192.168.1.65`/later NetworkManager lease `192.168.1.66`, ping `1.1.1.1` succeeded 3/3 (0% loss). GNOME shows Wi-Fi Connected; user reports reboot and reconnect already work. `usb0` remains unmanaged for the flash/SSH link | Verify clean cold boot with current NetworkManager ordering; confirm debug cleanup/rebuild state; test 5 GHz; isolate which `host_cap` bits are required; confirm NVRAM/regdomain; test Bluetooth pairing/coexistence (section 9.11) |
| CPU frequency / DVFS (section 10) | **Working, manual + boot default (2026-10-16).** ACPM DVFS channel 5 is a `TYPE_BUFFER` channel; a custom single-buffer transport in `exynos-acpm.c` (write 16-byte request, ring doorbell, wait `INTSR1` bit, read reply) works for `get_rate` and `set_rate`. Set requests verified by benchmark on all three clusters up to the vendor maxima (A55 2210 MHz, A78 2808 MHz, X1 2912 MHz). Boot default (lowered 2026-10-16 after thermal tests, 11.6/11.7): A55 1066, A78 1040, X1 1040 MHz; 1794/2080/2080 overheats without a throttle. Debugfs control `/sys/kernel/debug/t2s-dvfs/{set,get}` | **No cpufreq**; TMU temps readable via debugfs `t2s-tmu/temp` but no `/sys/class/thermal` zones; experimental governor `t2s-gov` (11.7), `get_rate` does not track the live clock, voltage handling by ACPM unconfirmed (`fvmap.c` unread), transport is an experiment shortcut (keys on `qlen == 1 && poll == 0`, hits channels 3 and 6 too). Next: ACPM TMU (channel 9) read, then a real cpufreq driver, then revert experiment leftovers |
| GPU / Mali-G78 (section 11) | **Working:** Mali-G78 MC14 Panfrost rendering and GPU-composited `labwc` desktop confirmed; native DRM/KMS scanout now works (sections 11.28–11.43, 15). | Preserve the known-good image/source and scanout pitch. Firefox reports Panfrost; do not assume every app or GNOME Shell uses it. See section 11 for historical investigation. |
| Display / DECON scanout | **Native Exynos2100 DRM/KMS scanout confirmed active (2026-10-23):** CRTC enabled/active, `DSI-1` attached, GNOME Shell framebuffer 1080×2400 XR24, pitch 4352, DMA `0xfa000000`, mode 60 Hz. User confirms distortion is gone and touch works. See 11.43. | Preserve the known-good image/source and working 4352-byte pitch; do not experiment with scanout registers. Keep the earlier unsafe slot-1 `/dev/mem` reservation warning in 11.41 in mind; do not repeat that test. |
| Touch / desktop session | **Touch works and user reports smoothness substantially improved over simpledrm.** Firefox `about:support` reports `Mali-G78 MC14 (Panfrost)`, OpenGL ES 3.1, Mesa 26.2.4 (11.43). | Preserve current working state. Firefox renderer evidence supports GPU acceleration for Firefox; it does not by itself prove every application or GNOME Shell uses Panfrost. |
| USB host mode (section 12) | **Not working.** Kernel now has USB core, xhci and DWC3 host (image `boot-mainline38usb.img`, `dr_mode = "host"`): `usb1`/`usb2` root hubs exist, but any attached device fails with `device descriptor read/64, error -71` then `unable to enumerate USB device`. Live PHY experiments (DP/DM pulldowns, dropping the forced B-session bits, writing the stock `HSP_TUNE` values) made no difference | Not yet known: what was plugged in (hub or bare keyboard), `utmi_clk` handling, DWC3 clocks (stand-in fixed clocks), VBUS/MUIC routing (`max77705-charger` has no DT node). Host mode removes the `usb0` gadget link, so use Wi-Fi SSH. See section 12 |
| PMU/IOMMU | Latest notes raise a possible NULL IOMMU-domain panic and a possible missing `pmu_alive` mapping/node | Confirm against the exact current source, built image and boot log before editing |

## Non-negotiable workflow and safety rules

- **Never modify `go.sh`.**
- Work from `~/s21`; compare `linux/` (mainline-ish tree) with `kernel/` (Samsung vendor 4.19 reference for this device).
- Do not request or give an agent the full `s21.zip`; it has tens of thousands of entries and a huge live-DT dump.
- Use one compact, read-only collection block at a time. Make one minimal, evidence-backed change and test it.
- Resolve phandles in the target DTS. Never copy raw phandle numbers between DTBs/DTS files.
- No guessed MMIO addresses, arbitrary `/dev/mem` writes, or speculative register edits. Earlier unsafe register probing caused a kernel panic.
- Do not run `fsck`, format, or write raw to Android UFS partitions, with one exception: the `boot` partition may be written by the guarded swap scripts in section 14 (checksum + size + read-back checks), nothing else. The only other intended writes to `/dev/sda34` are to the Arch rootfs image file (loop-mounted as `/`); do not modify any other Android userdata files. Record the exact mount options for the image location before changing them (`mount | grep -E 'sda34|loop'`).
- Object compilation is not proof of a full kernel link, successful probe, ALSA registration, or audible playback.
- Check artifact timestamps and build logs before booting; do not assume a source diff was built into the running image.
- Distinguish observations from hypotheses. Do not claim a fix until the corresponding test passes.

## 1. Persistent rootfs / loop-image workflow — current status

The Claude continuation initially proposed adding loop support and patching `init.c` to mount `/dev/sda34`, attach `linux/rootfs.img`, and switch root. That proposal was based on incomplete inspection and is superseded by the observed working setup:

- The system already persists files on UFS and can boot directly into Arch using the current boot image.
- `init.c` delegates rootfs setup to `busybox sh /rootfs.sh` and then executes `switch_root /newroot /sbin/init` once `/go` is present. The actual rootfs setup belongs to `rootfs.sh`/`rootfs.sh.in`, not an invented new `init.c` path.
- `/dev/sda34` (Android userdata, F2FS) is mounted at `/mnt/android-data` and holds the Arch rootfs image, which is attached with loop and used as `/` (ext4, ~31.2 GiB, ~10 GiB used in a recent `fastfetch`). The 2026-10-13 notes recorded this mount as read-only, before the image workflow was in use; the current mount options for the image's location are not recorded here, so check `mount` before changing anything. Do not add another mount path just to recreate existing behavior.
- **Writes work through this path.** Changes made on the Arch root persist across reboots (for example the Bluetooth `.hcd` firmware file and `bt-rebind.service` survived a reboot).
- **Write integrity test (2026-10-14):** a 1 GiB random file was written to the Arch root with `dd conv=fsync` (5.55 s, ~193 MB/s including the flush), `drop_caches` was run, and the read-back SHA-256 matched the source (`6dd27a63...`). No I/O errors appeared in `dmesg` (the only grep hits were unrelated systemd `/proc/scsi` and loopback lines). An earlier unsynced ~200 MB write showed ~1.3 GB/s, which is page cache and not a device speed.
- Loop-image support/setup is reported to already work. Do not add another `.c` patch, duplicate `CONFIG_BLK_DEV_LOOP` fragment entry, or extra `step26.sh` check/edit just to enable functionality that is already working.
- Do not create a new 24 GiB image or rsync the system as part of this update. Preserve the working boot/rootfs workflow. Only inspect `rootfs.sh.in` if a future, specific rootfs change requires understanding its current behavior.

The transcript's unrelated Phosh home-surface `invalid_size` debugging is not part of the S21 UFS/audio/PMIC status and is intentionally not merged into these project notes.

---

## 1. UFS — current state and next work

### Current kernel-driver results (2026-10-13 notes)

The custom `ufs-e2100-drv.c` kernel driver was reported to enumerate the internal storage:

- `/dev/sda` was approximately 119.1 GiB, with `/dev/sda1` through `/dev/sda34` in the recorded boot.
- Additional logical units appeared as `/dev/sdb` through `/dev/sde`; exact devices can vary by boot.
- `/dev/sda34` was identified as Android `userdata`, F2FS, and mounted at `/mnt/android-data` **read-only** at the time of this 2026-10-13 test; it now also hosts the loop-mounted Arch rootfs image, which is written to (see section 1).
- Listing `media/0/DCIM/Screenshots` worked. A screenshot was parsed as a 1080×2400 JPEG and read successfully.
- A reported SHA-256 for that screenshot was `76090f5d9e136b7896b1a0ab85ade18865e47a901cd08da5e4e998556e01748c`. Repeated reads using different chunk sizes had matching hashes.
- A 4 GiB direct sequential read from `/dev/sda34` completed in 3.44954 s (reported about 1.2 GB/s). A separate 1 GiB read completed in 1.16174 s (about 924 MB/s).
- 128 MiB reads from `/dev/sda` completed at reported rates between about 733 MB/s and 1.3 GB/s under different queue caps. A 128 MiB test with `max_sectors_kb=16`, `256`, and `1024` completed in all three cases.
- Reading the first MiB of `/dev/sda` returned MD5 `55193c4c272b8ad2885098dd8fda3bf9`, matching the user’s expected prior value.
- `dmesg | grep -c saved_err` remained `0` after the reported 1 GiB/4 GiB tests. This only checks that exact string; it is not a comprehensive error audit.

**Assessment:** provisionally stable for substantial sequential reads and read-only F2FS/file access. Writes are working in practice through the loop-mounted rootfs image on `sda34` (the Arch root is read-write and persists across reboots), and a single 1 GiB write/read-back hash test passed (see section 1). Random reads, mixed workloads, long-duration stress and reset/recovery behaviour have not been validated. Do not test writes against Android partitions other than through the rootfs image.

### Earlier manual-probe failure — historical, superseded by the driver results above

The earlier `u8.c` userspace UFS probe could complete `TEST UNIT READY`, but both `READ CAPACITY(10)` (8-byte data-in) and `INQUIRY` (36-byte data-in) failed with `IS bit17`. The response UPIU header was written and OCS was `00`, but the data buffer remained `0xaa`. INQUIRY showed `PRDT_HIT=5` while DMA counters remained zero. ITMON captured a BUS0_DP response-write DECERR record; the logged zero address may mean the fault address was not latched.

Tests already reported as unsuccessful: PRDT strides of 16 and 128 bytes, IOCC on/off, `config_host` variants, FMP/SMU checks, DMA base `0xa8000000` versus `0xa8080000`, and writes involving `V2P1_CTRL`, `1US_TO_CNT_VAL`, error-enable, software-reset and clock-stop controls. SMU region 0 appeared open (begin `0`, end `0xffffffff`, LUN mask `0xff`, control `0xf1`; read/write aborts zero). Do not repeat these experiments without new evidence.

### Source/DT context from the earlier investigation

- The vendor UFS host node is `13100000.ufs`; the vendor implementation is `kernel/drivers/scsi/ufs/ufs-exynos.c` and uses Exynos2100 CAL support including `ufs-cal-2100.h`.
- Related vendor files include `ufs-cal-if.c/.h`, `ufs-cal-9820.c/.h`, `ufs-vs-regs.h`, `ufs-vs-mmio.h`, and FMP-related code.
- The vendor node was reported to include six register regions, clocks, interrupts, `dma-coherent`, PMU/sysreg phandles, IOCC and PHY-isolation settings, and `phy-tcxo-con`.
- A previous inspection of the mainline-ish `linux/drivers/ufs/host/ufs-exynos.c` found no Exynos2100 compatible/driver-data entry, and no Exynos2100 variant in the inspected Samsung UFS PHY driver. This is a statement about the checked-out tree at that time, not a guarantee about every current upstream branch.
- A previous target first-light DTS (`v25`) had the `ufs_dma@a8000000` reserved region but no UFS host node. The later working custom driver changes the situation; verify the current DTS and DTB rather than relying on that old snapshot.
- Earlier DT facts: USI sysreg `0x11d21000` (not `0x11e21000`), USI offset `0x1c`, PERIC2 pinctrl base `0x11d30000`, Exynos2100 clock controller `0x1A330000`, and vendor clock IDs `0x7aa`/`0x7ae` are ACPM-mediated. These facts do not, by themselves, identify a fix.

### UFS next steps

1. Preserve the currently working `ufs-e2100-drv.c` and PRDT configuration. Identify the exact source revision, `Image`, DTB and boot that produced the good reads.
2. Inspect the full current `dmesg` for UFS, SCSI, DMA, timeout, reset and I/O errors; do not rely only on `saved_err` counts.
3. Run bounded **read-only** random-access and mixed-read tests, checking data consistency and logs before/after.
4. Do not write raw to Android partitions or touch Android userdata files other than the rootfs image. Writes via the loop-mounted rootfs image are the working path; if a write stress or integrity test is wanted, run it inside the Arch root (on the image), not against `/dev/sda34` directly.
5. If a regression appears, compare the current kernel driver against vendor UFS descriptor definitions and initialization before changing anything.
6. Once audio works, an MP3 stored under `/mnt/android-data/media/0/Download` can provide an end-to-end UFS-read → decoder → ALSA/ABOX → speaker test.

## 2. Audio — current state and next work

### Hardware and configuration facts

Reported earlier:
- CS35L41 amplifiers detected on I²C bus 3 at `3-0040` and `3-0041`, both Revision A0.
- ABOX node `18c50000.abox`; ABOX-GIC `18cf1000.abox-gic`.
- ABOX SRAM read/write, audio PMU state, H-Arx/secure firmware services and Calliope firmware files were reported present/working in earlier tests. Later PMU notes question whether the Linux PMU-interface mapping is actually initialized; re-verify the exact current boot rather than treating the older observation as conclusive.
- Firmware files reported present: `calliope_sram.bin`, `calliope_dram.bin`, `calliope_sram_2.bin`, `calliope_dram_2.bin`.

Recorded built-in config:
```text
CONFIG_SND_SOC_SAMSUNG_ABOX=y
CONFIG_SND_SOC_SAMSUNG_ABOX_VERSION=0x30101
CONFIG_SND_SOC_SAMSUNG_ABOX_UDMA=y
CONFIG_SND_SOC_SAMSUNG_ABOX_V3_1=y
CONFIG_SND_SOC_SAMSUNG_ABOX_DRAM_SIZE=0x2800000
CONFIG_SND_SOC_EXYNOS2100_MADERA=y
CONFIG_SND_SOC_CS35L41_LIB=y
CONFIG_SND_SOC_CS35L41=y
CONFIG_SND_SOC_CS35L41_I2C=y
```

Relevant paths:
- Machine driver: `linux/sound/soc/samsung/exynos2100_madera.c`
- ABOX: `linux/sound/soc/samsung/abox/`
- CS35L41: `linux/sound/soc/codecs/cs35l41.c`, `cs35l41-lib.c`, `cs35l41-i2c.c`

`exynos2100_madera.o` and `abox_if.o` compiled in earlier builds. Full ABOX build/link and runtime success must be verified against the current checkout.

### Topology and routing

- ABOX DAI index `2` maps to `UAIF2`.
- Stock T2S notes identify UAIF2 as the speaker path for the two CS35L41 amplifiers; UAIF6 is associated with VTS.
- The expected topology is Madera sound node → UAIF2 → both CS35L41 devices. Verify the current target DTS, valid phandles, and driver binding; a prior grep of an older first-light DTS did not find the expected node.
- A prior route investigation identified these mixer settings as required for the silence test:
  - `ABOX SPUS ASRC0 = on`
  - `ABOX SPUS OUT0 = SIFS0`
  These controls are runtime state and may need to be reapplied after reboot.
- Inspect the vendor `exynos2100-smdk2100.dts` Madera clock block as a format reference only. Resolve all clock phandles in the target DTS; never copy raw phandle values.

### Latest audio stream result from the 2026-10-13 continuation

The silence-stream test got further than the earlier “no backend DAIs” state:

- The DAPM route connected and `aplay` opened the PCM.
- ABOX downloaded `calliope_sram.bin`; the AUD firmware verified.
- Stage 2 access was allowed and `abox_core_power(1)` ran.
- UAIF2 and RDMA0 were configured for 48 kHz, 16-bit, 2-channel audio.
- Both amplifiers were told to use a system clock of 1.536 MHz.
- **Blocking error:** both amps logged `Enable(1) failed: -110` (`ETIMEDOUT`) before DMA started. The failures occurred about 125 ms and 108 ms after their `set_sysclk` calls.
- The stream stopped after roughly 0.56 s with an I/O error; close logged `Invalid calliope state: 2`. The notes do not establish what state 2 means.
- No Calliope handshake/IPC lines were seen after power-on in that capture. DSP/core execution is therefore not yet proven.

Candidate explanations remain hypotheses:
1. **Clock mismatch:** the amps were given 1.536 MHz while UAIF logged `bclk=24576000`; the fixed-clock stand-in may not actually change rate when `clk_set_rate()` is called.
2. **Interrupt path:** earlier probe logs reported `request_irq(0)` failures, and a dummy SPI 600 interrupt / forced-SELF debug path was mentioned. Confirm the actual IRQ mapping and the exact code that returns `-ETIMEDOUT`.
Do not choose between these explanations until the timeout call site, current driver modifications and runtime IRQ/clock evidence are inspected.

### Immediate audio diagnostic plan

**First, read-only PC checks** from `~/s21`:

```sh
cd ~/s21
C=linux/sound/soc/codecs
A=linux/sound/soc/samsung/abox

echo "=== Enable failure / local debug changes ==="
grep -nE 'Enable\\(%d\\) failed|t2s DEBUG|forced SELF' "$C"/cs35l41*.c

echo "=== Timeout and lock-wait sites ==="
grep -nE 'ETIMEDOUT|read_poll_timeout|wait_for_completion|PLL_LOCK|pll_lock|irq_poll' \
  "$C"/cs35l41.c "$C"/cs35l41-lib.c | head -80

echo "=== Main amp event ==="
n=$(grep -n 'static int cs35l41_main_amp_event' "$C"/cs35l41.c | head -1 | cut -d: -f1)
[ -n "$n" ] && sed -n "${n},$((n+80))p" "$C"/cs35l41.c

echo "=== Global enable ==="
n=$(grep -n 'int cs35l41_global_enable' "$C"/cs35l41-lib.c | head -1 | cut -d: -f1)
[ -n "$n" ] && sed -n "${n},$((n+90))p" "$C"/cs35l41-lib.c

echo "=== Machine-driver clock setup ==="
sed -n '630,680p' linux/sound/soc/samsung/exynos2100_madera.c

echo "=== Invalid Calliope state ==="
grep -rn 'Invalid calliope state' -B14 -A4 "$A" --include='*.c' | head -60

echo "=== SPK enable path ==="
grep -n 'early SPK_ENABLE' -B12 -A8 "$A/abox_if.c"
```

**Then, on the phone after the correct image is booted**, collect the current state before another stream test:

```sh
{
  echo '== amp IRQ counters =='
  grep -iE 'cs35l41|gic.*600| 6[0-9][0-9]:' /proc/interrupts | head -40
  echo '== amp probe / IRQ messages =='
  dmesg | grep -iE 'cs35l41|request_irq|3-0040|3-0041|4-0040|4-0041' | head -100
  echo '== amp regmap debugfs =='
  ls /sys/kernel/debug/regmap/ 2>&1 | grep -E '3-004[01]|4-004[01]'
  echo '== ABOX / IOMMU / PMU =='
  dmesg | grep -iE 'abox|sysmmu|iommu|pmu|calliope|madera|uaif|firmware|defer|Oops|BUG|panic' | tail -180
  echo '== ALSA cards and PCMs =='
  cat /proc/asound/cards
  cat /proc/asound/pcm 2>/dev/null
} 2>&1 | tee /tmp/audio_current.txt
```

After reviewing the timeout call site and this output, make one change only. If it waits for PLL lock, verify the actual BCLK/clock provider and rates. If it waits for an IRQ/event, establish the correct interrupt mapping or a source-justified polling fallback. Do not bypass the timeout merely to claim playback.

### Audio continuation — UAIF2 BCLK and CS35L41 PLL (2026-10-24)

This continuation supersedes the earlier *numerical* BCLK observation in the 2026-10-13 notes; the timeout itself remains unresolved.

**Measured on the phone after a 48 kHz, S16_LE, stereo silence stream:**
```text
t2s uaif2 div: parent=393216000 ratio=4 reg=00000003
abox-if 18c50c20.abox-uaif: rate=48000, width=16, channel=2, bclk=98304000
t2s CMU PLL_AUD0 CON0=00000010 CON3=a05b0200 (en=b31 stable=b29)
t2s CMU MUX_UAIF2=00000000 DIV_UAIF2=00000003 DIV_AUDIF=00000002
```

**Interpretation, with evidence separated from hypotheses:**
- [B] The stream values are 48,000 Hz, 16-bit, two channels, and the UAIF log reports BCLK = **98.304 MHz**. The UAIF divider log reports a 393.216 MHz parent and ratio 4, consistent with 98.304 MHz.
- [I] The expected serial bit-clock for 48 kHz × 16 bits × 2 channels is 1.536 MHz, so the reported clock is 64× that value. This is a discrepancy to investigate, not proof that a physical 98.304 MHz clock reaches the CS35L41 devices.
- [B/source inspection] `exynos2100_madera.c` defines `MADERA_AMP_RATE` as 48000 and `MADERA_AMP_BCLK` as `MADERA_AMP_RATE * 16 * 4` = 3.072 MHz. The machine setup calls `snd_soc_component_set_sysclk(amp, 0, 0, drvdata->opclk.rate, ...)` and `snd_soc_dai_set_sysclk(amp_dai, 0, MADERA_AMP_BCLK, ...)`; these are distinct component-level and DAI-level clock calls.
- [?] The observed component sysclk/opclk value in the earlier trace was 1.536 MHz, while the DAI call requests 3.072 MHz. The DTS grep did not find `cirrus,opclk` in the inspected target DTS, so determine whether the opclk comes from another included file or a default before treating 1.536 MHz as intentional.
- [source inspection] In the vendor CS35L41 driver, `cs35l41_component_set_sysclk()` maps `clk_id` 0→SCLK, 1→LRCLK, 2→PDMCLK, 3→SELF, 4→MCLK. The single `PLLSRC_SELF` assignment found at vendor line 1487 is simply the `case 3` mapping, not a special fallback. The machine driver passes component `clk_id` 0. In our tree, the `t2s DEBUG` assignment at `linux/sound/soc/codecs/cs35l41.c:833` unconditionally overrides the selected source to SELF; do not remove it until the actual clock/timeout evidence is reviewed.
- [source inspection] `abox_dsif_set_bclk_ratio()` is registered in DSIF DAI ops, and `exynos2100_madera.c` calls `snd_soc_dai_set_bclk_ratio(cpu_dai, 64)` in the DSIF `hw_params` path. UAIF2 does not use that DSIF callback. The UAIF log says its `clk_set_rate` request was 98.304 MHz despite the displayed 48 kHz × 16 × 2 stream values; the source/caller and clock-provider behavior still need to be traced.
- [B] Both CS35L41 devices previously timed out with `Enable(1) failed: -110` before DMA started. No successful audible playback has been demonstrated.

**Current assessment:** investigate the UAIF2 BCLK rate request/provider and the CS35L41 enable timeout together. Do not yet conclude that the cause is either a PLL reference mismatch or an IRQ problem. The vendor driver excerpt showed `PLL_OPENLOOP` being set when the input frequency changes, but the complete subsequent register sequence and the exact timeout call site are still needed. The reported `PLL_AUD0` fields alone do not establish PLL lock at the amplifier.

**Next read-only PC checks** (no edits or rebuild):
```sh
cd ~/s21
A=linux/sound/soc/samsung/abox
echo '=== bclk usage registration'
sed -n '699,735p' "$A/abox.c"
echo '=== UAIF hw_params and clock request'
sed -n '420,480p' "$A/abox_if.c"
echo '=== Madera UAIF ops / hw_params'
sed -n '405,435p' linux/sound/soc/samsung/exynos2100_madera.c
echo '=== clock provider and UAIF2 BCLK definition'
grep -rnE 'abox_clk_uaif2_bclk|clk_bclk|UAIF2.*BCLK|t2s uaif2 div' linux/sound/soc/samsung/abox linux/arch/arm64/boot/dts 2>/dev/null | head -100
```

Paste the output before changing anything. In particular, establish why the UAIF `clk_set_rate()` path requests 98.304 MHz and whether `clk_bclk` is a fixed-clock stand-in whose reported rate is not physically programmable. Keep the existing phone-side IRQ/CS35L41/ABOX diagnostic collection above as the next runtime evidence; do not bypass `-ETIMEDOUT`, write PMU/MMIO registers, or change the PLL source speculatively.

### Audio continuation — RDMA playback teardown after amp enable recovered (2026-10-24)

This update records the latest phone-side playback attempt. It does **not** establish successful audible playback. Preserve the prior UAIF2 clock investigation above; the latest log now reports the requested BCLK as 1.536 MHz, so the earlier 98.304 MHz observation is not a stable invariant and must be understood in terms of the exact run/register state.

**Latest observed stream log** (phone, `aplay -D hw:0,0 -f S16_LE -r 48000 -c 2 -d 2 /dev/zero`):

```text
[  792.995343] abox 18c50000.abox: abox_enable
[  792.995932] abox 18c50000.abox: Calliope is ready to sing (version:\x00\x00\x00\x00)
[  792.995978] abox-rdma 18c51000.abox-rdma: abox_rdma_open
[  794.003791] abox-rdma 18c51000.abox-rdma: close timeout
[  794.005113] abox-if 18c50c20.abox-uaif: abox_uaif_hw_params[P]
[  794.005135] abox-if 18c50c20.abox-uaif: early SPK_ENABLE ctrl0=01880015
[  794.005157] abox-if 18c50c20.abox-uaif: t2s CMU PLL_AUD0 CON0=00000010 CON3=a05b0200 (en=b31 stable=b29)
[  794.005168] abox-if 18c50c20.abox-uaif: t2s CMU MUX_UAIF2=00000000 DIV_UAIF2=000000ff DIV_AUDIF=00000002
[  794.005180] abox-if 18c50c20.abox-uaif: Set AUD_PLL rate: 983040000 -> 1179648000
[  794.005192] abox-if 18c50c20.abox-uaif: audif clock: 24576000
[  794.005199] abox-if 18c50c20.abox-uaif: rate=48000, width=16, channel=2, bclk=1536000
[  794.005222] abox-if 18c50c20.abox-uaif: t2s CMU PLL_AUD0 CON0=00000010 CON3=a05b0200 (en=b31 stable=b29)
[  794.005232] abox-if 18c50c20.abox-uaif: t2s CMU MUX_UAIF2=00000000 DIV_UAIF2=000000ff DIV_AUDIF=00000002
[  794.005264] abox 18c50000.abox: abox_cmpnt_adjust_sbank(0x10, 125ms): 512
[  794.005285] abox-rdma 18c51000.abox-rdma: Playback:Total=96000 PrdSz=6000(24000) #Prds=4 rate=48000, width=16, channels=2
[  794.012208] abox-if 18c50c20.abox-uaif: abox_uaif_mute_stream[P](0)
[  794.012313] abox 18c50000.abox: asrc_config(3, 0, 15, 48000Hz, 15, 48000Hz, 1000, 16bit, 0)
[  794.012329] abox 18c50000.abox: ABOX SPUS ASRC0 on
[  794.012437] abox-rdma 18c51000.abox-rdma: abox_rdma_trigger(1)
[  794.579858] abox-rdma 18c51000.abox-rdma: abox_rdma_trigger(0)
[  794.579909] abox-if 18c50c20.abox-uaif: abox_uaif_mute_stream[P](1)
[  794.583862] abox-rdma 18c51000.abox-rdma: abox_rdma_close
[  794.583886] abox 18c50000.abox: ABOX SPUS ASRC0 off
[  795.087785] abox 18c50000.abox: abox_disable
[  795.187822] abox 18c50000.abox: abox_cpu_suspend_complete: timeout
[  795.287836] abox 18c50000.abox: standby timeout(0)
[  795.287859] abox 18c50000.abox: standby timeout(1)
```

**What this establishes [B]:**

- The ABOX firmware handshake is now seen (`Calliope is ready to sing`). This is a new milestone relative to the earlier reports where the handshake was absent.
- In this run, UAIF reports `rate=48000`, `width=16`, `channel=2`, `bclk=1536000`, matching the nominal `48 kHz × 16 × 2 = 1.536 MHz` bit-clock calculation. The logged `DIV_UAIF2=0xff` differs from the earlier run's `0x03`; the previous 98.304 MHz report therefore must not be generalized to this run.
- RDMA opens, configures a 4-period playback buffer (`Total=96000`, `PrdSz=6000(24000)`, `#Prds=4`), unmutes, configures ASRC0, and receives `abox_rdma_trigger(1)`. About 568 ms later it receives `abox_rdma_trigger(0)` and is closed.
- The captured PCM status after the command is `closed` for both `status` and `hw_params`. That is expected after teardown and does not reveal why `aplay` returned an I/O error.
- `close timeout` occurs before `hw_params` in this log, and `abox_cpu_suspend_complete: timeout` plus `standby timeout(0/1)` occur during shutdown. Their exact meanings and causal relation to the playback error are **not established** until their source call sites are inspected.
- The earlier CS35L41 `Enable(1) failed: -110` and register dump lines were absent from the latest filtered capture. Treat this as evidence that those messages did not occur in this particular capture, not as proof that both amps produced audible output.

**Current interpretation [I]:** the immediate focus has moved from the former amp-enable timeout to the PCM/RDMA lifecycle and the exact userspace failure. The stream is configured and started, but it is stopped before the requested two-second duration. That alone does not distinguish a userspace-side stop, ALSA error, ABOX/DSP event, or a driver failure. The RDMA `close timeout` may be a stale/previous-open cleanup issue because it appears before `hw_params`; inspect its implementation before assigning causality. Likewise, the suspend/standby timeouts appear after the stream stops and may be shutdown fallout rather than the initiating error.

**Next step — read-only source inspection on PC** (do not edit/rebuild yet):

```sh
cd ~/s21
A=linux/sound/soc/samsung/abox

echo '=== RDMA close timeout source'
grep -rnE 'close timeout|abox_rdma_close|abox_rdma_trigger' \\
  "$A" --include='*.c' --include='*.h' | grep -v '\\.bak'

echo '=== RDMA trigger, hw_params, and error paths'
grep -rnE 'abox_rdma_hw_params|abox_rdma_trigger|SNDRV_PCM_TRIGGER_START|return -EIO' \\
  "$A" --include='*.c' --include='*.h' | grep -v '\\.bak'

echo '=== ABOX suspend/standby timeout source'
grep -rnE 'abox_cpu_suspend_complete|standby timeout' \\
  "$A" --include='*.c' --include='*.h' | grep -v '\\.bak'
```

**Next step — capture the actual userspace result on the phone** (run one test and preserve stderr):

```sh
echo '=== playback test'
aplay -D hw:0,0 -f S16_LE -r 48000 -c 2 -d 2 /dev/zero
echo "aplay_exit=$?"

echo '=== relevant kernel messages'
dmesg | grep -iE 'abox-rdma|abox-if|asrc|calliope|suspend_complete|standby timeout|underrun|I/O error' | tail -70

echo '=== PCM state after test'
cat /proc/asound/card0/pcm0p/sub0/status 2>/dev/null
cat /proc/asound/card0/pcm0p/sub0/hw_params 2>/dev/null
```

Decision rule: identify the code path that prints `close timeout`, the return/error path from the RDMA trigger and PCM callbacks, and the exact `aplay` stderr/exit status before making a change. Do not suppress the timeout, extend the test by changing driver behavior, or infer that playback is working merely because `trigger(1)` appears. Keep the existing early `SPK_ENABLE` and `Enable BCLK` debug changes recorded as experimental state; do not silently promote them to a final machine-driver design.

### ABOX IOMMU and PMU investigation — unresolved

The latest pasted notes report:
- ABOX previously panicked around `iommu_get_domain_for_dev()` when the domain was NULL. A NULL guard was reportedly present in `abox.c` around line 3776, but whether it was in the image that booted was not established.
- `CONFIG_EXYNOS_IOMMU=y`; the mainline-ish driver was reported to match `samsung,exynos-sysmmu`, and the target DTS had a `sysmmu_aud` node at `0x18d50000` and an `iommus` property on ABOX. This does not prove a domain/group was attached. Inspect current `dmesg`, `/sys/kernel/iommu_groups`, platform driver links and the exact running image.
- A possible PMU-interface mismatch was identified: `exynos-pmu-if` reportedly binds to `samsung,exynos-pmu`, while the target DTS had a `pmu_system_controller` node compatible with `samsung,exynos2100-pmu` (a syscon), and only `live.dts` appeared to contain a separate vendor PMU-interface node. If `pmu_alive` is NULL, `exynos_pmu_update()` may return `-ENODEV`, and `abox_core_power()` may ignore that return. This is a hypothesis until the current source, target DT and return values confirm it.
- A previous `/dev/mem` snippet contained `pass` in its read loop and therefore read **no PMU register values**. Do not treat it as evidence of register contents.
- Do **not** manually write PMU registers. Inspect the driver initialization and target/live DT first; do not invent a PMU node or SMC arguments without vendor-source evidence.

## 3. ACPM / PMIC / RTC status

The separate project-status notes record the following verified results (milestone v17; last recorded 2026-10-05):

- ACPM mailbox communication works using the `samsung,exynos850-mbox` compatible with the corresponding device-tree nodes.
- PMIC reads through ACPM channel 2 work; register `0x0d` returned PMICID `0x19` in `pmicrd.py`.
- Custom driver `t2s_acpm_rtc.c` reads the S2MPS23 RTC correctly and matches UTC.
- RTC writes were verified on hardware: `hwclock --set` and `hwclock -w -u` updated the PMIC RTC registers; the write sequence bulk-writes the time counters and pulses `WUDR` (bit 1 of register `0x02`) to latch the update.
- The recorded working DTS includes SRAM at `0x2039000`, mailbox at `0x15900000`, ACPM node compatible `samsung,exynos2100-acpm-ipc`, and an RTC child node.
- Kernel config includes `CONFIG_MAILBOX`, `CONFIG_EXYNOS_MBOX`, and `CONFIG_EXYNOS_ACPM_PROTOCOL`. `RTC_SYSTOHC` was intentionally disabled during testing.

**See also section 10:** DVFS (CPU frequency) over ACPM channel 5 is being investigated; the same ACPM transport works for PMIC/RTC on channel 2.

**Still unresolved:** `syscon-poweroff` toggling PS_HOLD at `0x30c` causes a reboot loop instead of a clean shutdown. Proper PMIC/APM shutdown sequencing is not yet implemented or verified. A full S2MPS23 MFD/regulator driver and battery/charging support also remain future work. Keep the RTC auto-write setting disabled until its behavior is fully characterized.

Relevant recorded files: `t2s_acpm_rtc.c`, `exynos2100-t2s-firstlight-v17.dts`, `t2s-v17.fragment`, `step17.sh`, and `pmicrd.py`.

---

## 3. Build/deployment and runtime checklist

Before every boot:
```sh
cd ~/s21
date
ls -l --time-style=full-iso Image t2s.dtb Image.audio1 2>&1
grep -nE ' error|Error [0-9]|\\*\\*\\*' step26.log 2>/dev/null | head -40
git -C linux status --short 2>/dev/null
```

Use the script appropriate to the current branch/revision (`step23.sh` was the later audio workflow; a later DTS/audio continuation used `step26.log`). Confirm the script and artifacts correspond to the intended source before booting. Keep `Image.audio1` as fallback if that is still the known-good backup. **Do not modify `go.sh`.**

After boot, collect:
- `uname -a`, image/build marker if available, and current DTB/source identity.
- Full relevant `dmesg` for UFS/SCSI/DMA or ABOX/Calliope/Madera/UAIF/CS35L41/IOMMU/PMU.
- `/proc/asound/cards`, `/proc/asound/pcm`, `aplay -l`, and `/sys/kernel/debug/devices_deferred`.
- Platform device/driver bindings for UFS, ABOX, ABOX-GIC, SysMMU and audio.
- Pstore only if a hang/reboot occurred; check timestamps before treating it as current.

## 5. Key confirmed addresses, paths and project inventory

- Workspace: `~/s21`
- Mainline-ish kernel: `linux/`
- Samsung vendor 4.19 reference: `kernel/`
- Never-edit boot/push workflow: `go.sh`
- Later audio workflow: `step23.sh`; later DTS/build notes refer to `step26.log`
- Current build path for Bluetooth: `step28.sh` → `exynos2100-t2s-firstlight-v28.dts` (`inner14.sh` is generated; do not hand-edit)
- Bluetooth firmware: `~/s21/bcm4375B1_semco_sem.hcd` → phone `/lib/firmware/brcm/BCM4362A2.samsung,t2s.hcd`; BT UART `10840000.serial` (SPI 533), USI `usi@108400c0`; rebind unit `/etc/systemd/system/bt-rebind.service`
- UFS vendor driver: `kernel/drivers/scsi/ufs/ufs-exynos.c`
- UFS manual probe utility: `u8.c` (historical investigation; not the current working storage path)
- Audio machine driver: `linux/sound/soc/samsung/exynos2100_madera.c`
- ABOX sources: `linux/sound/soc/samsung/abox/`
- CS35L41 sources: `linux/sound/soc/codecs/`
- UFS controller node in vendor DT: `13100000.ufs`
- UFS reserved DMA area reported: `0xa8000000`
- ABOX: `18c50000.abox`; ABOX-GIC: `18cf1000.abox-gic`
- Audio SysMMU: `0x18d50000`
- CS35L41 addresses: I²C bus 3, `0x40` and `0x41`
- USI sysreg: `0x11d21000`, offset `0x1c`
- PERIC2 pinctrl base: `0x11d30000`
- Exynos2100 clock controller: `0x1A330000`; IDs `0x7aa`/`0x7ae` were identified as ACPM-mediated vendor IDs

## 6. Public upstream context (checked 2026-10-13)

Public kernel references confirm that the upstream Exynos UFS driver is a SoC-specific hook layer and that recent upstream development has added support for other SoCs, including ExynosAutov920. The public references found in this check do **not** establish upstream Exynos2100/S21 UFS support. Therefore, the checked-out local tree and its actual compatible table remain the source of truth for this project.

- Linux kernel UFS documentation: https://www.kernel.org/doc/html/latest/scsi/ufs.html
- Exynos UFS driver config/SoC support index: https://www.cateee.net/lkddb/web-lkddb/SCSI_UFS_EXYNOS.html
- ExynosAutov920 support patch discussion (April 2026): https://www.spinics.net/lists/kernel/msg6158970.html
- ExynosAutov920 driver patch: https://www.spinics.net/lists/kernel/msg6158975.html

## 7. Fresh-session hand-off

Continue from `~/s21` on the Galaxy S21+ (`SM-G996B`, Exynos 2100). Preserve known-good builds and verify the exact running image/DTB before changes.

- **Working:** persistent Arch rootfs image on `/dev/sda34`, PCIe Wi-Fi, Bluetooth, ACPM CPU clock control, Panfrost rendering, native DRM/KMS scanout, and Android/Linux boot switching.
- **Audio unresolved:** the output list shows “Built-in Audio Stereo”, and a playback attempt configures UAIF/RDMA, but the stream terminates early with I/O error and audible output is unproven. The earlier CS35L41 `-110` timeout is not present in every capture. Latest investigation points to Calliope init touching `0xe08ff100`; confirm its mapping and firmware disassembly before editing.
- **USB host unresolved:** devices fail enumeration with `-71`.
- **Windows ARM64:** Setup boots after the in-memory `CNTFRQ` patch; continue from section 13.
- **Next work:** Wi-Fi cleanup/validation in section 9.11, audio diagnostics in section 2, and preserve display state in sections 11.43/15.
- **Safety:** never edit `go.sh`; never write raw Android UFS partitions (except guarded `boot` swap scripts in section 14); never write PMU registers or make speculative MMIO changes.

## 8. Bluetooth (BCM43xx / UART1) — WORKING (2026-10-14); DualSense HID fixed (2026-10-17)

**Status: works out of the box after boot.** Cold boot → `bt-rebind.service` rebinds the driver once the rootfs is up → patch downloads → `bluetoothctl power on` succeeds. Observed: patch started at ~19.9 s, finished at ~43.3 s (build `0176`, `BCM4375B1 Palette SEMCO BT EPA E43 Ant0`), with nothing polling. Five consecutive manual unbind/bind cycles also all reached build `0176` and `power on` succeeded. `scan on` found nearby devices, including a DualSense.

**Cold boot verified once. A real connection (DualSense) now works since 2026-10-17, after a kernel config fix; see "DualSense pairing" below.** Still to do: repeat a few reboots, and try an audio sink, before calling it fully closed.

### The two fixes that were both needed

1. **`samsung,clkreq-on` on the UART1 USI node.** `exynos-usi.c` only writes `USI_OPTION` `CLKREQ_ON` (and clears `CLKSTOP_ON`) when this property is present; the binding says it is needed for UART mode. Without it, UART1 RX only worked while something kept reading UART registers (tight `/dev/mem` poll of `UFSTAT`); unpolled, the first HCI command (`0x0c03` Reset) timed out. The property lives in `exynos2100-t2s-firstlight-v28.dts`, inside `usi_peric1_uart1: usi@108400c0` right after `samsung,mode = <USI_V2_UART>;`. Confirmed in the running DT at `/sys/firmware/devicetree/base/usi@108400c0/samsung,clkreq-on`.
   - v28 also changed `T2S_UART1_CLK_HZ` from `200000000` to `199400000`. Both changes were booted together, so the clock change was not isolated; `clkreq-on` is the evidenced cause.
2. **Correct Broadcom patch file.** The chip reports `BCM4375B1`, but the kernel requests `brcm/BCM4362A2.samsung,t2s.hcd`. The old file at that path failed at the first RAM write (`command 0xfc4c tx timeout`, `Patch failed (-110)`). Replacing it with `~/s21/bcm4375B1_semco_sem.hcd` (176755 bytes, SHA-256 `ecfcf69851663f782f3ef00aae921bbfb41095938f8f151da4ea0da2c6f3779f`) fixed the patch download. The file is installed on the phone as `/lib/firmware/brcm/BCM4362A2.samsung,t2s.hcd`. Where this file originally came from was not recorded.

### Boot-time behaviour

`hci_uart_bcm` is built in and binds at ~0.7 s, before the rootfs (and firmware directory) exists. That first attempt reaches the chip but logs "firmware Patch file not found" and leaves it on ROM firmware. A oneshot unit rebinds the serdev device after the rootfs is mounted:

```ini
# /etc/systemd/system/bt-rebind.service  (enabled with: systemctl enable bt-rebind.service)
[Unit]
Description=Rebind BCM Bluetooth after rootfs (firmware patch)
Before=bluetooth.service

[Service]
Type=oneshot
ExecStart=/bin/sh -c 'echo serial0-0 > /sys/bus/serial/drivers/hci_uart_bcm/unbind; sleep 1; echo serial0-0 > /sys/bus/serial/drivers/hci_uart_bcm/bind'

[Install]
WantedBy=multi-user.target
```

The patch download is slow (115200 baud, no `max-speed` in the BT node); wait ~40 s after a bind before reading `dmesg`, or a failure that has not happened yet will look like success.

### Build and deploy notes

- Build the DTB with `step28.sh` (compiles `exynos2100-t2s-firstlight-v28.dts`). `inner14.sh` is generated by the `stepNN.sh` scripts and is overwritten on each run; do not hand-edit it, and do not run an older `stepNN.sh` than the DTS you edited (a `step27.sh` run builds v27, which lacks the property).
- Check before flashing: `grep -a -c 'samsung,clkreq-on' t2s.dtb` → `1`, DTB/boot-image timestamps newer than the DTS edit. Output image name is still `boot-mainline27bt.img`. Flash as usual; `go.sh` untouched.
- After boot: `find /sys/firmware/devicetree/base -name 'samsung,clkreq-on'`. Do not use `find /proc/device-tree`; it is a symlink and plain `find` does not follow it.
- `pushroot.sh` may overwrite the rootfs firmware file (script not inspected). After any rootfs push, check `sha256sum '/lib/firmware/brcm/BCM4362A2.samsung,t2s.hcd'` still starts with `ecfcf698`, or re-copy the file with `scp`.
- `hciconfig` is not installed; use `bluetoothctl`, `btmgmt`, `btmon`.

### Optional follow-ups

- Put the `.hcd` in the initramfs at `/lib/firmware/brcm/` so the 0.7 s bind finds it and the rebind unit becomes unnecessary (`initramfs.list` format not yet inspected; back it up first).
- ~~Set a fixed BD address~~ **DONE 2026-10-16**, see "Fixed BD address" below. (The old derived placeholder was `43:75:B1:00:76:93`.)
- Optionally isolate `clkreq-on` from the 199.4 MHz clock change. Low priority since it works.
- DualSense follow-ups (stay-connected, `evtest`, reconnect, rumble/LED/battery): see the open list under "DualSense pairing".

### Fixed BD address — DONE (2026-10-16)

Controller now reports the phone's factory address: `bluetoothctl show` → `Controller 80:9F:F5:02:96:24 (public)`, `Powered: yes`. Verified after a boot of the rebuilt image: the early ~1 s bind still logs "Patch file not found" (expected, rootfs not mounted); after `bt-rebind.service` the patch loaded (`BCM4375B1 Palette SEMCO BT EPA E43 Ant0 [Baseline: 0176]`, `build 0176` at ~43.7 s) and the address stayed correct after patching.

- **Source of the address:** read-only from Android: `/mnt/vendor/efs/bluetooth/bt_addr` (`ro.bt.bdaddr_path`) = `80:9F:F5:02:96:24`, identical to `Address =` in `/data/misc/bluedroid/bt_config.conf`. `/efs/bluetooth` does not exist on this ROM. Nothing under `/efs` was written.
- **DTS** (`exynos2100-t2s-firstlight-v29.dts`, backup `*.dts.pre-bdaddr`): inside `usi@108400c0/serial@10840000/bluetooth { compatible = "brcm,bcm4345c5"; ... }`, added `local-bd-address = [ 24 96 02 f5 9f 80 ];` (reversed byte order), right after `compatible`, before any subnodes. Present in the running DT at `/sys/firmware/devicetree/base/usi@108400c0/serial@10840000/bluetooth/local-bd-address`.
- **Kernel patch** (`linux/drivers/bluetooth/hci_bcm.c`, backup `hci_bcm.c.pre-bdaddr`), in `bcm_setup()` (~line 646): the conditional `if (hci_test_quirk(hu->hdev, HCI_QUIRK_INVALID_BDADDR)) hci_set_quirk(..., HCI_QUIRK_USE_BDADDR_PROPERTY);` was replaced by an unconditional `hci_set_quirk(hu->hdev, HCI_QUIRK_USE_BDADDR_PROPERTY);` with a `t2s:` comment. This tree uses `hci_test_quirk()`/`hci_set_quirk()`, not `test_bit()`/`set_bit()`. If no `local-bd-address` property exists the core does nothing, so the patch is harmless without it. **Not isolated:** the DTS property and the quirk change were booted together, so it is not known whether the property alone would have worked.
- **Build:** `./step29.sh` (DTS v29; do not run an older `stepNN.sh`). Checked before flashing: `grep -a -c 'local-bd-address' t2s.dtb` → `1`; DTS edit 00:05:57, `t2s.dtb` 00:07:11, `boot-mainline27bt.img` 00:07:13 (image newer than both edits).
- **Consequences:** the phone's Android identity and this Linux install now share one BD address; do not run both at once with stale pairings. Pairings made against the old placeholder address must be removed and re-paired. The DualSense was re-paired on 2026-10-17 (see "DualSense pairing" below); a stale old-address bond turned out **not** to be the cause of its disconnects.

### DualSense pairing: disconnect after pairing was a missing kernel HIDP, FIXED (2026-10-17) — measured + inference

**Symptom [B].** The DualSense (`88:03:4C:9E:BA:1F`, class `0x2508`, modalias `usb:v054Cp0CE6d0100`) paired and then disconnected by itself; a plain `connect` afterwards failed. A fresh `bluetoothctl remove` + re-pair behaved the same, so a stale bond from the old BD address (see "Fixed BD address") was **not** the cause.

**What btmon showed [B].** SSP pairing succeeded (`Simple Pairing Complete: Success`, link key stored, `Encryption: Enabled with E0`) at about 21.4 s into the capture. At 29.19 s the controller sent `Disconnect Complete`, `Reason: Remote User Terminated Connection (0x13)` (bluetoothctl showed `disconnected with reason 3`, `org.bluez.Reason.Remote`). Then `connect` failed with `status 0x04 Connect Failed` and `br-connection-create-socket` (the pad had already left pairing mode).

**What bluetoothd logged [B].** `profiles/input/device.c: Can't open HIDP control socket`, `encrypt_notify() ioctl_connadd(): Protocol not supported (93)`, and `RFCOMM server failed ... socket(STREAM, RFCOMM): Protocol not supported (93)` for six OBEX/PBAP-type profiles. `ls /sys/bus/hid/drivers/` showed only `hid-generic` (no `hid-playstation`).

**Cause [I, strongly supported by the fix below].** The kernel (built from `tinyconfig` + the `t2s*.fragment` files) had no `CONFIG_BT_HIDP`. Classic Bluetooth HID needs HIDP to turn the L2CAP HID channels into an input device; without it bluez accepted the link, could not create the device, and the DualSense hung up after about 8 s. `CONFIG_BT_RFCOMM` was missing for the same reason (the RFCOMM errors). `CONFIG_HID_PLAYSTATION` was missing too, so even with HIDP the pad would only have been a generic HID device. The `.config` was not grepped at the time; this is read from the bluez errors and confirmed by the result after the rebuild.

**Harmless noise [B].** `modprobe uhid` prints `could not insert 'uhid': Function not implemented` because this kernel has no module support; `/dev/uhid` exists (UHID is built in), so bluez has what it needs.

**Fix.** New fragment `~/s21/t2s-bthid.fragment`:

```
CONFIG_BT_HIDP=y
CONFIG_BT_RFCOMM=y
CONFIG_NEW_LEDS=y
CONFIG_LEDS_CLASS=y
CONFIG_LEDS_CLASS_MULTICOLOR=y
CONFIG_POWER_SUPPLY=y
CONFIG_INPUT_FF_MEMLESS=y
CONFIG_HID_PLAYSTATION=y
CONFIG_JOYSTICK_XPAD=n
```

Built with `step39.sh`, which was created as a copy of `step38.sh` with `OUT=boot-mainline39bt.img`, `t2s-bthid.fragment` added to the file-check list, and one extra `merge_config.sh -m .config ../t2s-bthid.fragment` line after the last existing merge. The image name and the exact `.config` lines were not read back from the phone's output, so confirm with `grep -E 'BT_HIDP|BT_RFCOMM|HID_PLAYSTATION' linux/.config` on the PC. **`step38.sh` is the USB host-mode experiment (not otherwise recorded in these notes yet): it adds `t2s-usbhost.fragment` and the `dr_mode = "host"` edit to the v31 DTS (backup `*.dts.pre-usbhost`), so the `step39` image inherits the USB host-mode build.** The USB gadget link (`usb0`) should therefore not be relied on for SSH with this image; use Wi-Fi.

**Result after the rebuild [B].** `bluetoothctl trust` then `connect`: `Connection successful`, `ServicesResolved: yes`. `ls /sys/bus/hid/drivers/` now shows `hid-generic` and `playstation`. `/proc/bus/input/devices` lists three new devices under `.../bluetooth/hci0/hci0:11/0005:054C:0CE6.0001/`: `DualSense Wireless Controller` (event5), `... Motion Sensors` (event6) and `... Touchpad` (event7), all with `Uniq=88:03:4c:9e:ba:1f`.

**Gotchas learned.**
- Run `bluetoothctl trust <MAC>` as its own command after pairing. In a piped `bluetoothctl` script the `trust` line got swallowed by bluez's "authorize service 00001124 (yes/no)" prompt, so the device stayed `Trusted: no`; piped scripts also produce garbled output and `Access denied` / `unknown device` log lines.
- `timeout 25 bluetoothctl scan on | grep ...` prints nothing (output is lost when `timeout` kills it). Use `( echo scan on; sleep 30; echo devices; echo scan off ) | bluetoothctl`.
- The DualSense must be in pairing mode (hold **PS + Create** until the light bar blinks fast) during `pair`; the window is about a minute.
- Check `bluetoothctl info <MAC>`: `Paired: yes`, `Bonded: yes`, `Trusted: yes` before testing reconnects.

**Not measured / open [?].** Whether the connection stays up over time (the check was taken seconds after `connect`); that buttons and sticks actually generate events (`evtest /dev/input/event5` not run); reconnect by pressing the PS button after power-cycling the pad, and after a phone reboot (needs `Trusted: yes` and the bond to persist in `/var/lib/bluetooth`); rumble, light bar and battery reporting through `hid-playstation`; whether labwc/libinput picks the pad up (it is a gamepad, so most Wayland clients need SDL/evdev, not libinput); BT + Wi-Fi coexistence while streaming; an A2DP audio sink.

### Parked leads — not needed for the fix

- Baud divisor / "57.6 kbaud sweep" observations, a `fixed-factor-clock` (997/1000), and halving the UART clock were all hypotheses; none were applied. The earlier `b.py` sweep never ran (missing `/proc/tty/driver/samsung_serial`), so its results are invalid. Do not halve the baud clock.
- GPIO/power enables: the `shutdown` (`gpm8-0`) and `device-wakeup` (`gpp14-0`) levels were never read correctly (debugfs lists by consumer label); `pcie,wlan-gpio = <0x76 0x02 0x01>` in `live.dts` was never resolved. BT works without touching either.
- Vendor power-up order (`bt_wake` before `bt_en`, then 100 ms, in `bcm43xx.c`) differs from `hci_bcm`; not required for the fix.
- Both the USI node and UART node use the same `&clk_uart1` in the target DTS, while the vendor UART node has two clock IDs (`0x73e`/`0x752`); never resolved. Vendor sources to read if this resurfaces: `kernel/drivers/soc/samsung/usi_v2.c` and `kernel/drivers/tty/serial/exynos_tty.c` (earlier greps of `samsung*.c` hit the wrong files).
- An unsafe `/dev/mem` probe of the USI/DRCG range has previously caused SIGBUS/kernel panic; the `0xc0`–`0xdc` USI registers were never read and are not needed now.

---

## 9. PCIe Wi-Fi (Exynos 2100 PCIe ch0, BCM4375 family) — IN PROGRESS (2026-10-15)

Legend: **[V]** = read from vendor 4.19 source/DT or `live.dts` (confirmed as vendor behaviour); **[B]** = measured on hardware on our kernel (boot of 2026-10-15); **[I]** = inferred; **[?]** = unknown / must be measured. Sections 9.1-9.7 are the original pre-boot analysis and are kept as written; **9.6 is annotated with what the boot resolved, and 9.8-9.9 are the boot results and the DMA work.**

### 9.1 State of the tree (checked 2026-10-15)

- Nothing from the interrupted earlier session existed on disk: no `pcie-t2s-wifi.c`, no v29 DTS, no `step29.sh`. Current DTS is **v28** (has the `wl_reg_on` gpio-hog on `gpp12-2`, no PCIe node, but the `PCIE_GEN2`/`PCIE_GEN4` S2MPU subsystem names exist in the `s2mpu-subsys` node).
- `linux/` is **7.3.0-rc5** (matches the upstream tag used for the API check). `linux/.config` had `# CONFIG_PCI is not set` and `# CONFIG_CFG80211 is not set`: PCI and Wi-Fi are not built at all yet.
- `linux/drivers/pci/controller/dwc/` only has mainline `pci-exynos.c` (Exynos5433 style; wrong SoC). The vendor driver lives in `kernel/drivers/pci/controller/dwc/` (`pcie-exynos-host-v0.c` 3997 lines, `pcie-exynos2100-v0-cal.c` 289 lines, `pcie-exynos-common.h`, `pcie-exynos-host-v0.h`) and uses the old 4.19 `pcie_port` API, so it is a **sequence reference only**, not portable as-is. `phy-exynos-pcie.c` in the vendor tree is the old 5440 PHY, unrelated to ch0.
- Build mechanism: `stepNN.sh` merges `t2s*.fragment` files with `merge_config.sh` inside `linux/`, then `olddefconfig`; output image name stays `boot-mainline27bt.img`; `go.sh` untouched.

### 9.2 Hardware facts

**[V] Wi-Fi is PCIe channel 0** (`pcie@113B0000`, vendor compatible `samsung,exynos-pcie`; ch1 `pcie@11320000` is another port, not Wi-Fi). It is `status = "okay"` in `live.dts` (lines ~12832-12871) and `ep-device-name = "WIFI"`, `ep-device-type = <1>` (= `EP_BCM_WIFI` in the vendor driver), `ep-ver = 0x4375`, `ip-ver = 0x984000`.

| Item | Value | Source |
|---|---|---|
| ELBI | `0x113b0000` (+0x1000) | [V] DT `reg` |
| PHY | `0x113e0000` (+0x1000) | [V] |
| SYSREG | `0x11021044` (+0x10); `+0xC` = PHY control = `0x11021050`; bit12 = `PCS_LANE0_ENABLE` | [V] |
| DBI | `0x113f0000` (+0x1000), iATU in **viewport** mode (regs at `0x900`) | [V] |
| PCS | `0x113d0000` (+0x1fc) | [V] |
| config window | `0x20ffe000` (+0x2000) | [V] |
| IA (not used yet) | `0x11390000` | [V] |
| outbound mem | CPU `0x20000000` size `0xff0000`, PCI addr same | [V] `ranges` |
| NCLK-off ctrl | `0x11021064`, vendor clears **bit 1** at every poweron (`exynos_gen4_nclkoff`) | [V] |
| Interrupt | one shared SPI **357** (`0x165`), level high; INTx only, `use-msi = "false"`, `interrupt-map-mask = 0` (all INTx -> same SPI) | [V] |
| Lanes / speed | 1 lane, `max-link-speed = <1>` (Gen1) in DT; PHY tables are "Gen2 26 MHz" | [V] |
| PERST# | `gpf0-1`, pinctrl func 1 (output). DT flag `1` = active-low. Vendor sets it **physically high to release** reset (`gpio_set_value(perst,1)` "set #PERST high") | [V]; polarity reading [I] |
| CLKREQ | `gpf0-0`, pinctrl func 2, pud 3, drv 3, con-pdn 3, pud-pdn 3 | [V] |
| WL_REG_ON | `gpp12-2` (`cfg_wlanen`, func 1 output); vendor `pcie,wlan-gpio = <gpp12 2 1>`; the vendor driver drives it **low at probe**, the bcmdhd/wifi driver raises it | [V] |
| WLAN host-wake | `gpa0-7`, func 0xf, pud 1 (`wlan_host_wake`) | [V] |
| PMU PHY isolation | PMU `0x71c` (`pmu-offset`) bit0 = 1 releases isolation (`PCIE_PHY_CONTROL_MASK`) | [V] |
| TCXO_FAR | PMU **`0x3e10` bit 3** (`0x15863e10` in the vendor debug print). Same bit the UFS vendor/custom driver sets (`phy-tcxo-con offset 0x3e10 mask 0x8`); vendor `hsi_tcxo_far_control(owner,on)` is an owner-bit refcount in `ufs-exynos.c`, PCIe is owner 1 | [V]; our `ufs-e2100-drv.c` sets it at probe and never clears it [V from notes/grep] |
| Clocks | DT lists six CMU clock IDs `0x41f..0x424`, but **`pcie-clk-num = 0` and `phy-clk-num = 0`**, so the vendor driver enables **no clocks** for ch0 at all | [V]; whether the gates are default-on in our boot state is **[?]** (if ELBI/DBI reads hang/SError, this is the first suspect) |
| DMA | 36-bit DMA mask, `use-cache-coherency = false`, `use-sysmmu = false` (but vendor kernel builds `EXYNOS_PCIE_GEN2_IOMMU/S2MPU` dma-ops for BCM Wi-Fi: see 9.6) | [V] |
| ASPM/L1.2 | vendor enables WiFi L1.2 + IA (CDR-reset sequencer) after link-up | [V]; deliberately **not ported** |

**[I]** The endpoint is a Broadcom PCIe Wi-Fi chip of the BCM4375 family (`ep-ver 0x4375`; the S21+ BT chip is BCM4375B1). Exact PCI vendor/device ID is **[?]** until `lspci -nn` runs. Mainline `brcmfmac` has `BRCM_PCIE_43752_DEVICE_ID` / firmware `brcmfmac43752-pcie.*`; whether that matches this chip is **[?]**.

### 9.3 Vendor power-on / link sequence (what the new driver reproduces)

`exynos_pcie_poweron()` + `exynos_pcie_establish_link()` + `exynos2100_*_cal`:

1. TCXO_FAR on; NCLK-off bit1 clear (`0x11021064`); (no clocks, see above); pinctrl "active"; PMU `0x71c` bit0 = 1 (isolation bypass); TCXO_FAR on again.
2. `phy_all_pwrdn_clear`: SYSREG+0xC |= bit12; PCS `+0x100` &= ~bit6; PCS `+0x104` &= ~bit7; PHY `+0x80` = `0xC0`; PHY `+0x15C` = `0x7E`. Then force lane0 enable again, `udelay(100)`.
3. ELBI `0x274` = 0 then 3 (history buffer); ELBI `0x2bc` = `0x200000`, `0x2c0` = `0xffffffff`.
4. `establish_link`: PCS `+0xEC` bit3 = 1 (ignore rx elecidle while touching DBI); **`phy_config`** (SYSREG +0 |= bit1; SYSREG +0xC field edits; ELBI `0x288/0x290/0x294/0x28C` = 1, 10 us, = 0, 10 us, `0x288` = 1; common table 48 words at PHY +0x0, transceiver table 80 words at PHY +0xC0; PCS `+0xF8`=0x70, `+0x100`=0x87, `+0x104`=0x50, `+0xC` edit; 1 ms; ELBI `0x290/0x294/0x28C` = 1; 5 ms). Full tables are in `pcie-t2s-wifi.c` (copied verbatim from `pcie-exynos2100-v0-cal.c`).
5. ELBI `0x1D0` soft core reset: 0, 20 us, 1; ~2 ms; **PERST# high**; wait **18-20 ms** (20-22 ms only for `ep_ver 0x4389`).
6. ELBI `0xF4` |= bit0 | bit4; ELBI `0x1B8` = 2; ELBI `0x2C8` &= ~0xFFF (ip_ver >= 0x889500 branch); INTx pulse irq enable (`EN_PULSE` = bits 0,2,4,6; `0x34`, `0x38`, `0x10`, `0x14` = 0).
7. `dw_pcie_setup_rc()` + vendor RC tweaks (aux clk `0xB40` = `0x1A` (26 MHz), L1 substates `0xB44` = `0xEA`).
8. PCS `+0xEC` bit3 = 0 (enable elecidle), **ELBI `0x2C` = 1 (LTSSM enable)**, poll ELBI `0x74` & `0x1f` == **`0x11`** (L0) for up to 12000 x 10 us. Vendor retries the whole sequence up to 10 times (PERST low, LTSSM off) before giving up: **our draft does a single attempt**.
9. Link-up check in steady state accepts LTSSM `0x0d..0x15`; PHY PLL status is PHY `+0xBC` (lock = `0x3`, `CHK_PHY_PLL_LOCK`).

### 9.4 Draft driver — files and design decisions

Files (all in outputs / `~/s21` once copied): `pcie-t2s-wifi.c`, `t2s-v29.fragment`, `t2s-v29-pcie.dtsi.snippet`, `mk_v29.sh`.

- **[B] Update: the driver has now been built into the image and booted; the link comes up and the endpoint enumerates (9.8).** Original pre-boot note: cross-compiled to an object with `aarch64-linux-gnu-gcc` against a fresh `linux v7.3-rc5` tree (`tinyconfig` + PCI/OF/syscon/gpio/PCIE_T2S_WIFI), `W=1`, zero warnings. This proves it compiles, not that it works.** The DTS snippet was syntax-checked with `dtc` against stub labels only; it has not been built into the real v29 DTS.
- Uses DWC host ops `.init` (all power/PHY/PERST work), `.msi_init` (a stub that returns 0: with no MSI domain, `brcmfmac`'s `pci_enable_msi()` fails and it falls back to INTx; its return value is ignored in `pcie.c`); `dw_pcie_ops` `.link_up` (LTSSM == `0x11`) and `.start_link` (elecidle on, LTSSM enable, 120 ms poll, logs LTSSM + PHY PLL on failure). `bridge->map_irq` is overridden to return the single SPI (so the DT needs **no** `interrupt-map`, avoiding GIC `#address-cells` uncertainty).
- A shared-SPI handler acks ELBI `PULSE/LEVEL/SPECIAL` and logs link-down; the endpoint driver's own IRQ handler runs on the same shared line.
- WL_REG_ON is **not** touched by the driver: the v28 gpio-hog keeps it high from early boot (needed for BT). PERST is `perst-gpios = <&gpf0 1 GPIO_ACTIVE_LOW>` with the driver requesting it asserted, releasing after PHY setup.
- `sysreg` (`0x11021044`) and `nclk` (`0x11021064`) are mapped with plain `devm_ioremap` (no region request) because they sit inside the HSI1 sysreg syscon window already used elsewhere.
- Kconfig fragment: PCI + `PCIE_T2S_WIFI` + CFG80211 + BRCMFMAC(+PCIE) built-in, `PCIEASPM/PCIEPORTBUS/PCIEAER` off. Not yet confirmed that `olddefconfig` keeps every line (step script prints missing ones).
- `mk_v29.sh` (run from `~/s21`): copies v28 DTS to v29 + appends the snippet; copies the driver into `linux/drivers/pci/controller/dwc/` and adds Makefile/Kconfig lines (idempotent); derives `step29.sh` from `step28.sh` via `sed` (`firstlight-v28`->`v29`, adds `t2s-v29.fragment` to the required-file list and the `merge_config.sh` line). Check its three sanity counts before running `step29.sh`. It does not touch `go.sh`.

### 9.5 Test plan once booted (collect, in this order)

1. Before flashing: `grep -a -c 'exynos2100-pcie-wifi' t2s.dtb` -> 1; `grep -E 'PCIE_T2S_WIFI|CONFIG_BRCMFMAC|CONFIG_CFG80211' linux/.config`.
2. After boot: `dmesg | grep -iE 'pcie|t2s-pcie|brcm|dwc|link|PHY PLL'`. Success markers: `init done: PHY PLL 0x3 ...`, `link up (L0)`, a PCI host bridge line. Failure marker to read first: `link not up: LTSSM 0x.. PHY PLL 0x..`.
3. `ls /sys/bus/pci/devices; lspci -nn` (or read `/sys/bus/pci/devices/*/vendor,device`) to learn the real chip ID.
4. `cat /proc/interrupts | grep -i pcie` and check the SPI 357 count.
5. Only then firmware: put the matching `brcmfmac*-pcie.bin/.txt/.clm_blob` under `/lib/firmware/brcm/` in the rootfs. Like BT, the driver is built in and probes before the rootfs exists, so a firmware miss at ~1 s is expected; re-trigger with `echo 1 > /sys/bus/pci/rescan` or unbind/bind the PCI device after the rootfs is up. Firmware source for this chip on the phone (`/vendor/firmware`, `/vendor/etc/wifi`) is **[?]**.

### 9.6 Open risks / unknowns (do not guess; measure)

- **[B] RESOLVED - clock gates were fine**: no hang/SError on ELBI/DBI access with `pcie-clk-num = 0`. (Original note:) vendor enables no PCIe clocks (`pcie-clk-num = 0`), but our boot may differ. If the first ELBI/DBI access hangs or SErrors, instrument with prints before each register block and compare against the CMU gate state.
- **[B] RESOLVED - polarity is correct** (`GPIO_ACTIVE_LOW` as written; link trained first try). Original note: PERST polarity was inferred from vendor comments ("set #PERST high"), not measured. If link never trains but PHY PLL locks, try inverting the `GPIO_ACTIVE_LOW` flag first.
- **[B] Not needed so far**: the single attempt trained first time (L0 after 60 us). Original note: vendor retries up to 10x with a full PHY re-init; add a retry loop if the first try fails intermittently.
- **[B] RESOLVED 2026-10-15 (see 9.9/9.10): the blocker was the PCIe-side S2MPU; fixed.** Original note: DMA path: the vendor kernel swaps in special DMA ops for the BCM Wi-Fi endpoint (`exynos_pcie_gen2_dma_ops`, S2MPU/SysMMU, subsystem `PCIE_GEN2` index 7 in the v27 `s2mpu-subsys` list). Enumeration and BAR access should work without it; real Wi-Fi data (ring buffers in host RAM) may fault until PCIe-side S2MPU/DMA access is understood. Not investigated yet.
- **[?] BT interaction**: `WL_REG_ON` is a shared combo-chip power enable; do not toggle it from the PCIe driver or Bluetooth will lose its firmware. The vendor power-cycles it, we deliberately do not.
- **Skipped on purpose**: L1.2/ASPM, IA sequencer (`use-ia = true` in vendor), MSI, link-down recovery work, runtime PM, system suspend, pm-qos, `exynos_pcie_phy_otp_config` (OTP tune bits, `CONFIG_EXYNOS_OTP`).

### 9.7 Commands used to gather these facts (re-runnable, read-only)

`pcie_state.txt`, `pcie_state2.txt` and `pcie_state3.txt` came from `grep`/`sed` blocks over `~/s21/kernel/drivers/pci/controller/dwc/`, `kernel/arch/arm64/boot/dts/exynos/exynos2100.dts`, `kernel/arch/arm64/boot/dts/samsung/t2s/t2s_eur_openx_w01_r22.dts`, `live.dts` and `linux/drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c`. Note `live.dtb` is a 0-byte file; use `live.dts`. `dtc` is at `/usr/bin/dtc` on the PC.

### 9.8 Boot results (2026-10-15, v29 image, measured)

All **[B]** unless noted. Flow: `./step29.sh` (writes `boot-mainline27bt.img`) then `./go2.sh` (default `IMG`; flash + reboot + USB NIC `10.21.0.1/24` + NAT + pacman).

**Host driver / link**
- `t2s-pcie-wifi 113b0000.pcie: init done: PHY PLL 0xe7 sysreg ctl 0x1d04 ELBI link 0x9b5a00` (note: PLL status reads `0xe7`, not the `0x3` expected in 9.3 - link still trains; do not treat `!= 0x3` as failure), `iATU: unroll F, 3 ob, 5 ib, align 4K, limit 4G`, `link up (L0) after 60 us`, `PCIe Gen.1 x1 link up`.
- Root port `00:00.0` = `144d:a598`, class 0x0604, ASPM disabled. Endpoint `01:00.0` = **`14e4:4475`**, subsystem `14e4:4375`, rev 05, class 0x0280. BAR0 = 64 KiB @ `0x20400000`, BAR2 = 4 MiB @ `0x20000000` (resizable-BAR cap, current 8 MiB, supports 1/2/4 MiB). Endpoint LnkCap 5 GT/s, running 2.5 GT/s (root port capped at Gen1). MSI cap present (not used: stub), MSI-X 64 vectors, AER, L1 PM substates, PTM cap.
- INTx works: endpoint `irq` = 27 (valid after enable), `/proc/interrupts` line `27 ... GICv3 389 Level t2s-pcie` (GIC 389 = SPI 357 + 32). `bridge->map_irq` override is sufficient; no `interrupt-map` needed.
- MMIO through BAR0 works (no hang). First BAR0 dword was `0x00018216` (BAR0 window not pointing at chipcommon yet; brcmfmac sets the window itself).

**brcmfmac patches needed (all applied to `linux/`, idempotent script was run once)**
- The chip reports chip ID **`0x4375`** (hex), rev 5 (`BCM4375/5`), i.e. a BCM4375 B1 - **not** upstream's decimal `43751`/`43752`. Upstream knows only `0x449d` (43752) as a PCI ID, so nothing bound.
- `include/brcm_hw_ids.h`: `BRCM_CC_4375_CHIP_ID 0x4375`, `BRCM_PCIE_4375_DEVICE_ID 0x4475`.
- `brcmfmac/chip.c`: `case BRCM_CC_4375_CHIP_ID:` added next to `BRCM_CC_43751_CHIP_ID` in `brcmf_chip_tcm_rambase()` (returns `0x170000`, **confirmed correct**: firmware executes) and in the save-restore check.
- `brcmfmac/pcie.c`: `BRCMF_FW_ENTRY(BRCM_CC_4375_CHIP_ID, 0xFFFFFFFF, 43752)` and `BRCMF_PCIE_DEVICE(BRCM_PCIE_4375_DEVICE_ID, WCC_SEED)`.
- `grep` count for the new symbols is 8 (not 7: `BRCM_PCIE_4375` also prefix-matches nothing extra but the CC and PCIE lines total 8 in this tree). Quick test without rebuilding was `echo "14e4 4475 ffffffff ffffffff 028000 ffff00 3" > /sys/bus/pci/drivers/brcmfmac/new_id` (driver_data 3 = `WCC_SEED`).

**Firmware (from the phone, `/vendor/firmware`)**
- `bcmdhd_sta.bin_b1` (1297036 B), `bcmdhd_clm.blob` (29028 B), `nvram.txt_1rh_es43_b1` (14228 B), `nvram.txt_CS01_semco_b1` (13634 B); also `bcmdhd_mfg.bin_b1`, `bcmdhd_mon.bin_b1`. BT patches in the same dir: `bcm4375B1_{murata,semco,semco_sem}.hcd` (the BT fix uses `semco_sem`). `/vendor/etc/wifi` has only wpa_supplicant confs and `indoorchannel.info`.
- Pull on the PC with `adb exec-out su -c "cat /vendor/firmware/<f>" > <f>` (plain `adb shell` corrupts binaries). Files are in `~/s21/fw/`.
- Installed in the rootfs as `/lib/firmware/brcm/brcmfmac43752-pcie.samsung,t2s.bin` (= `bcmdhd_sta.bin_b1`), `.txt` (= `nvram.txt_1rh_es43_b1`), `.clm_blob` (= `bcmdhd_clm.blob`). **[?] Which NVRAM is right (`1rh_es43` vs `CS01_semco`) is NOT established**: Android's dhd log (`fw_path/nv_path`) was not collected. It persists in `rootfs.img`.
- Firmware banner: `RTE (SDIO-PCIE-MSGBUF) 18.41.117 (B1 Network/rsdb) on BCM4375 r5 @ 37.4/160.0/400.0MHz`; wl0 = 5 GHz radio, wl1 = 2.4 GHz radio; ThreadX v5.6 initialises. Samsung's bcmdhd build runs under brcmfmac's msgbuf code up to ring setup.
- **Boot-time probe always fails** (`Direct firmware load ... failed with error -2` at ~0.38 s): the driver is built in and probes before the rootfs is mounted. Re-trigger after the rootfs is up: `echo 1 > /sys/bus/pci/devices/0000:01:00.0/remove; sleep 1; echo 1 > /sys/bus/pci/rescan; sleep 10`. Permanent fix later: `CONFIG_EXTRA_FIRMWARE` or a systemd unit (like `bt-rebind.service`).

**DMA - first failure (fixed)**
- `brcmf_pcie_init_ringbuffers: Allocating ring buffers failed`. Cause: `# CONFIG_ZONE_DMA32 is not set` (and `ZONE_DMA`) in `linux/.config`; endpoint DMA mask is the 32-bit default (`dma_mask_bits` 32; our host driver only sets 36-bit on the bridge device); `/proc/zoneinfo` had only Normal/Movable; RAM is `0x80000000`-`0xe57fffff`. Fix: `CONFIG_ZONE_DMA=y`, `CONFIG_ZONE_DMA32=y` in `t2s-v29.fragment` (merged on the `merge_config.sh` line with `t2s-bt.fragment`). Verified after boot: zones `DMA`, `DMA32`, `Normal`, `Movable`.

**DMA - second failure (RESOLVED, see 9.9/9.10)**
- With rings allocated the firmware runs ~60 ms then logs `H2D DMA data transfer error !!!` (`tx_status1:0x300025c0, rx_status1:0x500021b0`), `THREADX TRAP` (`dfsr 80d, dfar 0`), `brcmf_fw_crashed: Firmware has halted or crashed`. No `wlan0`.
- Unexplained (probably unrelated/stale): device AER log `Uncorrectible error 0x8000`, TLP header `0x40008001 0x0000000f 0x20400c34 0x0` (an address inside the endpoint's own BAR0), identical at 4 ms and 293 ms; `nvram_init: called again without calling nvram_exit()` (harmless so far).
- Cause (strong inference **[I]**, from vendor code, **[V]**): PCIe-side S2MPU (`PCIE_GEN2`) blocks the device's reads of host RAM. The vendor driver installs `exynos_pcie_gen2_dma_ops` (`pcie-exynos-host-v0.c` ~lines 108-380): wraps `dma_direct_alloc/free/map_page/unmap_page/map_sg...` and on every mapping calls `exynos_pcie_set_dev_stage2_ap("PCIE_GEN2", dma_addr, size, ATTR_RW)`: 32 KiB granularity, refcount table `refer_table`, valid DRAM windows `0x80000000-0x100000000` and `0x880000000-0x1000000000`, which ends in `exynos_set_dev_stage2_ap(name, base, size, ap)` -> `exynos_hvc(HVC_FID_SET_S2MPU, subsys_idx, base, size, ap)` (vendor `kernel/drivers/soc/samsung/exynos-s2mpu.c:292`). `enum stage2_ap`: `ATTR_NO_ACCESS 0, ATTR_RO 1, ATTR_WO 2, ATTR_RW 3`. Bus address == physical address (plain `dma_direct`, `use-sysmmu = false`).
- Our `linux/drivers/soc/samsung/exynos-s2mpu.c` only had `exynos_request_fw_stage2_ap` and `exynos_verify_subsystem_fw`; it lacked `exynos_set_dev_stage2_ap`. The UFS driver makes no S2MPU call (only FMP/SMU SMCs and the reserved `ufs-dma@a8000000` region). UFS history (ITMON `BUS0_DP` DECERR) is the same class of failure.

### 9.9 In-progress fix: fixed S2MPU window + restricted-dma-pool (`patch_dma.py`)

Design: instead of porting per-mapping vendor DMA ops, open ONE fixed window for `PCIE_GEN2` at boot and force all DMA under the PCIe host bridge through a `restricted-dma-pool` inside it.
- DTS (`exynos2100-t2s-firstlight-v29.dts`; backup `*.pre-dma`): `reserved-memory` node `wifi_dma: wifi-dma@92400000 { compatible = "restricted-dma-pool"; reg = <...0x92400000 ... 0x1000000>; }` (16 MiB, chosen from the free System RAM gap `92200000-95ffffff` in `/proc/iomem`, below 4 GiB for the 32-bit endpoint mask; `reg` cell count copied from the `ufs_dma` node); `memory-region = <&wifi_dma>;` on `pcie@113b0000`; on the `s2mpu-subsys` node `t2s,open-subsys = "PCIE_GEN2";` and `t2s,open-region = /bits/ 64 <0x92400000 0x1000000>;`.
- `linux/drivers/soc/samsung/exynos-s2mpu.c` (backup `*.pre-dma`): `t2s_set_dev_stage2_ap()` (port of the vendor call, uses `exynos_hvc(HVC_FID_SET_S2MPU, idx, base, size, ap)` with local `T2S_S2MPU_ATTR_RW 0x3`) and `subsys_initcall(t2s_s2mpu_open_regions)` which opens the window in 32 KiB steps and logs `t2s-s2mpu: PCIE_GEN2 RW window 0x92400000..0x933fffff open` (or `open ... failed (0x...)`).
- `CONFIG_DMA_RESTRICTED_POOL=y` in `t2s-v29.fragment`; `step29.sh` line 99 config check list now includes `ZONE_DMA ZONE_DMA32 PCI BRCMFMAC_PCIE DMA_RESTRICTED_POOL`.
- Applied state: `grep` shows `wifi_dma` at DTS line 266, `t2s,open-*` at 2012-2013, `memory-region` at 2113; `t2s_s2mpu_open_regions` occurs 2x (definition + initcall).
- **Build status (resolved):** the first `step29.sh` run failed in dtc: `Error: ...v29.dts:273.3-24 Properties must precede subnodes`. `patch_dma.py` inserted the `wifi_dma` node right after `reserved-memory {`, ahead of that node's own properties. Fixed by moving the block to the end of `reserved-memory` (backup `*.dts.pre-fix`); rebuild then printed `wrote boot-mainline27bt.img`, `restricted-dma-pool` count 1 in `t2s.dtb`. **Filter build logs with `Error|FATAL|error:`; dtc errors start with a capital `Error:` and a colon.** A `liberror-perl` hit is just apt noise. Expected `t2s_s2mpu_open_regions` count is 2, not 3.
- **Success markers after boot**: `t2s-s2mpu: ... window open`; a restricted DMA pool line for `0x92400000`; after remove/rescan no `H2D DMA data transfer error`; `wlan0` appears; `iw dev wlan0 scan` returns APs (`iw` and `wpa_supplicant` are already installed in the rootfs). **All observed on 2026-10-15 (see 9.10).**
- **Risks [?]**: `HVC_FID_SET_S2MPU` numeric ID is taken from the vendor header (`HVC_FID_SET_S2MPU` already existed in our tree; the script only copies it if missing); the hypervisor may reject the window (size/alignment/index) - the failure code is logged; if the restricted pool bounce is not honoured for PCI endpoints, fall back to porting the vendor per-mapping ops. The NVRAM choice is still open. Using only a 32-bit mask on the endpoint means high-memory buffers bounce (7 MiB swiotlb).

### 9.10 Wi-Fi after the DMA fix: results, corrections and the 4-way handshake problem (2026-10-15 22:00-22:56, measured)

**Boot (DMA fix verified)**
- `OF: reserved mem: ... wifi-dma@92400000`; `software IO TLB: Reserved memory: created restricted DMA pool at 0x92400000, size 16 MiB`.
- `t2s-s2mpu: PCIE_GEN2 RW window 0x92400000..0x933fffff open` at 0.056 s: the hypervisor accepted `HVC_FID_SET_S2MPU` for all 16 MiB (512 x 32 KiB). (An earlier note said `0x935fffff`; that was an arithmetic error.)
- `assigned reserved memory node wifi-dma@92400000` for the host bridge, root port `00:00.0` and endpoint `01:00.0`/brcmfmac.
- After remove/rescan: no `H2D DMA data transfer error`, no AER; banner `BCM4375/5 wl0: Jul 19 2022 10:52:21 version 18.41.117 (B1 Network/rsdb) FWID 01-1b4772fd`; interface `wlan0` renamed `wlp1s0` (MAC `28:c2:1f:9a:cc:53`); IRQ 27 `t2s-pcie, brcmf_pcie_intr` counting. Harmless: `no txcap_blob available (err=-2)`, `WLC_SET_ROAM_TRIGGER error (-52)`, `brcmf_p2p_create_p2pdev: timeout` (use `p2p_disabled=1`).

**Scan works** (control/event ring RX over DMA proven): `ip link set wlp1s0 up; iw dev wlp1s0 scan` returns APs on 2.4 and 5 GHz (`Gigaclear_2B36` 5200 MHz -56 dBm, `SKYP5HPQ`, `TALKTALK47378A_EXT`, ...).

**Association works, 4-way handshake fails (reproducible)**
- wpa_supplicant 2.12 against `Gigaclear_2B36`, BSSID `80:69:1a:3f:2b:38` (5200 MHz) and `80:69:1a:3f:2b:37` (2.4 GHz, 2437 MHz): WPA2-PSK CCMP, no MFP. Every cycle: `NL80211_CMD_CONNECT status=0` -> `ASSOCIATED` -> ~3 s later `NL80211_CMD_DISCONNECT`, `reason 15 (4WAY_HANDSHAKE_TIMEOUT)` -> temp-disable after 2 failures. Never reaches `COMPLETED`, no DHCP.
- 2.4 GHz sometimes shows `ASSOC-REJECT bssid=00:00:00:00:00:00 status_code=16` instead. `cfg80211.c:6524` shows status 16 is `WLAN_STATUS_AUTH_TIMEOUT` synthesized by brcmfmac when the firmware reports a failed connect (no AP answered). Intermittent; the same BSS associated on the next run.
- Reproduced after a PCI remove/rescan (fresh firmware), so it is not wedged firmware state.
- **tcpdump on `wlp1s0` (`ether proto 0x888e`) during association: `0 packets captured`, and `ip -s link` RX/TX counters identical before/after.** wpa_supplicant never logs `RX EAPOL` / `RX message 1 of 4-Way Handshake`. Only `EAPOL: txStart` / `WPA: drop TX EAPOL in non-IEEE 802.1X mode (type=1 len=0)` appear. So the AP's message 1 never reaches the host (or the host never sees any data frame).
- Passphrase ruled out: `wpa_passphrase` PSK equals the config PSK (`8eb78e3c...`).

**Debug capture of one association window** (`CONFIG_BRCMDBG=y`, level `0x14940c`; 1920 dmesg lines, saved as `/tmp/brcm-dbg.txt` on the phone):
- `brcmf_fil_iovar_data_get ifidx=0, name=sup_wpa, len=4, err=-23`: **the firmware does not implement `sup_wpa`**. `brcmf_feat_attach Features: 0xc418f6, disable: 0x2000`: bit 13 (`FWSUP`) was already clear before the mask. So there is no firmware supplicant; the handshake is host-side (brcmfmac sets `wpa_auth` `0xc0` then `0x80` (WPA2-PSK), `wsec` `pval 4 gval 4` (AES), `auth` open system).
- Firmware console during association shows only `txpwr advertised by STA: min -9dbm max 21dbm`; nothing about EAPOL or the handshake.
- Firmware boot console: `SPLITRX_MODE: 4 tcmsegsize 0 d11rxoffset 0` (unverified lead, see below); `allocating a max of 511 rxcplid buffers`; `nvram_init: called again without calling nvram_exit()` (harmless so far); `device Uncorrectible error 0x8000` with TLP header log `0x40008001 0x0000000f 0x20400c34 0x0` (a host write into the endpoint's own BAR0+0xc34 during init; identical on every boot, treated as stale/unrelated).
- `assoc_info`/`assoc_req_ies`/`assoc_resp_ies` reads succeed (req len 208, resp len 306): the association itself is complete in the firmware.

**What was tried and what it showed**

| Test | Result |
|---|---|
| PSK vs passphrase | identical; not a password problem |
| Only one wpa_supplicant instance (stale instances caused "Match already configured" noise earlier) | same failure |
| 5 GHz BSS vs 2.4 GHz BSS pinned | same `reason 15` on both (2.4 GHz also occasionally `status 16`) |
| PCI remove/rescan before connect (fresh firmware) | same failure |
| `brcmfmac.feature_disable=0x2000` as source default (`common.c:49`) | no effect: FWSUP was never enabled (`sup_wpa` err -23) |
| NVRAM `nvram.txt_CS01_semco_b1` instead of `1rh_es43_b1` | identical result, 0 EAPOL packets |
| tcpdump EAPOL + `ip -s link` counters | 0 packets, counters unchanged |
| Second device/hotspot/open network | not possible (only phone; the Steam Deck `tom-jupiter` is the only internet path) |

**Corrections to earlier statements in this session (do not rely on them)**
- "The firmware supplicant performs the handshake" was wrong. `WPA: Set PMK based on external data` is printed by wpa_supplicant for any PSK network and says nothing about offload. `nl80211: Key management set PSK` appears in the connect request regardless; wpa_supplicant's `flags=0x380cfac4` was identical with and without `feature_disable`.
- `feature_disable=0x2000` is a harmless no-op; the `common.c` edit can be reverted (`common.c.pre-fwsup` is the backup).
- Earlier text claiming an AP/band quirk is unlikely: both bands fail the same way, so it is not band specific.

**Current hypotheses (unverified)**
1. **Split RX not handled**: the firmware runs in `SPLITRX_MODE: 4` (separate header/data RX buffers, `d11rxoffset 0`). If upstream brcmfmac msgbuf does not implement it, data frames (including EAPOL) could be dropped or never posted while control/event messages, which use the control ring, work. Need to read `pcie.c`/`msgbuf.c` for any split-RX handling, grep the NVRAM files for `split`/`rxoffset`, and find what selects mode 4.
2. **Data RX complete ring / rxpost buffers not delivering** (DMA via restricted pool works for the control ring; data path untested).
3. **Uplink/TX problem** (AP never hears message 2): less consistent with successful auth/assoc, and a different NVRAM changed nothing.

**Next steps**
- On the PC: `grep -niE 'split|d11rxoff|rxoffset|rx_?offset' pcie.c msgbuf.c core.c bus.h proto.h` in the brcmfmac dir; `grep -inE 'split|rxoffset' ~/s21/fw/nvram.txt_*`.
- On the phone, from `/tmp/brcm-dbg.txt` (survives until reboot): `grep -nE 'msgbuf|rxbuf|rxpost|rx_|flowring|ring|ifidx' /tmp/brcm-dbg.txt | grep -v brcmf_fil_ | head -60` and `sed -n '1422,1693p' /tmp/brcm-dbg.txt | grep -vE 'brcmf_fil_iovar|brcmf_fil_bsscfg' | cut -c1-170` (the window between association and the first deauth). Look for RX-complete entries and any dropped/unknown ifidx frames.
- If split RX is the cause, find how Samsung's DHD config selects it (firmware default vs a host flag in the shared-area `flags`) and either handle it in `pcie.c` or force mode 0 via the host-written `PCIE_SHARED` flags / NVRAM if the firmware allows it.
- Then: early firmware availability (`wifi-rescan.service` modelled on `bt-rebind.service`, or `CONFIG_EXTRA_FIRMWARE`), NVRAM choice (`1rh_es43` vs `CS01_semco`, still unestablished), BT coexistence recheck (shared `WL_REG_ON`), regdomain is `00` (`iw reg set GB`), remove the `bssid=` pin from `/etc/wpa_supplicant.conf`, and restore the original NVRAM if still swapped (`cp /root/nvram.1rh_es43.bak '/lib/firmware/brcm/brcmfmac43752-pcie.samsung,t2s.txt'`).

**State of edits and tools after this session**
- Kernel/source: `common.c` line 49 `static int brcmf_feature_disable = 0x2000;` (no-op, revert later); `CONFIG_BRCMDBG=y` appended to `t2s-v29.fragment` (debug build currently running); `patch_dma.py` edits applied; running build `#189` (2026-10-15 21:38 UTC) or later.
- Runtime debug knob: `echo 0x14940c > /sys/module/brcmfmac/parameters/debug` (perm 0600, works on the built-in driver). Bits from `debug.h`: `TRACE 0x2 INFO 0x4 DATA 0x8 CTL 0x10 HDRS 0x40 BYTES 0x80 INTR 0x100 EVENT 0x400 FIL 0x1000 SCAN 0x4000 CONN 0x8000 MSGBUF 0x40000 PCIE 0x80000 FWCON 0x100000`. Set it before a PCI remove/rescan so probe is logged; set back to `0` afterwards (very noisy).
- Phone: `tcpdump` installed with `pacman`; `/etc/wpa_supplicant.conf` has the network block with a pinned `bssid=` (currently the 2.4 GHz BSS `80:69:1a:3f:2b:37`) and the Wi-Fi password in plain text in a comment (`#psk=`); the password was pasted in chat, so rotate it if that matters. `systemd-networkd` is active (not involved so far; stop it for clean tests). Debugging recipe: `pkill wpa_supplicant`, PCI remove/rescan, `ip link set wlp1s0 up`, `wpa_supplicant -dd -i wlp1s0 -c /etc/wpa_supplicant.conf -C /run/wpa_supplicant | grep -E 'State:|reason|RX EAPOL|4-Way'`.
- Tool note: `iw phy phy<N> info` lists extended features; after the rescan the phy index increments (`phy1`, `phy2`, ...).

**Build/workflow gotchas hit on 2026-10-15**
- `ar: fs/nullfs.o: No such file or directory` in `fs/built-in.a`: stale `linux/fs/.nullfs.o.cmd`; fixed with `rm -f linux/fs/.nullfs.o.cmd linux/fs/nullfs.o linux/fs/built-in.a linux/fs/.built-in.a.cmd` and rebuilding.
- `linux/include/soc/samsung/exynos-hvc.h` is root-owned (build container); do not edit headers under `linux/include/soc/samsung/` from the host without `chown`. `patch_dma.py` therefore avoids header edits and checks writability first.
- Plain `dtc` cannot parse the DTS (`#include` on line ~120); only `step29.sh`'s preprocessed build is a valid DTS check.
- `step29.sh` ends with a stale line `./pushroot.sh (needs ArchLinuxARM-aarch64-latest.tar.gz)`: ignore; `go2.sh` boots the rootfs itself. `go2.sh` installs `python gcc make fastfetch` only: `pacman -S pciutils iw wpa_supplicant` are installed by hand.
- Safe diagnostic block for the phone (no `link`/`firmware` in the grep: they match systemd noise): `dmesg | grep -iE 'brcmf|aer|0000:01:00|t2s-s2mpu|restricted' | grep -viE 'systemd|udev|slsi|Bluetooth|abox|pci 0000'`.

### 9.11 Wi-Fi WORKING end-to-end: `host_cap` fix and network validation (2026-10-15 23:18-23:37)

**Status:** Wi-Fi now works beyond association. WPA2 completes, DHCP assigns an IPv4 address, and traffic reaches the internet. User also reports reboot/reconnect already work; GNOME’s Wi-Fi panel shows `Gigaclear_2B36` as Connected.

- **Hardware:** Samsung Galaxy S21+ SM-G996B / Exynos 2100; BCM4375-family PCIe endpoint `14e4:4475`, PCIe ch0, link Gen1 x1.
- **DMA:** 16 MiB `restricted-dma-pool` at `0x92400000..0x933fffff` plus a `PCIE_GEN2` S2MPU RW window. This got firmware DMA working but did not by itself enable normal data traffic.
- **Root cause:** upstream brcmfmac did not write `host_cap` into the firmware shared area. Samsung’s DHD-style firmware could respond to control/IOCTL operations and scan/associate, but its data path remained closed. Vendor reference: `bcmdhd_101_16/dhd_msgbuf.c`, `dhd_set_host_cap()` (noted at line ~3313), using `HOST_API_VERSION`.
- **Fix:** `linux/drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c` writes shared-area offset **84** (`host_cap`) after parsing shared info. Value is `0x00801407`, read back identically. Notes report firmware flags `0x30040007`, flags2 `0x40801001`; composed value was `7 | 0x1000 (DS_NO_OOB_DW) | 0x00800000 (UR_FW_NO_TRAP) | 0x400 (HOSTRDY, only if shared flags has HOSTRDY_DB1)`. Which bits are essential has **not** been isolated. Do not remove any bits until backed by a controlled test. Backup reportedly: `pcie.c.pre-hostcap`.
- **Handshake proof:** debug log showed `RX_CMPLT`, `TX_STATUS`, `FLOW_RING_CREATE_CMPLT`; EAPOL message 1 and 3 received, message 2 sent; state advanced `4WAY_HANDSHAKE -> GROUP_HANDSHAKE -> COMPLETED`, using CCMP/CCMP. This supersedes the earlier “zero EAPOL / firmware not posting data” diagnosis.
- **Network proof:** `wpa_state=COMPLETED`; connected BSSID `80:69:1a:3f:2b:37`, SSID `Gigaclear_2B36`, 2.4 GHz channel 6 (2437 MHz), signal around -59 dBm. `dhcpcd` produced `192.168.1.65/24`; default Wi-Fi route via `192.168.1.1` (metric 3004) while `usb0` default route via `10.21.0.1` remains. `ping -c 3 -W 2 -I wlp1s0 1.1.1.1`: 3 transmitted, 3 received, 0% loss, 8.6–47.7 ms (average 24.1 ms in this sample). A later NetworkManager lease was `192.168.1.66`; avoid assuming the lease stays constant.
- **Desktop / reconnect:** screenshot shows GNOME Wi-Fi panel with `Gigaclear_2B36` Connected. User reports reboot works and Wi-Fi reconnects. The remaining requested verification is specifically that the current NetworkManager ordering survives a clean cold boot, rather than the older wpa_supplicant/dhcpcd-managed setup.
- **NetworkManager separation:** `wlp1s0` is managed by NetworkManager; `usb0` remains unmanaged so USB flash/SSH networking is preserved. Intended config: `/etc/NetworkManager/conf.d/10-usb0-unmanaged.conf`; `wifi-rescan.service`/`wifi-rescan.sh` removes/rescans PCI and waits for `wlp1s0`, and `NetworkManager.service.d/order.conf` orders NetworkManager after it. Old `wpa_supplicant@wlp1s0` and `dhcpcd@wlp1s0` units are reported disabled. Confirm actual files/unit state on the machine if needed.
- **Cleanup claimed by the prior plan but not confirmed by command output:** revert `brcmfmac/common.c` from `common.c.pre-fwsup` if the only difference is the no-op `feature_disable=0x2000`; remove `CONFIG_BRCMDBG=y` from `t2s-v29.fragment`; rebuild with `step29.sh`; verify resulting image timestamp and boot. Do not assume this happened just because the command was proposed. The debug-enabled kernel is useful for diagnosis but noisy.
- **Remaining:** cold boot/reconnect with NetworkManager; test 5 GHz after the working 2.4 GHz path; isolate minimum valid `host_cap` bits one at a time; verify NVRAM choice (`nvram.txt_1rh_es43_b1` vs `nvram.txt_CS01_semco_b1`, reported identical in previous tests); set/check regulatory domain (`iw reg set GB`) as appropriate; pair a real Bluetooth device with Wi-Fi active to test coexistence. Monitor mode remains unsupported (`-95`).
- **Credential hygiene:** a Wi-Fi passphrase was pasted into the earlier chat and reportedly remains in a plain-text comment in an old config. Do not reproduce it in notes or logs; rotate it if not already done.

**Supersedes section 9.10’s current diagnosis and next steps.** Section 9.10 is retained as historical evidence of the pre-fix failure; its split-RX hypothesis and “zero EAPOL” conclusion are no longer current.

---

## 10. CPU frequency scaling (DVFS) — IN PROGRESS (2026-10-16)

**Goal:** speed up the software-rendered desktop (llvmpipe) by getting CPU frequency control. **Status (2026-10-16 11:40): WORKING manually.** Clocks can be read and set on all three CPU clusters through ACPM channel 5, and a boot default raises them to about 2x the bootloader OPPs. No cpufreq governor yet, and no temperature source. The earlier investigation (sections below, up to "Open contradiction") is kept as history; where it says `get_rate` returns 0 or that no clock was changed, it is superseded by "Result: DVFS transport and clock control" below.

### Result: DVFS transport and clock control (2026-10-16, measured)

**Transport (build `#204`).** `t2s_acpm_xfer_buffer()` in `linux/drivers/firmware/samsung/exynos-acpm.c` (backup `exynos-acpm.c.pre-bufxfer`), hooked in before the "interrupt mode not supported" check with `if (!achan->poll_completion && achan->qlen == 1)`. It copies the 4-word request (sequence number forced to 1), writes it into the AP-to-APM buffer (`achan->tx.base`, SRAM + `0x8bf0` for channel 5), rings the doorbell through mainline's mailbox call (`BIT(chan) << 16` into `INTGR0`, same as vendor), polls `INTSR1` (mailbox `0x15900000` + `0x28`, mapped directly with `ioremap`) for the channel bit for up to 100 ms, reads the 16-byte reply from the APM-to-AP buffer (SRAM + `0x8bd0`) and acks via `INTCR1` (`0x20`). Responses arrive in about 1 ms. `INTSR1 before 0x4` on every call is another channel's pending bit (bit 2), left untouched.

**`get_rate` works.** Boot log: `t2s-dvfs: id 2 rate 1066000000 Hz`, `id 3 ... 1040000000 Hz`, `id 4 ... 1040000000 Hz` (matches the add-loop measurement). Raw words: tx `00010002 00000000 00000001 <ms timestamp>` (id 2, rate 0, type 1 `FREQ_GET`) -> rx `00014410 00104410 ...`; ids 3/4 -> rx `0001de80 000fde80 ...`. rx word 1 is the rate in kHz (`0x104410` = 1066000, `0xfde80` = 1040000). The mainline `cmd[3]` millisecond timestamp is **harmless**: the firmware accepts it.

**`set_rate` works.** Request words are the same as vendor `FREQ_REQ`: `00010002 0011da50 00000000 <ts>` (id 2, `0x11da50` = 1170000 kHz, type 0); reply `00010000 0011da50 ...` echoes the rate, not an error word. The clock really changes, verified by benchmark, not by `get`. Going down also works and is reversible (A55 at 533000 gave benchmark 0.35 vs 0.71 at 1066000).

**`get_rate` does not track the live clock.** After setting id 2 to 533000 (core clearly at half speed) `get` still printed 1066000000 Hz, and after setting id 3 to 533000 it still printed 1040000000 Hz. It looks like a cached/initial value; cause **not established**. Do not use `get` to verify a change; use the benchmark. (The read-back printed by the debugfs `set` is the same stale value.)

**Benchmark.** `/root/ghz.c` -> `/root/ghz` (100M iterations x 10 dependent `add`, pinned with `taskset -c N`; kept in `/root` because `/tmp` is wiped at every reboot, which cost two rounds). It assumes 1 add/cycle: it reads the **true clock on the A78 and X1** but **under-reads the A55 by about 0.67x** (0.71 at a true 1066 MHz). Compare A55 numbers only against other A55 numbers.

| cluster | id | CPUs | benchmark result by requested kHz |
|---|---|---|---|
| A55 | 2 | 0-3 | 533000 -> 0.35, 1066000 -> 0.71, 1274000 -> 0.85, 1378000 -> 0.92, 1794000 -> 1.19, 1898000 -> 1.26, 2002000 -> 1.33, 2106000 -> 1.40, 2210000 -> 1.47 (ratio-correct: scales exactly with the request; one 1170000 test showed no visible change, probably a small step lost in run-to-run noise: base readings varied 0.71-0.78) |
| A78 | 3 | 4-6 | 533000 -> 0.53, 1040000 -> 1.04, 1248000 -> 1.25, 1664000 -> 1.66, 2080000 -> 2.08, 2392000 -> 2.39, 2496000 -> 2.49, 2600000 -> 2.60, 2704000 -> 2.70, 2808000 -> 2.81 |
| X1 | 4 | 7 | 1040000 -> 1.04, 1248000 -> 1.25, 1664000 -> 1.66, 2080000 -> 2.08, 2392000 -> 2.39, 2808000 -> 2.81, 2912000 -> 2.91 |

Short single-core bursts only, no temperature data, no hang/reset/clamping seen anywhere in these ranges. Cluster mapping ids 2/3/4 = CPUs 0-3 / 4-6 / 7 is confirmed. Sustained multi-core load at high OPPs is **untested**.

**Decoded vendor OPP tables (kHz, from `live.dts` `/exynos-acme`; replaces the earlier bad decode).**
- `domain@0` (id 2, A55): 177000, 266000, 400000, 533000, 650000, 754000, 858000, 962000, 1066000, 1170000, 1274000, 1378000, 1482000, 1586000, 1690000, 1794000, 1898000, 2002000, 2106000, 2210000, then 2314000 and 2392000 in the table but above the vendor `max-freq` 2210000 (`0x21b8d0`); min-freq 400000.
- `domain@1` (id 3, A78): 177000, 266000, 400000, 533000, 624000, 728000, 832000, 936000, 1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000, 1768000, 1872000, 1976000, 2080000, 2184000, 2288000, 2392000, 2496000, 2600000, 2704000, 2808000, then 2912000 and 2990000; `max-freq` 2808000 (`0x2ad8c0`); min-freq 533000.
- `domain@2` (id 4, X1): the dumped table is identical to domain 1. Its `max-freq` printed as the garbled string `"", ",o"`; the bytes decode to `0x2c6f00` = **2912000** **[inferred from the byte pattern, not confirmed]**; min-freq 533000.

**Debugfs control** (in the master `~/s21/t2s_acpm_rtc.c`, backups `.pre-dvfsdbg`, `.pre-opp2`, `.pre-bootdef`; copied into `linux/` by `step29.sh`): `/sys/kernel/debug/t2s-dvfs/set` takes `<id> <kHz>` and calls `set_rate(handle, 5, id, kHz*1000)`; `/sys/kernel/debug/t2s-dvfs/get` prints the three (stale) rates. Writes are rejected unless the kHz value is in a per-cluster allow-list: CL0 up to 2210000, CL1 up to 2808000, CL2 up to 2912000 (the 2990000 entries and the above-max A55 entries are excluded). Mount debugfs first: `mount -t debugfs none /sys/kernel/debug`.

**Boot default** (same file, `t2s_boot_khz[3] = { 1794000, 2080000, 2080000 }`, applied at RTC probe): `t2s-dvfs: boot default id 2 -> 1794000 kHz ret 0`, `id 3 -> 2080000 ret 0`, `id 4 -> 2080000 ret 0` at 1.006 / 1.011 / 1.021 s. Benchmark afterwards: CPU 0 1.17 (true about 1.79 GHz on the A55), CPU 4 2.08, CPU 7 2.08. These are deliberately moderate because no thermal protection exists. Clusters revert to the bootloader OPPs if this code is absent.

**No thermal source.** `/sys/class/thermal` and `/sys/class/hwmon` do not exist in this kernel, so nothing reads or limits temperature. The vendor TMU is ACPM channel 9 (`acpm_tmu`, poll 1, qlen 10, an ordinary multi-entry polled channel, so mainline's existing transport may work with no special path). Not tried yet.

**Voltage.** The vendor request carries no voltage (only a margin message type exists), so ACPM presumably selects voltage per OPP **[inferred]**; `fvmap.c` has **not** been read. No instability was seen up to the vendor maxima in short bursts, which is supporting evidence only.

**Caveats of the experiment transport (not suitable for a final tree).** It triggers on `poll_completion == 0 && qlen == 1`, which also matches channels 3 and 6: do not send anything on those. It `ioremap`s the mailbox block directly alongside the mailbox driver, uses a fixed sequence number 1 and does not match the reply's sequence field (safe only with one request in flight; `tx_lock` serialises). A cleaner version should key on descriptor `type == 2` (`TYPE_BUFFER`, `reserved[2]`). How the vendor send path gets past its ring full-check on this channel is **still unexplained**; the buffer transport works regardless.

### Measured facts

- **No cpufreq in the running kernel.** `/sys/devices/system/cpu/cpu*/cpufreq` does not exist. `linux/.config`: `# CONFIG_CPU_FREQ is not set`, `# CONFIG_EXYNOS_ACPM_CLK is not set`, `# CONFIG_MFD_SEC_ACPM is not set`, `CONFIG_EXYNOS_ACPM_PROTOCOL=y`.
- **Cores** (`midr_el1`): CPU 0-3 Cortex-A55 (`0x412fd050`), CPU 4-6 Cortex-A78 (`0x411fd410`), CPU 7 Cortex-X1 (`0x411fd440`).
- **Clock measurement** (`/tmp/ghz.c`: 100M iterations x 10 dependent `add`, pinned with `taskset`): CPU 0 and 3 about 1.06 GHz; CPU 4, 6 and 7 about 1.04 GHz. This assumes 1 add per cycle (good to roughly 10%, not independently verified). The values equal the 1066000 kHz and 1040000 kHz entries of the vendor OPP tables, so the bootloader left each cluster on a real OPP. `perf stat -e cycles,task-clock` failed (`Unable to find event on a PMU of 'task-clock'`), so `perf` cycle counts are not usable here.
- **Renderer:** `llvmpipe (LLVM 23.1.1, 128 bits)` for EGL, GL core, compatibility and GLES, so the slow part is the CPU clock, not the renderer choice.

### Vendor DVFS description (from `live.dts` and `kernel/`)

- `/exynos-acme` has three domains: `domain@0` CPUs 0-3 (LITTLE, `cal-id 0xb040002`, min 400000 kHz, max 2210000 kHz), `domain@1` CPUs 4-6 (MID, `cal-id 0xb040003`, min 533000, max 2808000), `domain@2` CPU 7 (BIG, `cal-id 0xb040004`, min 533000; its `max-freq` printed as garbage because dtc rendered the bytes as a string, still unresolved). Frequencies are in kHz.
- The `domain@0` table decoded to: 177000, 266000, 400000, 533000, 650000, 754000, 858000, 962000, 1066000, 1170000, 1274000, 1378000, 1482000, 1586000, 1690000, 1794000, 1898000, 2002000, 2106000, 2210000, 2314000, 2392000 kHz. **The decoded tables for domain 1 and 2 are not trustworthy:** the python regex matched an unrelated node and printed the domain-0 list again. Their raw hex starts 177000, 266000, 400000, 533000, 624000, 728000 ... and contains 1040000. Redo the decode limited to the `exynos-acme {` block.
- `samsung,exynos-dvfs-manager` node (reg `0x17000000`) lists `cpufreq_cl0/cl1/cl2` with the same cal ids.
- **CPU cluster ids:** `cal-id` is `ACPM_VCLK_TYPE` (`0x0B040000`) plus an index. `cal-if.c:74` calls `exynos_acpm_set_rate(GET_IDX(id), rate)` and `MASK_OF_ID` is `0xFFFF`, so the id sent is the low index. The vendor enum (`acpm_dvfs_exynos2100.h`) is MIF, INT, CPUCL0, CPUCL1, CPUCL2, NPU, DSU, DISP, AUD, CP_CPU, CP, G3D, ... so **CPUCL0/1/2 = ids 2, 3, 4**.
- **Request format** (`kernel/drivers/soc/samsung/cal-if/acpm_dvfs.c`): 4 words: `cmd[0]=id`, `cmd[1]=rate` (value from the kHz tables), `cmd[2]=type`, `cmd[3]=0`; types `FREQ_REQ=0`, `FREQ_GET=1` (rate returned in `cmd[1]`), `MARGIN_REQ=2` (voltage margin only). Sent with `acpm_ipc_send_data_lazy(acpm_dvfs.ch_num, ...)`. Because only a voltage *margin* is sent, ACPM probably chooses the voltage per frequency itself **[I]**; `fvmap.c` not yet read to confirm.
- **Channel:** `live.dts` `acpm_dvfs { acpm-ipc-channel = <0x05>; compatible = "samsung,exynos-acpm-dvfs"; }`. Other channels seen: 0, 1, 2 (PMIC/MFD bus), 4, 6, 9 (TMU), 0xb, 0xc, 0xe. `acpm_ipc` node: IRQ `<0 0xa 4>` (SPI 10), mailbox `0x15900000` (size `0x1000`), SRAM `0x2039000` (size `0x41000`), `initdata-base 0x8000`.
- **Vendor polling vs interrupt handling** (`kernel/drivers/soc/samsung/acpm/acpm_ipc.c`): `channel_init` takes `polling = ipc_ch[i].ap_poll` from the SRAM table; `acpm_ipc_set_ch_mode()` writes `intr + INTMR1` (`reg &= ~(1<<id); reg |= polling << id`). Non-polling channels use an ISR: it reads `INTSR1`, clears the channel bit via `INTCR1`, and a threaded handler (`dequeue_policy`) completes the waiting sender (50 ms timeout in `acpm_ipc_send_data_sync`). Polling channels instead spin on the `INTSR1` bit plus `check_response`. After queueing, the sender rings `apm_interrupt_gen(id)`.

### Mainline side

- `linux/drivers/firmware/samsung/exynos-acpm-dvfs.c` builds the same 4-word message (`cmd[0]` = id masked to 12 bits, `cmd[1]` = rate/1000, `cmd[2]` = type, `cmd[3]` = ms timestamp) and `get_rate` returns `rxd[1] * 1000`. Protocol layout looks compatible with the vendor one (the `cmd[3]` difference is not proven harmless).
- `linux/drivers/clk/samsung/clk-acpm.c` (`EXYNOS_ACPM_CLK`) only has a gs101 clock table and hardcodes channel 0; an Exynos2100 table with channel 5 would be needed.
- `acpm_do_xfer()` only supports polling channels: if the channel's `poll_completion` (shared-memory field) is 0 it prints `Interrupt mode not supported` and returns `-EOPNOTSUPP` (line ~480). `acpm_wait_for_message_response()` is hard-wired to polling. Channel 5 passes the `acpm_chan_id >= num_chans` check (line ~470), so it exists in the SRAM table.

### Experiments (2026-10-16)

1. **Read-only probe.** Added a `t2s-dvfs-probe` block to `~/s21/t2s_acpm_rtc.c` (before the `REG_CTRL` read): `get_rate(handle, 5, id)` for ids 2, 3, 4, logged with `dev_info`. Build `#197`, unmodified mainline ACPM driver: `t2s-dvfs: id 2/3/4 rate 0 Hz` and `Interrupt mode not supported` three times. So channel 5 is flagged interrupt-mode and mainline refuses it.
2. **Poll-anyway experiment.** In `linux/drivers/firmware/samsung/exynos-acpm.c` the refusal was replaced by `dev_warn_once("t2s: ch %u is interrupt-mode, polling the RX queue anyway")` (backup `exynos-acpm.c.pre-pollany`). Build `#198` result: the warning appears at 1.04 s, then **`RX front can not keep up with TX front.` three times at 1.54, 2.05 and 2.56 s** (about 0.5 s per query), rates still 0.

**Correction to earlier in-session statements:** it was said that the request "goes out but no response arrives" and that a poll timeout occurred. That is not supported by the logs. The message `RX front can not keep up with TX front.` is the first check in the queue-slot wait (`readl_poll_timeout(achan->rx.front, ...)`, source lines ~375-378), which `acpm_do_xfer()` runs *before* it writes the command into the TX queue. So the request was **never sent**: confirmed by reading `acpm_do_xfer()`, which returns the error from `acpm_wait_for_queue_slots()` before `acpm_prepare_xfer()`, the TX write and the mailbox doorbell, and never reaches the response wait (the `Timeout! ch:%u s:%u bitmap:%lx.` message of `acpm_dequeue_by_polling()` is not hit).

### What the mainline code does at this check (read 2026-10-16, `exynos-acpm.c`)

- **Queue mapping** (`acpm_chan_shmem_get_params()`): the AP's TX queue (`achan->tx`) is built from the shared-memory `rx_base/rx_rear/rx_front` fields; the AP's RX queue (`achan->rx`) from `tx_base/tx_rear/tx_front`. Names are from the APM's point of view, so they read backwards.
- **`acpm_do_xfer()`**: `idx = (tx.front + 1) % qlen`, then `acpm_wait_for_queue_slots(achan, idx)`: first polls `rx.front` until it differs from `idx`, then polls `tx.rear` until it differs from `idx` (that second one would log `TX queue is full.`). The timeout is `ACPM_TX_TIMEOUT_US` (value not read; each of our queries took about 0.5 s). On failure it returns immediately.
- **What failed:** the first poll. Channel 5's `rx.front` equals `(tx.front + 1) % qlen` and does not move. The check assumes the AP-TX and AP-RX fronts advance in lockstep (one response per command). Draining the RX queue (writing `rx.rear`) would not change `rx.front`, which the firmware owns.
- ~~Lead: unsolicited ACPM notifications leave an unconsumed entry in the queue~~ **refuted** by the build `#201` data below (the failure follows from `qlen 1` alone).
- **Next:** a read-only dump of all channels' queue pointers at probe, and of channel 5's pointers plus the first words of the pending RX entry at the failure point (no writes, no doorbell).

### Failed diagnostic: boot freeze (2026-10-16) — cause unproven

A first queue-dump patch (`exynos-acpm.c.pre-qdump` is the state before it) printed, at probe, `readl(tx->front/rear)` and `readl(rx->front/rear)` for every ACPM channel, and at the failure point also `rx.rear` and the first four words of the pending RX entry. The phone then **froze on the console at `0.371809 brcmfmac: using brcm/brcmfmac43752-pcie for chip BCM4375/5`**. Reverting `exynos-acpm.c` to `.pre-qdump` and rebuilding booted normally. **Caveat:** that is one boot each way, and the freeze point (0.37 s) is earlier than where the ACPM probe prints in working builds (about 1.0 s), so the dump may never have been reached; an unrelated intermittent hang in the brcmfmac/PCIe stage is possible. Treat the dump as *suspected*, not proven. If a freeze recurs, record the last console line and retry the identical image before blaming the patch. Until then, prefer prints that only read descriptor fields or the pointers the failing path already reads.

### Result of the safe diagnostic (build #201, 2026-10-16)

Booted normally. Only the six shared-memory descriptor fields per channel and the two front pointers were read (no queue dereferences). Channel table (poll = firmware `poll_completion`/`ap_poll`; mlen in bytes; qlen in entries; shm values are SRAM offsets base/rear/front):

| ch | poll | mlen | qlen | notes |
|---|---|---|---|---|
| 0 | 1 | 16 | 15 | |
| 1 | 1 | 16 | 3 | |
| 2 | 1 | 16 | 5 | PMIC/MFD bus channel in `live.dts`; works from mainline |
| 3 | 0 | 16 | 1 | odd descriptor: rx base `a5900100`, rear/front 0 |
| 4 | 1 | 16 | 3 | `acpm` node channel in `live.dts` |
| **5** | **0** | **16** | **1** | **DVFS.** rx `8bf0/8be8/8bec`, tx `8bd0/8bc8/8bcc` |
| 6 | 0 | 16 | 1 | `acpm-plg-dbg` channel in `live.dts` |
| 7 | 1 | 16 | 2 | |
| 8 | 1 | 2 | 1 | odd: rx `3064/0/0`, tx `306c/0/0` |
| 9 | 1 | 16 | 10 | `acpm_tmu` channel in `live.dts` |
| 10 | 1 | 2 | 1 | odd: rx `4200/0/0`, tx `4208/0/0` |
| 11, 12, 13 | 1 | 16 | 3 | |
| 14 | 1 | 8 | 2 | |

- Channel 5's offsets are sane: inside the `0x41000` SRAM window, and the same pattern as the other channels (rear = base - 8, front = base - 4).
- **Root cause of the failing check:** channel 5 has `qlen 1`. `next_tx_front = (tx.front + 1) % qlen = (0 + 1) % 1 = 0`, and on a 1-entry queue `rx.front` is always 0, so `next_tx_front != rx.front` can never become true. The failure point printed `next_tx_front 0 | tx.front 0 | rx.front 0` on all three queries. Nothing needs to be stale or pending for this to fail; the earlier hypotheses (stale entries, unsolicited notifications) are refuted.
- **Second blocker behind it:** even if that check were skipped, all pointers stay 0 on a 1-entry queue, so mainline's `acpm_get_rx()` (`if rear == front return 0`) would treat the queue as permanently empty and never see a response. Mainline's multi-entry, pointer-based polled design does not cover qlen-1 interrupt-mode channels (channels 3, 5 and 6 here).
- The vendor driver instead detects responses by the `INTSR1` status bit plus `check_response()` (polling channels) or by the SPI 10 interrupt (interrupt channels, ISR clears via `INTCR1`, thread calls `dequeue_policy`). The vendor code that handles a 1-entry queue (full/empty rule, `check_response()`, what `apm_interrupt_gen()` writes) has **not been read yet**.

### Descriptor layout (confirmed from vendor `fw_header/framework.h`, 2026-10-16)

Vendor `struct ipc_channel { u32 id; u32 field; s32 owner; u32 type; struct channel_info ch; u32 ap_poll; }` with `channel_info { rx_rear, rx_front, rx_base, rx_indr_buf, rx_indr_buf_base, rx_indr_buf_size, tx_rear, tx_front, tx_base, q_len, q_elem_size, credit, mbox_addr }`. This matches mainline's `struct acpm_chan_shmem` word for word, so the words mainline calls `reserved*` are:

- `reserved[0]` = `field`: the channel's bit in the mailbox status registers, `1 << id` on every channel (channel 5: `0x20`).
- `reserved[1]` = `owner`: the firmware plugin that owns the channel (channel 5: `4`; channels 0, 1, 5, 6 share it).
- `reserved[2]` = `type`: "memory type; QUEUE or Register" (values seen: `2` on channels 3, 5, 6, 7, 8, 10; `1` on the rest). **The enum values were not found yet**, so it is unknown which number means which. It does not line up with the poll flag.
- `reserved1[0..2]` = `rx_indr_buf`, `rx_indr_buf_base`, `rx_indr_buf_size`: all 0 on every channel (no indirection buffers).
- `reserved2[0]` = `credit` (values 0, 1, 2; channel 5: `2`; meaning not read yet). `reserved2[1]` = `mbox_addr` = `a5900000` on every channel.
- mainline `poll_completion` **is** the vendor `ap_poll` ("whether AP polls on this channel or not (interrupt)"), so `0` means interrupt-driven. `qlen`/`mlen` are `q_len`/`q_elem_size`.
- There is no hidden second length: channel 5 is described as `q_len 1`, `q_elem_size 16`, with ordinary SRAM pointer words (tx `8bc8/8bcc/8bd0`, rx `8be8/8bec/8bf0`).
- Channel 3's bases (`a5900100`, `a5900108`) lie in the mailbox register block, and channels 3, 8 and 10 have rear/front offsets of 0, so they are not ordinary SRAM rings. Irrelevant to DVFS.

### Open contradiction (unresolved)

The vendor send path (`__acpm_ipc_send_data`) computes `tmp_index = front + 1; if (tmp_index >= len) tmp_index = 0;` and waits for `tmp_index != tx_ch.rear` (`UNTIL_EQUAL`, macro not read yet). On a 1-entry queue that is `0 != rear`, which only passes if `rear != 0`. Android DVFS works on this phone, so either channel 5's `tx.rear` is not 0 when idle (never read: only the fronts were read), or the vendor reaches DVFS in a way not yet understood. Note the first mainline check (`rx.front != next_tx_front`) has **no vendor equivalent**; it is an upstream robustness check, so it may be the only thing wrongly rejecting this channel. **Resolved since:** `UNTIL_EQUAL` waits for its condition until `IPC_TIMEOUT` (15000000, in `sched_clock()` ns, so 15 ms) and then sets the timeout flag, so the vendor full check really needs `tx.rear != 0` on a 1-entry queue. `acpm_ipc_request_channel()` does **no** channel remapping (it matches the DT value to the descriptor `id` and returns the same id), so DVFS is channel 5 in both numberings. `acpm_dvfs.c` makes two requests: `acpm_noti_mif` (a notification client) and `acpm_dvfs` (the channel we use).

**Result of the rears build (2026-10-16):** at all three failure points channel 5 shows `tx.front 0 | rx.front 0 | tx.rear 0 | rx.rear 0`. With those values the vendor full check (`0 != 0`) would also time out (after 15 ms), so channel 5 cannot be an ordinary ring in the vendor code either, although Android DVFS works. **New lead:** `framework.h` has `TYPE_QUEUE = 1` (the following enumerators were not shown, so the value of `TYPE_BUFFER` is unknown, presumably 2), and `dequeue_policy()` (`acpm_ipc.c:452`) has an `if (channel->type == TYPE_BUFFER)` branch. Channel 5 has `type 2`, so it is probably a TYPE_BUFFER channel, a single message buffer instead of a ring **[inference, not confirmed]**. **Confirmed from the vendor source (2026-10-16):** `enum shard_buffer_type { TYPE_QUEUE = 1, TYPE_BUFFER }`, so `TYPE_BUFFER = 2` and **channel 5 is a TYPE_BUFFER channel**. For such channels the vendor `dequeue_policy()` does not use rear/front at all: on the interrupt it copies `rx_ch.size` bytes from `rx_ch.base` (a fixed buffer) into `channel->cmd` and calls the registered callbacks. `channel_init` only stores `type` (nothing else is type-specific) and ends with `INTMR1 = mask`, where `mask` has a 1 bit for every polling channel, so channel 5 (`ap_poll 0`) is left unmasked, i.e. interrupt-driven. `acpm_ipc_send_data_lazy()` only chooses the wait mode (`is_rt_dl_task_policy()`); it does not bypass the ring check.

**Still unexplained:** the vendor *send* path has no type check and would run the ring full-check (`0 != tx.rear`), which cannot pass with all pointers 0. How Android gets past it is unknown.

**Candidate approach (untested):** a dedicated channel-5 transport that skips ring logic: write the 16-byte request into the AP-to-APM buffer (SRAM + `0x8bf0`), ring the doorbell (vendor: `writel((1 << 5) << 16, intr + INTGR0)`), then after `INTSR1` bit 5 is set read the 16-byte reply from the APM-to-AP buffer (SRAM + `0x8bd0`). The buffer addresses come from the descriptor and the vendor assignments `tx_ch.base = sram + ch.rx_base`, `rx_ch.base = sram + ch.tx_base`; whether the firmware accepts a request this way is **not verified**. Needs the mailbox register offsets (`INTGR0`, `INTSR1`, `INTCR1`, `INTMR1`) from the vendor `acpm_ipc.h` and the way the mainline mailbox driver rings the doorbell.

### Options (superseded)

Options (a) (teach mainline ACPM about qlen-1 channels) and (b) (small dedicated client) are replaced by the working experiment transport above. The remaining design question is how to make it clean (see "Next steps").

### Next steps

1. **Temperature source first.** Read-only probe of ACPM TMU channel 9 (poll 1, qlen 10) through the existing mainline transport; find the vendor message format in `kernel/drivers/soc/samsung/` (`acpm_tmu`, `exynos-acpm-tmu`), then expose a thermal zone or at least a debugfs temperature file.
2. **Real cpufreq.** `CONFIG_CPU_FREQ`, an Exynos2100 clock table with channel 5 in `clk-acpm.c` (it is gs101-only and hardcodes channel 0), OPP tables for the three clusters from the decoded tables above, `cpus` nodes with `clocks` / `operating-points-v2`, a governor that scales down at idle. Do not leave a governor at max without thermal data.
3. **Clean transport.** Key on descriptor `type == 2` instead of `qlen == 1 && poll == 0`; use the mailbox driver / a proper regmap instead of `ioremap(0x15900000)`; match reply sequence numbers; never touch channels 3 and 6.
4. **Read `fvmap.c`** to confirm voltage follows frequency inside ACPM, and look into why `get_rate` returns a stale value (vendor `FREQ_GET` reply fields).
5. **Sustained test** (all cores, 30 s per step) once a temperature reading exists; then decide whether to raise the boot default beyond A55 1794 / A78 2080 / X1 2080 MHz.
6. **Desktop tuning:** if llvmpipe still feels slow, try `LP_NUM_THREADS=4 taskset -c 4-7 <app>`, `GSK_RENDERER=cairo` for GTK4 apps, animations off.
7. **Cleanup and notes:** revert the experiment leftovers below before a final image.

### Debug leftovers in the running build (#204; revert or clean up before a final image)

**Keep for now (deliberate, until cpufreq exists):**
- `~/s21/t2s_acpm_rtc.c`: debugfs `t2s-dvfs/{set,get}` with OPP allow-lists, and the boot default `t2s_boot_khz` (backups `.pre-dvfsdbg`, `.pre-opp2`, `.pre-bootdef`). To go back to the bootloader clocks: `cp t2s_acpm_rtc.c.pre-bootdef t2s_acpm_rtc.c` (this restores the allow-list build without the boot default).
- `linux/drivers/firmware/samsung/exynos-acpm.c`: `t2s_acpm_xfer_buffer()` and its hook (backup `exynos-acpm.c.pre-bufxfer`). This is what makes DVFS work.

**Revert / clean up:**
- `~/s21/t2s_acpm_rtc.c`: the `t2s-dvfs-probe` block (backup `t2s_acpm_rtc.c.pre-dvfsprobe`) still runs `get_rate` for ids 2-4 at probe.
- `exynos-acpm.c`: poll-anyway change (backup `.pre-pollany`), the `#201` diagnostic prints (`t2s: ch ... shm rx b/r/f ...` and `t2s: ch ... next_tx_front ...`; `.pre-qdump` is the state before them), the `raw res` probe print (`.pre-rawdump`) and the `tx.rear`/`rx.rear` failure-point print (`.pre-rears`). The poll-anyway path is now dead for channel 5 (the buffer hook returns first) but still active for any other interrupt-mode ring channel.
- The buffer transport itself must be rewritten before it is upstreamable or safe for channels 3 and 6 (see caveats above).
- Stray backup `linux/drivers/firmware/t2s_acpm_rtc.c.pre-dvfsprobe` exists; harmless.

### Build gotchas learned (2026-10-16)

- **`step29.sh` (and `inner14.sh`) copy files from `~/s21/` over the tree in `linux/` on every build** (`cp ../t2s_acpm_rtc.c drivers/firmware/t2s_acpm_rtc.c`, and the other files in the `for f in ...` list at step29.sh line 17: `t2s_acpm_peek.c`, `ufs-e2100-drv.c`, `t2s_s2dos05.c`, `t2s_usbphy.c`, `t2s_poweroff.c`, `t2s_fmp.c`, `init.c`, patches, fragments, the DTS). Edits made inside `linux/` to those files are silently overwritten. Patch the master in `~/s21/`. Files the script does not copy (for example `hci_bcm.c`, `exynos-acpm.c`) can be patched in place.
- **Verify a patch is really in the image before flashing:** `strings -a Image | grep -c '<unique string from the patch>'` (the build leaves `Image` in `~/s21`). A build log tail that ends in the `== built boot-mainline27bt.img` line does not prove the patch compiled.
- Do not leave `set -e` active in an interactive shell (a failing command closes the terminal).
- A python patch that uses regex must escape `(` and `)`; prefer exact-text anchors with an `assert count == 1` and print the `diff` before building.
- **Stale `IMAGE OK`:** if `step29.sh` is interrupted (Ctrl-C) the old `Image` stays in `~/s21` and the `strings` check can pass against it. Run `rm -f Image` before building, and let the build finish.
- **Guard strings that are substrings of other names:** an `assert 't2s_opp_cl1' not in s` check matched the existing `t2s_opp_cl12` and blocked the patch. Use a distinguishing form such as `'t2s_opp_cl1[]'`.
- **`/tmp` on the phone is wiped at every reboot:** keep benchmark/tools in `/root` (`/root/ghz.c`, `/root/ghz`).
- **debugfs is not mounted by default:** mount it first with `mount -t debugfs none /sys/kernel/debug` before using `t2s-dvfs`.

---

## 11. GPU — Mali-G78 identification and Linux bring-up (2026-10-16)

### Confirmed/reported hardware identification

The latest Android-side identification supplied in the 2026-10-16 continuation reports:

- **GPU:** ARM Mali-G78
- **Core count:** 14
- **Revision:** `r0p1`
- **GPU ID:** `0x9202`
- **Vendor frequency table:** 858000 down to 130000 kHz (i.e. 858 MHz to 130 MHz, as reported)
- **Observed clock read:** `0` when queried while the GPU was idle and powered down. This is not evidence that the GPU has a zero-frequency OPP or that its clock cannot be enabled.

The previous ID guess `0x9002` was explicitly corrected; use `0x9202` in further investigation. The available notes do **not** yet include the raw Android command/output used to identify the model, so preserve the above as the latest reported identification rather than claiming it was independently re-verified from this Linux boot.

### Linux driver status — not yet working/proven

- **Panfrost is the candidate to investigate**, because the identified G78 is in the Mali Valhall family. The conversation's initial assessment was that Panfrost is the likely driver family, while Panthor is associated with newer command-stream GPUs. This is a direction for source inspection, **not proof that the checked-out kernel's Panfrost has a matching `0x9202` product entry or that this device can probe successfully**.
- A previous local grep reportedly found G57 entries but no G78 entry. The exact current match table, GPU feature/quirk fields and whether `0x9202` is the identifier expected by that table have **not** been checked in the current tree. Do not add a guessed product entry copied from G57 until the driver ID semantics and required feature fields are verified.
- Mesa/Panfrost userspace support is **unverified**. The suggested read-only check on the phone was:

  ```sh
  ls /usr/lib/dri 2>/dev/null | grep -i pan
  pacman -Qi mesa 2>/dev/null | grep -E '^(Name|Version)'
  ```

  A present DRI module alone would not prove that this GPU/kernel combination can render; a real render test is still required.
- There is currently **no proven GPU rendering path or working display driver** in these notes. Even if GPU rendering is brought up, desktop frames may still need to be copied to the display by the CPU until a suitable display/KMS path exists.

### Bring-up blockers to investigate from source, not by guessing

1. **GPU power domain / secure access.** The continuation identifies a required secure-register operation at `0x18410204` plus a vendor CAL power-domain sequence as a likely power-up requirement. The exact SMC ID/arguments, register semantics and ordering have not yet been verified in the notes. Read the vendor source and the mainline power-domain/SMC interfaces before implementing anything; do not write the secure register directly or invent SMC arguments.
2. **G3D memory protection.** `G3D` appears in the reported S2MPU context. The hypothesis is that GPU page-table/buffer access will require a correctly configured G3D S2MPU window and/or IOMMU attachment. The exact subsystem index, address range, mapping model and whether the GPU uses the relevant SysMMU are not yet confirmed. Do not simply reuse the Wi-Fi DMA window: GPU memory access is expected to involve different and potentially much broader mappings.
3. **GPU clock.** The reported ACPM DVFS enum places `G3D` at **ACPM id 11**. The existing experimental channel-5 transport was developed for CPU cluster IDs 2–4; it has **not** been demonstrated for GPU id 11. Inspect the vendor CAL/ACPM clock path and use a source-backed clock request only after power, voltage and thermal handling are understood. Do not assume CPU DVFS success proves GPU clock control works.
4. **Voltage and thermal safety.** GPU OPP voltage sequencing has not been verified. The project notes also say there is no working thermal sensor/thermal throttling yet. Do not force the GPU to its maximum OPP or run sustained GPU workloads before the power/voltage and temperature paths are established.
5. **Userspace and display.** Verify the exact Mesa build and its Panfrost support, then separately verify kernel probe, firmware requirements (if any), buffer allocation/mapping, a render test, and a display/compositor path. These are separate milestones, not one assumed fix.

### Next read-only source checks

Run from the PC in `~/s21` to locate the real vendor power-up and clock paths before making changes:

```sh
cd ~/s21

echo '=== GPU power-domain / secure-register references ==='
grep -rnE '18410204|need_smc|cal_pd_control|cal_pd_' kernel/drivers/soc/samsung kernel/drivers/gpu --include='*.c' --include='*.h' 2>/dev/null | head -120

echo '=== G3D / S2MPU / SysMMU references ==='
grep -rnEi 'G3D|MALI|S2MPU|s2mpu-subsys|sysmmu' kernel/arch/arm64/boot/dts kernel/drivers --include='*.dts' --include='*.dtsi' --include='*.c' --include='*.h' 2>/dev/null | head -160

echo '=== GPU clock / ACPM CAL references ==='
grep -rnEi 'G3D|ACPM_VCLK_TYPE|acpm.*set_rate|cal.*g3d' kernel/drivers/soc/samsung kernel/drivers/clk linux/drivers/clk --include='*.c' --include='*.h' 2>/dev/null | head -160

echo '=== Current mainline Panfrost product-ID handling ==='
grep -rnEi '0x9202|G78|G57|GPU_ID|product_id' linux/drivers/gpu/drm/panfrost --include='*.c' --include='*.h' 2>/dev/null | head -160
```

These commands are discovery only; their output should determine the next targeted read. Keep vendor-source facts, current-tree facts, hardware observations and hypotheses clearly separated.

### GPU acceptance checklist

Do not mark GPU support as working until all applicable stages have evidence:

- [x] Vendor power-up sequence and secure-call contract understood from source (11.2, 11.9, 11.10; source-level only, nothing run).
- [ ] Correct power domain enables and stays enabled without unsafe direct register writes.
- [ ] G3D S2MPU/IOMMU mapping and DMA mask established from vendor DT/driver evidence.
- [ ] GPU clock request/read-back verified using the correct ACPM path and a valid OPP.
- [x] GPU_CONTROL registers readable from Linux without fault: `GPU_ID`, feature/present masks, status, IRQ rawstat (11.13, 11.14; read-only, no writes).
- [ ] Kernel driver matches the real `0x9202` GPU ID with correct feature data and probes cleanly. (g78 model entry applied and probe image building, 11.17; no boot yet, so unchecked.)
- [ ] Mesa/Panfrost loads and a real rendering test completes without GPU faults.
- [ ] GPU temperature/power behaviour is observable before sustained or maximum-frequency tests.
- [ ] Display/KMS/compositor path is independently verified; otherwise record that rendering may work without GPU-driven display output.

### 11.1 GPU source and Android findings (2026-10-16 12:10)

Legend as in section 9: **[V]** read from vendor source/DT, **[A]** measured on Android (phone still on Android at the time), **[I]** inferred, **[?]** unknown. Nothing here was run on our Linux kernel.

**Android measurements [A]** (`/sys/kernel/gpu`, `/sys/devices/platform/18500000.mali`, read-only):
- `gpu_model`: `Mali-G78 14 cores r0p1 0x9202`. Governor `Interactive`, `gpu_poweroff_delay` 50, `gpu_busy` 15% in one sample, `gpu_tmu` 36.0 C.
- OPP table (kHz): 130000 221000 312000 403000 494000 585000 676000 767000 858000. min 130000, max 858000, `gpu_clock` read 221000 with the screen on (earlier idle read was 0, GPU powered down).
- Thermal zones: 0 BIG, 1 MID, 2 LITTLE, **3 G3D**, 4 ISP, 5 NPU, 6 CP, 7 ac, 8 battery. Temps at the time: 36/37/36/35 C. Zone 3 (G3D) trip points: 20, 65, 88, 95, 100, 105, 110, 120 C, policy `step_wise`. Zones 0/1: 20, 65, 85, 95, 100, 105, 110, 120 C. Zone 2: 20, 76, 81, 86, 91, 96, 101, 120 C. So the vendor stack starts throttling around 65 C and has sensors for GPU and all CPU clusters; we have none on Linux (section 10).
- `gpu_cl_boost_state`: `enabled(1) active(0) compute_ratio(0)`.

**Mali DT node [V]** (`live.dts` ~5362, `compatible = "arm,mali"`):
- `reg = 0x18500000, size 0x5000`; `interrupt-names = "JOB","MMU","GPU"` with SPI 339, 340, 338 (`0x153`, `0x154`, `0x152`, level high). `sysreg_g3d = 0x18420000`. `system-coherency = 0`. `gpu_bts_support = 1`.
- `power-domains = <&pd_embedded_g3d>`; `clocks = <0x0d 0x3b6>` (single `gpu_clock`); `g3d_cmu_cal_id = 0xb04000b`, `cal-id-g3d` in live.dts line 1182 is the same value.
- `gpu_default_voltage` 0xcf850 = 850000 (unit presumably uV, not confirmed). `gpu_min_clock` 0x1fbd0 = 130000, `gpu_stock_max_clock` 0xd1790 = 858000, **`gpu_max_clock` 0xe7b08 = 949000** (above what Android exposes; likely a hidden boost step **[I]**). `gpu_temp_throttling` = 949000, 949000, 949000, 949000, 858000, 767000 kHz for the six levels.
- PD node `pd-embedded_g3d@15862280`: `compatible = "samsung,exynos-pd"`, `cal_id = 0xb1380009` (PD index 9), `cmu_id = 0x18400000`, **`need_smc = <0x18410204>`**. `gpu_pmu_status_reg_offset 0x2304`, `gpu_pmu_status_local_pwr_mask 1`.
- S2MPU subsystem list in `live.dts` line 4314: `"DPU","CAMERA","MFC0","MFC1","AUD","NPUS","VPC","PCIE_GEN2","VTS","DIT","G3D","PCIE_GEN4","DEFAULT"`, so **G3D is index 10** (PCIE_GEN2 is 7). Whether the GPU also uses SysMMU (`SYSMMU_G3D0..3` QCHs exist in the CAL clock tables) was not checked.

**Correction to section 11 blocker 1.** The secure register `0x18410204` is real and is **not** an SMC function ID: it is the `need_smc` property of the G3D power domain. `pmucal_local_enable()` calls `exynos_pd_tz_restore(need_smc)` right after the power-on sequence, and `pmucal_local_disable()` calls `exynos_pd_tz_save(need_smc)` before the off sequence (`pmucal_local.c` lines ~54 and ~116). Definitions are in `kernel/drivers/soc/samsung/exynos-pd_el3.c` (lines 19-47), declared in `include/soc/samsung/exynos-el3_mon.h`; the VTS driver uses the same pair with `0x15410204`. The pattern suggests a DTZPC-type register in the G3D block (`0x18410000 + 0x204`) whose state is lost on power-down **[I]**. The SMC function ID and argument layout inside `exynos_pd_el3.c` have **not been read yet**; do not call anything until they are.

**Power-on sequence [V]** from `cal-if/exynos2100/flexpmu_cal_local_exynos2100.h` (`CONFIG_SOC_EXYNOS2100=y`, `_EVT0` not set in `exynos2100-t2sxxx_defconfig`, so this is the built variant):
1. `0x1a330000+0x104` (PLL_CON1_PLL_G3D, CMU_TOP) = `0x30000003`
2. `0x1a330000+0x100` (PLL_CON0_PLL_G3D) bit 4 = 1
3. `0x18400000+0x600` (CMU_G3D, MUX_CLKCMU_EMBEDDED_G3D_SHADER_USER) bit 4 = 1
4. `0x18400000+0x630` (BUSD_USER mux) bit 4 = 1
5. `0x15860000+0x2320` (PMU_ALIVE `EMBEDDED_G3D_OUT`) atomic set bit 1 (value `0x2`)
6. delay `0x118` (unit not confirmed)
7. `0x15860000+0x2300` (`EMBEDDED_G3D_CONFIGURATION`) bit 0 = 1
8. wait `0x15860000+0x2304` (`EMBEDDED_G3D_STATUS`) bit 0 == 1
9. then TZ restore with `0x18410204`.

The `exynos2100_evt0` variant differs (extra `PLL_CON6_PLL_G3D` bit 31 write with a 10 delay, delay `0xC8`, and an extra `STR_CTRL0` at `0x18470000` bit 0 write at the end); the `exynos9820` one differs more. Do **not** mix them. The non-evt0 `embedded_g3d_off` and `embedded_g3d_status` were not printed (only the evt0 off sequence was seen), so the power-off order for our variant is unknown.

**Clock and voltage path [V]:** the vendor DDK in use is `CONFIG_MALI_DDK_VALHALL_R38P0=y` (directory `kernel/drivers/gpu/arm/bv_r38p0` plus shared `exynos/` backend). Power goes through `gpexbe_pm.c` -> `cal_pd_control()`. Clock goes through `gpexbe_clock.c` -> `cal_dfs_set_rate(cal_id, clk)` / `cal_dfs_get_rate` / `cal_dfs_get_rate_asv_table`, and `cal_dfs_set_rate()` calls `exynos_acpm_set_rate(GET_IDX(id), rate)` (`cal-if.c:74`), so G3D is **ACPM DVFS id 11** (`0xb04000b & 0xffff`), consistent with the section 10 enum. `cal-if.c:388` also calls `exynos_acpm_set_volt_margin()`. `fvmap.c` has `asv_g_spec(g3d, 11, 0x1000901C, 16)` and a `margin_g3d` parameter. Whether id 11 is served by the same channel 5 buffer transport as the CPU clusters is **[?]**; the vendor path suggests yes **[I]**, but it has not been tried and must not be tried before voltage and thermal handling are understood.

**Panfrost [V, current tree]:** `gpu_models[]` in `panfrost_gpu.c` has only `g57` entries (`0x9001`, `0x9003`, `0x9093`) plus older ones; **no G78 entry**; `CONFIG_DRM_PANFROST` is not set; `CONFIG_DRM=y`; `CONFIG_EXYNOS_PM_DOMAINS` is not set and `linux/drivers/pmdomain/samsung/exynos-pm-domains.c` is the old PMU-register style driver, so it almost certainly cannot express FlexPMU sequences **[I]**. DT compatibles `arm,mali-valhall-jm` and `arm,mali-bifrost` exist. `GPU_MODEL()` needs matching `hw_features_<name>` / `hw_issues_<name>` symbols; the body of `panfrost_model_eq()` was not printed, so how `0x9202` would match (and whether the vendor `0x9202` equals `GPU_ID >> 16`) is **[?]**. Do not add a guessed entry.

**Thermal [V]:** vendor ACPM TMU sources are `kernel/drivers/thermal/samsung/exynos_acpm_tmu.c`, `exynos_acpm_tmu.h` and `exynos_tmu_v2.c`; the ACPM TMU channel is 9 (poll 1, qlen 10, ordinary ring) per section 10. Message format not read yet.

**Updated blocker list (replaces the five in section 11):**
1. TZ contract: read `exynos_pd_el3.c` (SMC ID and argument layout).
2. Our variant's `embedded_g3d_off` / `embedded_g3d_status`, and whether any other PD (sysreg `0x18420000`, DRCG enable at `+0x104` seen in the evt0 system sequence) must be set.
3. Power-domain implementation: a small custom genpd/driver replaying the sequence above, since mainline Exynos pmdomain cannot; direct `/dev/mem` replay is **not** acceptable (earlier probing caused a kernel panic).
4. G3D clock/voltage via ACPM id 11, untested; plus `fvmap.c` ASV/voltage behavior.
5. Temperature: read ACPM TMU (channel 9) before any GPU or sustained CPU load; vendor throttles from about 65 C.
6. G3D S2MPU window (subsystem index 10) and SysMMU/IOMMU usage; not the Wi-Fi window.
7. Panfrost: G78 model entry, `0x9202` matching, feature/issue data, Mesa support.
8. Display/KMS path, as before.

**Next read-only checks:**
- `exynos-pd_el3.c` lines 1-60 and `exynos-el3_mon.h`.
- Non-evt0 `embedded_g3d_off` and `embedded_g3d_status` from `cal-if/exynos2100/flexpmu_cal_local_exynos2100.h`.
- `exynos_acpm_tmu.c` message layout.
- `panfrost_model_eq()` and the `hw_features_*` / `hw_issues_*` definitions.
- G3D sysmmu and S2MPU usage under `kernel/drivers/gpu/arm/bv_r38p0` and the `exynos/` backend.

### 11.2 TZ SMC contract, G3D off sequence, TMU message layout (2026-10-16 12:15)

**TZ call [V]** (`kernel/drivers/soc/samsung/exynos-pd_el3.c`): `exynos_pd_tz_restore(addr)` = `arm_smccc_smc(SMC_CMD_PREAPRE_PD_ONOFF = 0x82000410, EXYNOS_WAKEUP_PD_DOWN = 1, addr, RUNTIME_PM_TZPC_GROUP = 2, 0,0,0,0)`; non-zero `res.a0` is returned as error, otherwise `exynos_pd_restore_s2mpu(res.a1)`. `exynos_pd_tz_save` is the same with `EXYNOS_GET_IN_PD_DOWN = 0` and `exynos_pd_backup_s2mpu(res.a1)`. For G3D `addr = 0x18410204` (`need_smc`). Our `linux/` has only the `SMC_CMD_PREAPRE_PD_ONOFF` define (`exynos-smc.h:45`); no `exynos_pd_tz_*` and no `exynos_pd_*_s2mpu`. The S2MPU backup/restore body has NOT been read yet (first grep anchored wrongly). Not called from Linux: whether the monitor accepts it from our boot chain is **[?]**.

**Our variant's G3D off sequence [V]** (`cal-if/exynos2100/`): PMU `0x15860000+0x2300` bit0=0; wait `+0x2304` bit0==0; `0x18400000+0x600` and `+0x630` bit4=0; `0x1a330000+0x100` bit4=0; `0x1a330000+0x104`=`0x10000001`. Vendor `pmucal_local_disable()` runs the TZ save before it. Status = read `+0x2304` bit0.

**TMU over ACPM channel 9 [V]** (`exynos_acpm_tmu.h/.c`): 16-byte message. Request: word1 byte0 `type`, byte2 `tzid` (READ_TEMP = 0x02, INIT = 0x01), other words 0. Response: word1 byte1 `ret` (s8, negative = error: 2 ERR_REQ_TYPE, 3 ERR_TZ_ID, 4 ERR_TEMP, 5 ERR_APM_IRQ, 6 ERR_APM_DIVIDER), byte2 `tzid`, byte3 `temp` (u8; degrees C presumed, offset not confirmed); word2 byte0 `stat`. Android zone order BIG 0, MID 1, LITTLE 2, G3D 3, ISP 4, NPU 5, CP 6 is the likely tzid order **[I]**. Plan: read-only probe of ids 0-7 through the mainline transport (channel 9 is an ordinary polled ring), no INIT first.

**Panfrost [V]:** `panfrost_model_eq()` -> `panfrost_model_cmp()` in `panfrost_device.h`; body not read. Whether `0x9202` can match anything is [?]; still no G78 entry.

### 11.3 Panfrost ID matching, TMU sensor ids, S2MPU symbols (2026-10-16 12:20)

**Panfrost ID match [V, current tree]:** `panfrost_model_cmp()` (`panfrost_device.h:230`) does `match_id = features.id; if (match_id & 0xf000) match_id &= 0xf00f; return match_id - id;`. With the vendor-reported `0x9202`, the masked value is `0x9002` (standard Mali-G78), so a `GPU_MODEL(g78, 0x9002, ...)` entry would match **[I: assumes the vendor `gpu_model` value is the raw `GPU_ID >> 16`; unconfirmed]**. It still needs `hw_features_g78` / `hw_issues_g78` data (only g31/g57 exist) taken from vendor/Arm sources, not copied from G57 blindly. `CONFIG_DRM_PANFROST` is still off.

**TMU sensors [V, live.dts]:** `samsung,exynos-tmu-v2` nodes carry `id` 0..6: 0x10090000 hosts ids 0, 1 (`tmu_name = "MID"`), 2 and 4; 0x100a0000 hosts ids 3 and 5; 0x100b0000 hosts id 6. Only MID's name was printed; other names unconfirmed. The ACPM `tzid` is the DT thermal-zone index (`exynos_acpm_tmu.c` comment). The vendor sender is `acpm_ipc_send_data(acpm_tmu_ch_num, ...)` with `response = true`, no indirection, on channel 9 (`acpm_tmu { acpm-ipc-channel = <0x09>; }`).

**S2MPU PD symbols [V]:** `exynos_pd_backup_s2mpu()` is at `kernel/drivers/soc/samsung/exynos-s2mpu.c:502`, `exynos_pd_restore_s2mpu()` at `:522` (declared `exynos-s2mpu.h:176-177`). Bodies not yet read.

### 11.4 S2MPU PD hvc, TMU sensor names, vendor G78 = tODx (2026-10-16 12:25)

**S2MPU half of the TZ call [V]** (`exynos-s2mpu.c:502-540`): after the SMC, `exynos_pd_backup_s2mpu(pd)` / `exynos_pd_restore_s2mpu(pd)` (`pd` = SMC `res.a1`) return 0 immediately if `has_s2mpu(pd)` is false, else call `exynos_hvc(HVC_FID_BACKUP_RESTORE_S2MPU, EXYNOS_PD_S2MPU_BACKUP/RESTORE, pd, 0, 0)`; `ERROR_NO_S2MPU_IN_BLOCK` is treated as success with a warning. This re-applies hypervisor-held S2MPU state for the power domain; it is not a window we define. `has_s2mpu()` body and whether our `linux/` has `HVC_FID_BACKUP_RESTORE_S2MPU` / `EXYNOS_PD_S2MPU_*` are **[?]**. Whether G3D has an S2MPU at all is **[?]** (the vendor DDK has no S2MPU/SysMMU references; S2MPU subsystem name "G3D" exists, index 10).

**TMU sensor names [V, live.dts `samsung,exynos-tmu-v2`]:** id 0 BIG, 1 MID, 2 LITTLE, 3 G3D (`0x100a0000`), 4 ISP, 5 NPU (`0x100a0000`), 6 CP (`0x100b0000`); ids 0,1,2,4 share `0x10090000`. Matches Android's zone order. ACPM `tzid` == this DT id is **[I]** until probed.

**Vendor G78 [V]:** `GPU_ID2_PRODUCT_TODX` in `bv_r38p0/mali_kbase_hw.c` (features `base_hw_features_tODx`, issues `base_hw_issues_tODx_r0p0`; version table lines 214-221 lists r0p0 and minors 4, 5 for the first entry). Whether r0p1 (our chip) is in the table or falls through was hidden by a filtered grep **[?]**. A Panfrost `g78` entry must be derived from these lists, not G57.

### 11.5 Vendor G78 (tODx) data, S2MPU bitmap, TMU request encoding (2026-10-16 12:30)

**S2MPU [V]:** `has_s2mpu(pd)` = `(s2mpu_pd_bitmap & BIT_ULL_MASK(pd)) != 0` (`exynos-s2mpu.c:287`); where the bitmap is filled and whether G3D's bit is set is **[?]**. Our `linux/include/soc/samsung/exynos-hvc.h` has `HVC_FID_BACKUP_RESTORE_S2MPU` (+0x108) and `ERROR_NO_S2MPU_IN_BLOCK` (0x2003); `EXYNOS_PD_S2MPU_BACKUP/RESTORE` (0/1) exist only in the vendor `exynos-s2mpu.h`.

**Vendor G78 = `GPU_ID2_PRODUCT_TODX` [V]** (`bv_r38p0`): issues `base_hw_issues_tODx_r0p0` = 9435, TSIX_2033, TTRX_1337, GPU2019_3212, GPU2019_3878, GPU2019_3901. Features `base_hw_features_tODx` = FLUSH_REDUCTION, PROTECTED_DEBUG_MODE, L2_CONFIG, CLEAN_ONLY_SAFE. Version table lists r0p0 variants only ((0,0,0), (0,0,4), (0,0,5)); handling of our r0p1 **[?]**. These are DDK enum names, not Panfrost bit names; mapping to `hw_features_g78`/`hw_issues_g78` is not done.

**TMU request encoding [I from struct layout]:** `cmd[0] = 0`, `cmd[1] = 0x02 | (tzid << 16)`, `cmd[2] = cmd[3] = 0`, response expected. Reply: `rxd[1]` byte1 `ret` (s8), byte2 `tzid`, byte3 `temp` (u8); `rxd[2]` byte0 `stat`. Client API: `acpm_set_xfer(&xfer, cmd, 4, chan, true)` + `acpm_do_xfer(handle, &xfer)`. Probe of tzid 0-7 on channel 9, no INIT, not yet written.

### 11.6 TMU temperature source works; CPU thermal test (2026-10-16 12:35)

**TMU read [B]:** a read-only probe in the master `t2s_acpm_rtc.c` (backup `.pre-tmu`) calls mainline `ops->tmu.read_temp(handle, 9, tz, &t)` for tz 0-7, no `TMU_IPC_INIT`, and exposes `/sys/kernel/debug/t2s-tmu/temp` (mount debugfs first). Results: tz 0 BIG, 1 MID, 2 LITTLE, 3 G3D, 4 ISP, 5 NPU, 6 CP all `ret 0` with plausible degrees C (33-37 at boot, 37-41 about 10 minutes later); tz 7 returns `ret -5` (invalid id, end of list). The order matches Android's thermal zones and the DT TMU ids. All eight reads take about 11 ms. Channel 9 is an ordinary polled ring, so no custom transport is involved. Build: `step29.sh` copies the master file; `strings -a Image | grep -c t2s-tmu` gave 2.

**Thermal test 1 [B]:** all 8 cores loaded (`taskset` busy loops) at the 2026-10-16 boot defaults (A55 1794, A78 2080, X1 2080 MHz). Start 39 C; first sample at t+5s was BIG 67, MID 68, LITTLE 66, G3D 51 (G3D has no load, heat-soak). Abort at 65 C fired. About 5 C/s rise. Those defaults are NOT safe for sustained multi-core load without a throttle, and nothing in the kernel throttles. Android's trips start at 65 C (zones 0/1/3) and 76 C (LITTLE).

**Thermal test 2 [B]:** same load, 30 s, clocks set by debugfs to A55 1066000, A78 1040000, X1 1040000. Start 39 C; max 45 (t+2s), 47 (t+8s), 49 (t+14s), 50 (t+24..28s), flattening; no abort at the 60 C limit. 30 s is not steady state; a longer run is still needed. These clocks are close to the bootloader OPPs.

**Decision:** boot default lowered to `{ 1066000, 1040000, 1040000 }` (backup `t2s_acpm_rtc.c.pre-lowboot`). Higher clocks need a throttle first.

**Next:** (1) 120 s all-core run at these clocks, abort 60 C. (2) A small polling thermal governor: read tz 0-3 about every 100-200 ms via `ops->tmu.read_temp`, step `dvfs.set_rate` down above a threshold and back up with hysteresis; both calls are proven. (3) GPU stays paused until that exists (G3D heats from the CPUs). GPU open items are as in 11.1-11.5: power-domain driver replaying the PMU/CMU sequence plus the TZ SMC (`0x82000410`), ACPM clock id 11 (untried), Panfrost G78 entry (ID masks to `0x9002`).

### 11.7 120 s thermal pass and polling thermal governor (2026-10-16 12:45)

**Thermal test 3 [B]:** boot default `{ 1066000, 1040000, 1040000 }` (log: `t2s-dvfs: boot default id 2/3/4 ... ret 0`), all 8 cores loaded for 120 s, abort limit 60 C. Start 42-45 C. Max temperature: 50 (t+5s), 52 (t+10s), 53 (t+40s), 54 (t+80s to t+115s); 51 C five seconds after the load stopped. No abort. About 6 C below the abort line and 11 C below Android's first trip (65 C). This default is safe for sustained all-core load without a throttle. It supersedes the 1794/2080/2080 boot default text in section 10 and in the executive summary. G3D rose from about 41 to 51 C under CPU-only load in test 1 (heat soak).

**Governor patch [built and tested, results in 11.8]:** added to the master `~/s21/t2s_acpm_rtc.c` (backup `.pre-gov`), inserted before `t2s_rtc_probe`, started by `t2s_gov_dbg_init()` after `t2s_tmu_dbg_init()`. Design: a 100 ms delayed work reads tz 0-3 via `ops->tmu.read_temp(handle, 9, tz, &t)` and takes the hottest. A shared level 0-4 selects a clock per cluster (A55 1066/1274/1482/1690/1794, A78 and X1 1040/1248/1456/1664/2080 MHz, all in the existing allow-lists). At or above 58 C it steps down one level per tick; at or above 65 C, or on any failed read, it goes straight to level 0; at or below 52 C it steps up one level after 10 consecutive cool ticks (about 1 s); 53-57 C holds. Both `read_temp` and `set_rate` take the `t2s_dvfs_lock` mutex used by the debugfs controls. Off by default: `/sys/kernel/debug/t2s-gov/ctl` accepts `on`, `off` (also drops to level 0) and `max N` (0-4 cap); `/sys/kernel/debug/t2s-gov/status` prints `on/level/max/tmax/khz`. Level 0 equals the boot default. Not yet verified that the 58 C step-down reacts fast enough at the 5 C/s rise seen at top clocks (test 1), so the first test is capped with `max 2`.

**Test plan:** boot the new image, `echo "max 2" > ctl; echo on > ctl`, 120 s all-core load, watch `status` every 5 s, abort at 66 C. If tmax stays below about 60 C, raise `max` one step at a time. Only after a clean `max 4` run consider enabling it by default.

**GPU:** still paused; see 11.1-11.5 for the open list.

### 11.8 Thermal governor test result (2026-10-16 12:50)

**Test 4 [B]:** image with the 11.7 governor, `echo "max 2" > /sys/kernel/debug/t2s-gov/ctl; echo on > .../ctl`, then all 8 cores loaded for 120 s, abort limit 66 C. `status` printed every 5 s (it shows the last 100 ms tick's hottest of tz 0-3, so peaks between prints are not seen). Start temperature was not recorded (first `status` read before the first poll showed `tmax 0`).

| t | level | tmax C | khz (A55/A78/X1) |
|---|---|---|---|
| 5 s | 2 | 57 | 1482000/1456000/1456000 |
| 10-20 s | 1 | 56-57 | 1274000/1248000/1248000 |
| 25-115 s | 0 | 55-56 | 1066000/1040000/1040000 |
| 120 s (load ended) | 0 | 53 | |

No abort. `dmesg | grep -c 't2s-gov: level'` = 4 (0>1>2>1>0), so no oscillation. Highest sampled temperature 57 C, 8 C below the 65 C critical limit. Level 0 is not a cool state: under this load it already sits at 54-56 C, inside the hold band (53-57 C), so the governor never stepped up again after the first minute.

**Conclusions:**
- Works as a safety net: it reaches level 2 within about 5 s when cool, backs off at 58 C, and holds. Bursts get higher clocks, sustained all-core load converges to the static boot default.
- With the current thresholds (HOT 58, COOL 52, CRIT 65) sustained load cannot hold more than level 0, because level 0 itself plateaus above COOL.
- Not yet tested: `max 3` / `max 4`, idle behaviour (cooling back to 40 C and ramping up), a failed-read fail-safe, the G3D zone under load.
- Still default off; `t2s_boot_khz` stays `{ 1066000, 1040000, 1040000 }`.

**Next options (not done):** make HOT/COOL/CRIT debugfs-tunable so thresholds can be tested without a rebuild (candidate HOT 62, COOL 57, CRIT 65, matching Android's first trip at 65 C), then repeat the 120 s test at `max 2`, `3`, `4`. Then decide whether to enable the governor at boot. The same sensor path and ladder are the intended safety net for GPU clocks; GPU bring-up is otherwise unchanged from 11.1-11.5.

### 11.9 pmucal location, delay unit, S2MPU bitmap source, our DTS (2026-10-16)

Legend as in 11.1.

**pmucal sources [V]:** they are in `kernel/drivers/soc/samsung/cal-if/` (`pmucal_rae.c`, `pmucal_local.c`, `pmucal_common.h`), not `pmu-cal/`. The G3D sequences are in `cal-if/exynos2100/flexpmu_cal_local_exynos2100.h` (`embedded_g3d_on/save/off/status` at lines 847-871; PD list entry `PD_EMBEDDED_G3D` at 2401).

**Delay unit [V]:** `PMUCAL_DELAY` executes `udelay(value)` (`pmucal_rae.c:421` and `:518`), so the `0x118` step in `embedded_g3d_on` is **280 us** (the evt0 variant's `0xC8` would be 200 us; not our variant). Descriptor field order is `(type, name, base_pa, offset, mask, value, cond_base_pa, cond_offset, cond_mask, cond_value)`.

**S2MPU PD bitmap [V]:** `s2mpu_pd_bitmap` is not a static table. `exynos_pd_get_s2mpu_bitmap()` fills it once at init with `exynos_hvc(HVC_FID_GET_S2MPU_PD_BITMAP, 0,0,0,0)`; `HVC_UNK` (-1) leaves it 0. Whether G3D has an S2MPU is therefore runtime data from the hypervisor **[?]**. Our `linux/include/soc/samsung/exynos-hvc.h` defines `HVC_FID_GET_S2MPU_PD_BITMAP` (+0x109), `HVC_FID_BACKUP_RESTORE_S2MPU` (+0x108) and `HVC_UNK`, and the HVC path already works (Wi-Fi `SET_S2MPU`). The `pd` argument passed to `has_s2mpu()` is the SMC's `res.a1` (11.4), not the CAL index 9. A read-only way to answer this is to call the bitmap HVC once and log it **[proposed, not done]**.

**Our DTS [V]** (`~/s21/exynos2100-t2s-firstlight-v29.dts`; the `linux/` tree has no S21 DTS, an earlier recursive grep over `~/s21` only matched backups/scripts): `pmu_system_controller: system-controller@15860000` (`samsung,exynos2100-pmu`, `syscon`, 0x10000 long) exists and is used by the watchdog and reboot/poweroff nodes via regmap, plus the vendor-style `exynos_pmu_if` node. There is **no** node for CMU_TOP `0x1a330000` (only a comment mentions it), CMU_G3D `0x18400000`, the TZ block `0x18410000`, sysreg_g3d `0x18420000` or the GPU `0x18500000`. `linux/drivers/clk/samsung` has no Exynos2100 CMU driver. So a custom driver can `ioremap` those blocks without clashing with another claim **[I: current v29 DTS only; recheck if the DTS changes]**; PMU writes can go through the existing regmap.

**Enable ordering [V]** (`pmucal_local.c`, `pmucal_local_enable()`): (1) run the `on` sequence, abort on error (and print `STATE`/`IN` at `status offset + 0x4` / `+ 0x20`); (2) if `need_smc` is set, `exynos_pd_tz_restore(need_smc)`, abort on error; (3) `pmucal_rae_restore_seq()` over the `save` list. The PD driver `exynos-pd.c` reads `need_smc` (calls `cal_pd_set_smc_id`) and `cmu_id` (used by `exynos_pd_lookup_cmu_id`; nothing else seen in the grep) **[I: cmu_id is only a lookup key]**.

### 11.10 pmucal op bodies, exact G3D sequences, probe plan (2026-10-16)

**Op semantics [V]** (`pmucal_rae.c`):
- `PMUCAL_WRITE`: if `mask == 0xffffffff`, a plain 32-bit write of `value`; otherwise read-modify-write `(old & ~mask) | (value & mask)`. (A `base_pa == 0x19C20000` special case goes through SMC `SFR_W`; it does not apply to any G3D block.)
- `PMUCAL_SET_BIT_ATOMIC` / `PMUCAL_CLR_BIT_ATOMIC` (`:190` / `:198`): **mask is ignored.** They write `value` (no read) to the PMU_ALIVE alias `base + (offset | 0xc000)` (set) or `base + (offset | 0x8000)` (clear), and silently return if `offset > 0x3fff`. The "atomic set bit 1" step is therefore a **plain write of `0x2` to `0x15860000 + 0xe320`** (`0x2320 | 0xc000`), not a read-modify-write on `0x2320`.
- `PMUCAL_WAIT`: poll `(read(base + offset) & mask) == value` in 1 us steps; timeout after 200000 iterations (about 200 ms or more) and returns `-ETIMEDOUT`. (`WRITE_WAIT` reads `offset + 4`; not used here.)
- `PMUCAL_READ` is a plain read.

**`embedded_g3d_on` in full, our variant [V]** (replaces the order in 11.1; steps 1-2 and the delay were read earlier, lines 848-849/853 were not re-printed this pass):
1. `0x1a330000+0x104` = `0x30000003` (PLL_CON1_PLL_G3D, plain write)
2. `0x1a330000+0x100` bit 4 = 1 (RMW)
3. `0x18400000+0x600` bit 4 = 1 (RMW, CMU_G3D SHADER_USER mux)
4. `0x18400000+0x630` bit 4 = 1 (RMW, BUSD_USER mux)
5. write `0x2` to `0x15860000+0xe320` (atomic set alias of `EMBEDDED_G3D_OUT` `+0x2320`)
6. `udelay(280)`
7. `0x15860000+0x2300` bit 0 = 1 (RMW, `EMBEDDED_G3D_CONFIGURATION`)
8. wait `0x15860000+0x2304` bit 0 == 1 (`EMBEDDED_G3D_STATUS`)
9. then `exynos_pd_tz_restore(0x18410204)` (11.2), then the `save` list.

**`embedded_g3d_off` and `status` [V]:** off = `+0x2300` bit 0 = 0; wait `+0x2304` bit 0 == 0; `0x18400000+0x600` and `+0x630` bit 4 = 0; then the CMU_TOP PLL steps (`+0x100` bit 4 = 0, `+0x104` = `0x10000001`; lines 866-868 not re-printed, content as in 11.2). Status = read `+0x2304` bit 0. The vendor runs the TZ save before the off sequence. `embedded_g3d_save` is declared at line 858; its body was not printed, and only 2 unprinted lines separate it from `embedded_g3d_off` (861), so it is probably empty **[I]**.

**Still unknown [?]:** (a) whether the EL3 monitor accepts `0x82000410` from our boot chain and what `res.a1` returns; (b) whether G3D has an S2MPU bit (the bitmap HVC); (c) the contents of the `save` list; (d) whether the GPU's own registers (`0x18500000`) are readable right after step 8 without ITMON, and whether anything else (sysreg `0x18420000`, DRCG) must be set first.

**Probe plan [proposed, nothing built]**, staged so each step is read-only until proven, one change per image, in the master module like the DVFS/TMU experiments, with debugfs triggers:
1. Read-only: log `exynos_hvc(HVC_FID_GET_S2MPU_PD_BITMAP)` and read PMU `+0x2300` / `+0x2304` through the existing regmap (no writes). Read TMU tz 3 (G3D) for a baseline.
2. One-shot power-on from debugfs, abort on any `WAIT` timeout, mirroring `pmucal_local_enable()` order: steps 1-8, then the TZ SMC (print `res.a0`, `res.a1`; on non-zero `a0` stop). The CMU_TOP/CMU_G3D registers need a dedicated `ioremap`, and the PMU step 5 needs a regmap write at `0xe320` (inside the 0x10000 syscon window).
3. Only if step 2 returns cleanly: read `GPU_ID` at `0x18500000`; expect it to decode to `0x9202` (Panfrost-masked `0x9002`, 11.3). Power off with the vendor off sequence afterwards.
4. Check tz 3 (G3D) before and after, with the CPU governor off (CPU clocks are the known heat source).

Nothing in steps 2-3 should be attempted before step 1 is reviewed; earlier unsafe register probing caused a kernel panic, so the sequence is replayed exactly as read from the vendor source with no guessed registers.

### 11.11 G3D read-only probes on hardware: domain and clocks already on (2026-10-16)

Patches `patch_g3d1.py` (backup `t2s_acpm_rtc.c.pre-g3d1`) and `patch_g3d1b.py` (backup `*.pre-g3d1b`) add debugfs `/sys/kernel/debug/t2s-g3d/probe` and `/sys/kernel/debug/t2s-g3d/cmu` to the master module. Both only read: the HVC bitmap call, PMU regmap reads at `+0x2300/+0x2304`, and four `ioremap`+`readl` reads of CMU registers. No writes. Test commands: `mount -t debugfs none /sys/kernel/debug; cat t2s-g3d/cmu; cat t2s-g3d/probe; cat t2s-tmu/temp`.

**Results [B]** (Linux boot, no GPU access, idle):

| Register | Value | Matches vendor on-sequence? |
|---|---|---|
| PMU `+0x2300` EMBEDDED_G3D_CONFIGURATION | `0x00000001` | bit 0 = 1, as after step 7 |
| PMU `+0x2304` EMBEDDED_G3D_STATUS | `0x00000001` | bit 0 = 1, as after step 8 |
| CMU_TOP `+0x100` PLL_CON0_PLL_G3D | `0x00000010` | bit 4 = 1, as step 2 |
| CMU_TOP `+0x104` PLL_CON1_PLL_G3D | `0x30000003` | exact value written by step 1 |
| CMU_G3D `+0x600` SHADER_USER mux | `0x00000010` | bit 4 = 1, as step 3 |
| CMU_G3D `+0x630` BUSD_USER mux | `0x00000010` | bit 4 = 1, as step 4 |

`s2mpu_pd_bitmap` (HVC `GET_S2MPU_PD_BITMAP`, +0x109) = `0x18e1c00079ed5`; set bits 0, 2, 4, 6, 7, 9, 10, 11, 12, 15, 16, 17, 18, 34, 35, 36, 41, 42, 43, 47, 48. **Bit 9 is set**; G3D is CAL PD index 9, so G3D probably has an S2MPU **[I: depends on the SMC `res.a1` numbering matching the CAL index]**. TMU after the reads: tz 0-6 = 43/43/43/46(G3D)/41/43/43 C, tz 7 `-5` (end of list). No fault was reported with these reads; `dmesg` was not captured, so check it next time.

**Conclusions:**
- The bootloader (or earlier firmware) already ran the G3D power-on and clock steps; every register we read equals what `embedded_g3d_on` would leave. The planned debugfs one-shot power-on (11.10 step 2) is **not needed to proceed** and is deferred: replaying it on a powered domain only adds risk. It remains the reference for later power management.
- Not proven by these reads: that the TZ/DTZPC restore (`need_smc` `0x18410204`) state is valid, that sysreg_g3d (`0x18420000`) needs nothing, or that the GPU's own bus accessibility holds. Whether the bootloader's power-on included the TZ restore is **[?]**.
- The G3D thermal zone (tz 3) reads 5 C above the CPU zones while idle; baseline to compare against.

### 11.12 Single `GPU_ID` read: plan (2026-10-16; executed, result in 11.13)

One 32-bit read at `0x18500000` offset 0 via `ioremap(0x18500000, 0x1000)` behind its own debugfs file `t2s-g3d/gpuid`, run by hand only. Expected [I]: `0x92020010` (product `0x9202`, version major 0 / minor 1 for r0p1, status 0), consistent with Android's `0x9202` and r0p1 (11.1) and with Panfrost's masking to `0x9002` (11.3). The other GPU_CONTROL offsets (features, present masks) are **not** used until verified in the tree's `panfrost_regs.h` (no guessed offsets). A bus fault here would panic the board, so keep the previous `Image` and `t2s_acpm_rtc.c.pre-g3d1c` ready. Afterwards: verify offsets from `panfrost_regs.h`, read the feature/present registers, then plan interrupts (JOB/MMU/GPU, SPI 339/340/338) and a power-management story.

### 11.13 GPU_ID read works on Linux (2026-10-16)

`patch_g3d1c.py` (backup `t2s_acpm_rtc.c.pre-g3d1c`) adds `/sys/kernel/debug/t2s-g3d/gpuid`: one `readl` at `0x18500000` offset 0 via `ioremap`. **Result [B]:** `GPU_ID (0x18500000+0x0): ret 0 val 0x92020010`, decoded `product 0x9202, major 0, minor 1, status 0`. This equals the prediction in 11.12 and matches Android (`Mali-G78 14 cores r0p1 0x9202`, 11.1). No fault or panic; `dmesg` was not captured with this run **[?]**.

**Conclusions:**
- First proof that the G3D block is reachable from our kernel: the bootloader-provided power/clock state (11.11) is sufficient for register access, with no TZ call from us. Whether the TZ restore (`need_smc`) matters for job execution or MMU use is still **[?]**.
- Panfrost-masked ID is `0x9002` (`0x9202 & 0xf00f`, 11.3), so a `GPU_MODEL(g78, 0x9002, ...)` entry would match **[I]**; feature/issue data for it are still not written.
- Still unproven: any other GPU register, interrupts, the GPU MMU, DMA through S2MPU (bitmap bit 9 is set, 11.11), clock change, voltage, rendering.

**Next [proposed] (steps 1-3 done in 11.14):** (1) verify the GPU_CONTROL register offsets in `linux/drivers/gpu/drm/panfrost/panfrost_regs.h` before reading anything beyond offset 0 (no guessed offsets); (2) read-only feature/present registers (`SHADER_PRESENT`, `TILER_PRESENT`, `L2_PRESENT`, `*_FEATURES`) and compare with 14 cores; (3) read `GPU_STATUS` and `GPU_IRQ_RAWSTAT` before any write; (4) only then a Panfrost `g78` entry and a DT node.

### 11.14 GPU_CONTROL register dump on Linux (2026-10-16)

`patch_g3d1d.py` (backup `t2s_acpm_rtc.c.pre-g3d1d`) adds `/sys/kernel/debug/t2s-g3d/regs`: 23 read-only 32-bit reads in one `ioremap` of `0x18500000` (size `0x1000`). All offsets are in the GPU_CONTROL block, 32-bit aligned and below `0x1000`; they were printed from this tree's `panfrost_regs.h`, not guessed. Run by hand only: `mount -t debugfs none /sys/kernel/debug; cat /sys/kernel/debug/t2s-g3d/regs; dmesg | tail -40`. Before flashing, `rm -f Image` so a stale image cannot pass the sanity check, and keep the previous `Image` as fallback (a fault here would panic the board). Sanity checks used: `grep -a -c 't2s_g3d_regs' linux/drivers/firmware/t2s_acpm_rtc.c` (expect >= 2), `strings -a Image | grep -c 't2s-g3d'`.

**[B] Values:**

| Register | Value |
|---|---|
| GPU_ID | `0x92020010` |
| L2_FEATURES | `0x07120206` |
| CORE_FEATURES | `0x0` |
| TILER_FEATURES | `0x809` |
| MEM_FEATURES | `0x301` |
| MMU_FEATURES | `0x2830` |
| AS_PRESENT | `0xff` |
| JS_PRESENT | `0x7` |
| GPU_INT_RAWSTAT | `0x100` |
| GPU_INT_MASK | `0x0` |
| GPU_STATUS (+0x34) | `0x0` |
| GPU_FAULT_STATUS | `0x0` |
| MAX_THREADS | `0x400` |
| MAX_WORKGROUP_SIZE | `0x200` |
| MAX_BARRIER_SIZE | `0x200` |
| THREAD_FEATURES | `0x48000` |
| SHADER_PRESENT | `0x00ee0cee` (popcount 14, non-contiguous) |
| TILER_PRESENT | `0x1` |
| SHADER_READY / TILER_READY / L2_READY | all `0x0` |

No fault, ITMON or panic observed; `dmesg | tail -40` showed only systemd debug noise. The targeted check `dmesg | grep -iE 'itmon|serror|fault|oops|panic'` (expect nothing) was suggested but its output was not captured **[?]**.

**[B] Verified in this tree** (`grep -nE 'GPU_IRQ_|GPU_CMD_' panfrost_regs.h`): `GPU_IRQ_FAULT` bit 0, `GPU_IRQ_MULTIPLE_FAULT` bit 7, **`GPU_IRQ_RESET_COMPLETED` bit 8**, `GPU_IRQ_POWER_CHANGED` bit 9, `GPU_IRQ_POWER_CHANGED_ALL` bit 10, `GPU_IRQ_PERFCNT_SAMPLE_COMPLETED` bit 16, `GPU_IRQ_CLEAN_CACHES_COMPLETED` bit 17. Commands: `SOFT_RESET` 0x01, `HARD_RESET` 0x02, `PERFCNT_CLEAR` 0x03, `PERFCNT_SAMPLE` 0x04, `CYCLE_COUNT_START` 0x05, `CYCLE_COUNT_STOP` 0x06, `CLEAN_CACHES` 0x07, `CLEAN_INV_CACHES` 0x08. So `RAWSTAT 0x100` is `RESET_COMPLETED` only, a leftover from the bootloader's GPU reset **[I: that the bootloader caused it]**, and it is not a fault.

**[I] Decode** (field layouts from memory of the Mali/kbase register format; **not yet checked against this tree's headers or the vendor source**):

- **Shader cores:** `0x00ee0cee` has set bits 1-3, 5-7, 10-11, 17-19, 21-23 = 6 + 2 + 6 = 14 cores, matching Android's 14 (11.1). The mask is non-contiguous, so a driver must use the mask, not "cores 0..13". `TILER_PRESENT` = 1 (one tiler).
- **Job slots / AS:** `JS_PRESENT 0x7` = 3 job slots; `AS_PRESENT 0xff` = 8 address spaces.
- **MMU:** `MMU_FEATURES 0x2830` = 48-bit VA, 40-bit PA.
- **Memory:** `MEM_FEATURES 0x301`: bits 11:8 = 3, 4 L2 slices. `L2_FEATURES 0x07120206`: 64 B line, 128-bit bus, 2^18 B cache per slice.
- **Tiler:** `TILER_FEATURES 0x809`: bin size 2^9, 8 hierarchy levels.
- **Threads:** max 1024 threads, 512 workgroup, 512 barrier; `THREAD_FEATURES 0x48000`.
- **Power state:** `SHADER/TILER/L2_READY` = 0 means the units are present but powered down inside the GPU, while the G3D domain itself is on (11.11). `GPU_STATUS 0` = idle, `FAULT_STATUS 0` = no fault latched.

**Not read:** `L2_PRESENT` / `STACK_PRESENT` (offsets not yet printed), `COHERENCY_FEATURES`, JOB and MMU register blocks. **Still zero writes to the GPU.**

**Conclusions:**
- The GPU_CONTROL block is stable and readable on the bootloader's power/clock state; presence data agree with Android (14 cores, r0p1).
- Core-level power (`PWRON` for shader/tiler/L2) has not happened. The first GPU writes (soft/hard reset, `*_PWRON`) are expected to come from Panfrost itself, not from our debugfs code.
- The data for a `hw_features_g78` entry (`*_FEATURES`, `AS_PRESENT`, `JS_PRESENT`) is now in hand; `hw_issues_g78` must come from the vendor list (11.5).

### 11.15 Next: Panfrost G78 entry and the S2MPU blocker (2026-10-16, plan, nothing run)

Two blockers before anything writes to the GPU:

1. **`hw_features_g78` / `hw_issues_g78`:** map from the vendor tODx lists (11.5), **not** from G57. Masked ID `0x9002` (`0x9202 & 0xf00f`, 11.3) should select a `GPU_MODEL(g78, 0x9002, ...)` entry **[I]**. Bits in the issues list must be understood individually before being enabled.
2. **S2MPU window for G3D** (subsystem index 10, 11.5): PD bitmap bit 9 is set (11.11), so job and MMU DMA will likely fault until a window is open **[I]**. The Wi-Fi approach (a fixed window plus `t2s,open-*`, 9.9) will not carry over directly because the GPU needs broad access.

**Read-only source block (run before drafting the patch):**

```sh
cd ~/s21
P=linux/drivers/gpu/drm/panfrost
echo '=== features enum + g57 lists ==='
grep -nE 'enum panfrost_hw_feature|enum panfrost_hw_issue|HW_FEATURE_|HW_ISSUE_' $P/panfrost_features.h | head -80
sed -n 95,130p $P/panfrost_features.h
sed -n 255,275p $P/panfrost_issues.h
echo '=== gpu_models + model macro ==='
grep -nE 'GPU_MODEL|gpu_models' $P/panfrost_gpu.c | head -30
echo '=== vendor tODx issue meanings ==='
grep -rnE 'TSIX_2033|TTRX_1337|GPU2019_3212|GPU2019_3878|GPU2019_3901|9435' $P/panfrost_issues.h
echo '=== vendor: which GPU DT props set coherency/quirks ==='
grep -nE 'SHADER_CONFIG|TILER_CONFIG|L2_MMU_CONFIG|JM_CONFIG' $P/panfrost_gpu.c | head -20
```

**Planned patch (`patch_g78.py`; since written and applied, see 11.16 and 11.17):** Panfrost model entry; DT node `18500000.mali` with interrupts SPI 339/340/338 (job/mmu/gpu; mapping to be confirmed against the vendor DT, 11.1); `CONFIG_DRM_PANFROST` (currently off). Plus a separate plan for the G3D S2MPU window. Keep the rules: no guessed offsets, one minimal change per test, previous `Image` kept as fallback.

### 11.16 Vendor tODx data vs Panfrost, `patch_g78.py` (2026-10-16)

**Vendor [V]** (`kernel/drivers/gpu/arm/bv_r38p0`): `base_hw_features_tODx` = FLUSH_REDUCTION, PROTECTED_DEBUG_MODE, L2_CONFIG, CLEAN_ONLY_SAFE. `base_hw_issues_tODx_r0p0` = 9435, TSIX_2033, TTRX_1337, GPU2019_3212, GPU2019_3878, GPU2019_3901. Version table for TODX (and LODX) lists (0,0,0), (0,0,4), (0,0,5), all with the same issues list; **r0p1 (our chip) is not listed, fallback behaviour not read [?]**. The vendor lists look like deltas on top of features kbase r38 treats as universal **[I]**: `tGRx` is the same list plus `CORE_FEATURES`.

**Panfrost tree [V]:** no G78 model; g57 at `0x9001`/`0x9003`/`0x9093`, so `0x9002` is free. Model match masks IDs with `0xf000` set to `0xf00f` **[I from 11.3]**. `HW_ISSUE_9435` is in `hw_issues_all` (applies to every model), so G78 needs no extra bit for it. TSIX_2033, TTRX_1337 and the three GPU2019 issues **do not exist in Panfrost**. Vendor uses of them: `GPU2019_3878` in `mmu/mali_kbase_mmu.c` (lines 75, 93), `GPU2019_3901` in `mmu/mali_kbase_mmu_hw_direct.c:488` (an MMU flush workaround). Their effect is unread; **MMU/flush workarounds may be needed before reliable job execution [?]**. `L2_CONFIG` is used in vendor `gpuprops` and `pm_driver.c:540` (L2 config register handling); Panfrost has no counterpart and it is skipped.

**Mapping chosen [I], `patch_g78.py` (backups `*.pre-g78`):**
- `hw_features_g78` = g57's set minus `IDVS_GROUP_SIZE` (avoids a `JM_CONFIG` write that no vendor evidence supports): JOBCHAIN_DISAMBIGUATION, PWRON_DURING_PWROFF_TRANS, XAFFINITY, FLUSH_REDUCTION, PROTECTED_MODE, PROTECTED_DEBUG_MODE, COHERENCY_REG, AARCH64_MMU, CLEAN_ONLY_SAFE. Vendor-confirmed: FLUSH_REDUCTION, PROTECTED_DEBUG_MODE, CLEAN_ONLY_SAFE. The rest are what Panfrost's Valhall JM path expects (AARCH64_MMU selects the 4K AArch64 page-table mode); unverified for G78.
- `hw_issues_g78 = 0` (like g72/g76).
- `GPU_MODEL(g78, 0x9002)` with no revisions.
- Not added: TLS_HASHING (not in vendor list), 3BIT_EXT_RW_L2_MMU_CONFIG.

**Probe requirements found in the tree:** compatible `arm,mali-valhall-jm` already matches (`panfrost_drv.c:1174`, `default_data`); no driver change needed. `devm_clk_get(dev, NULL)` is **mandatory** (`panfrost_device.c:43`), so the DT node needs a clock phandle; our tree has no working G3D clock provider (ACPM id 11 untested). A `fixed-clock` stand-in is a stopgap that does not control the real clock. Regulator `mali` falls back to a dummy if absent **[I]**. Vendor DT: `reg 0x18500000 size 0x5000`, interrupts JOB/MMU/GPU = SPI 339/340/338, `system-coherency = 0` (so no `dma-coherent`).

**Safety reasoning [I]:** Panfrost's probe resets and powers cores (first GPU writes: `GPU_CMD_SOFT_RESET`, `*_PWRON`) but only touches the MMU/DMA when a job runs, so probe alone should not need the S2MPU window. Whether core power-on works without our own TZ restore (`need_smc`) is **[?]**. Job submission is blocked on the S2MPU window (11.15).

**Still open:** DTS node and config (`CONFIG_DRM_PANFROST`, `DRM_SCHED`, `IOMMU_IO_PGTABLE_LPAE` etc.) and the clock stand-in are now written as files (11.17) but not booted; S2MPU window still open.

### 11.17 Panfrost patch applied, v30 DTS node, `step30.sh` probe build (2026-10-16)

**Applied [V, from pasted output]:** `python3 patch_g78.py` printed `patched; backups *.pre-g78` (backups of `panfrost_features.h`, `panfrost_issues.h`, `panfrost_gpu.c`). Not built or booted at that point.

**Probe-path facts read from the tree [V from pasted output; reasoning [I]]:**
- Other `panfrost_model_cmp/eq` uses compare against T-series IDs (`0x750`, `0x860`, `0x880`) and `0x6000`; `0x9002` hits none of these quirk paths.
- Panfrost needs the first clock in the DT node; `bus` and `bus_ace` are optional, so one clock is enough. It reads the rate and enables it once at probe. With no OPP table it should run without devfreq **[I]**.
- `.config` before the change: `CONFIG_DRM=y`, shmem helper on, `PM`, `PM_DEVFREQ`, `DEVFREQ_GOV_SIMPLE_ONDEMAND`, `DMA_SHARED_BUFFER` on; `# CONFIG_DRM_PANFROST is not set`. `linux/.config` is root-owned; the build runs in a container (`ENGINE=docker`).
- Panfrost Kconfig: `tristate`, depends on `DRM`, `ARM||ARM64||COMPILE_TEST`, `!GENERIC_ATOMIC64`, `MMU`; selects `DRM_SCHED`, `IOMMU_SUPPORT`, `IOMMU_IO_PGTABLE_LPAE`, `DRM_GEM_SHMEM_HELPER`, `PM_DEVFREQ`, `DEVFREQ_GOV_SIMPLE_ONDEMAND`, `WANT_DEV_COREDUMP`.
- Vendor node: `compatible = "arm,mali"`, `clock-names = "gpu_clock"`, DVFS table; the GPU clock goes through vendor code, so a stand-in is the only option for now.
- The leftover `RAWSTAT 0x100` (`RESET_COMPLETED`) from the register dump should be harmless **[?]**: from memory Panfrost's soft reset clears it before polling; not checked in this tree.

**DTS (`patch_g78_dt.py`):** root of `exynos2100-t2s-firstlight-v29.dts` has `#address-cells = <2>`, `#size-cells = <2>`, `interrupt-parent = <&gic>` **[V]**. v29 had no GPU/Mali node; the only `G3D` hit is a string in a name list at line 2016. The first run refused because its guard matched that string case-insensitively; the guard now only refuses on a `gpu:`/`gpu@` node, the stub clock name, `mali`, or `0x18500000`. Second run wrote `exynos2100-t2s-firstlight-v30.dts` (v29 untouched). It appends a top-level `/ { };` block (same pattern as `pcie_wifi`):
- `g3d_clk_stub`: `fixed-clock`, 400 MHz. **Placeholder only, not the real G3D clock.**
- `gpu: gpu@18500000`: `arm,mali-valhall-jm`, `reg = <0x0 0x18500000 0x0 0x5000>`, interrupts SPI 339/340/338 named `job`, `mmu`, `gpu`, `clocks = <&g3d_clk_stub>`. No `dma-coherent`, power-domains or OPP table.
- Not yet compiled by hand; the `dtc` step in the build is its first compile **[?]**.

**Build (`patch_step30.py` -> `step30.sh`):** step29 builds `tinyconfig` + the `t2s*.fragment` files + `olddefconfig` in a Debian container, then compiles the DTS with `gcc -E` + `dtc`. `patch_step30.py` creates `t2s-v30.fragment` (`CONFIG_DRM_PANFROST=y`) and `step30.sh`: v30 DTS name, v30 fragment in the existence check and merge line, a hard stop if `DRM_PANFROST` is not `=y` after `olddefconfig`, and `OUT=boot-mainline30gpu.img`. Its first run refused: step29's `OUT=boot-mainline27bt.img` has no version in the name and would have been overwritten. **Fallback image: `boot-mainline27bt.img`.** `Image` and `t2s.dtb` in `~/s21` are overwritten by each build (suggested: `cp Image Image.v29; cp t2s.dtb t2s.dtb.v29` first). User reports `step30.sh` is building; **its output has not been seen.**

**What to check after the build, before flashing:** the `DRM_PANFROST=y` check passes; the `dtc` step succeeds; `grep -c panfrost Image` is nonzero; sha256 lines printed.

**What to check in dmesg after a first boot [?, all expectations unverified]:** `panfrost` probe lines with the GPU ID matched as g78; any `Unknown GPU`; timeouts during soft reset or `*_PWRON` (expected failure mode, not a bus fault); `itmon|serror|fault|oops|panic`. Probe is where the first GPU writes happen. The S2MPU window is not opened, and probe is not expected to need it, but job submission will.

**Still open:** real G3D clock (ACPM id 11, untested), G3D S2MPU window, MMU/flush workarounds (`GPU2019_3878`/`3901`, 11.16), whether core power-on works without our TZ restore, whether `olddefconfig` keeps all Panfrost selects.

### 11.18 First Panfrost probe boot (2026-10-16, image `boot-mainline30gpu.img`) — measured

Legend as in 11.1. Everything here is from pasted output unless marked **[I]** (inferred) or **[?]** (unknown).

**Pre-flash checks [B, PC]:** `boot-mainline30gpu.img` 13:40:45 and `Image` 13:40:43 (built together; fallback `boot-mainline27bt.img` 13:16:33); `grep -c panfrost Image` = 12; `CONFIG_DRM_SCHED=y`, `CONFIG_DRM_PANFROST=y`, `CONFIG_IOMMU_IO_PGTABLE_LPAE=y`; `t2s.dtb` contains `gpu@18500000` (`arm,mali-valhall-jm`, interrupts `job`/`mmu`/`gpu` = SPI 339/340/338 as `0x153/0x154/0x152`, `clocks = <0x3f>` = the fixed-clock stub). Image sha256 `71c1350a...b1e55`. Kernel `7.3.0-rc5`.

**Boot [B]:**
- Panfrost matched the chip as `mali-g78 id 0x9202 major 0x0 minor 0x1`, initialised as DRM minor 1 (`card1`) and created `/dev/dri/renderD128`.
- Registers as read by Panfrost agree with the 11.14 dump: `shader_present=0xee0cee`, `l2_present=0x1`, `AS:0xff`, `JS:0x7`.
- `features: ...11f7`, `issues: ...0400`: matches what `patch_g78.py` intended (bit 10 presumably the universal 9435 issue **[I]**).
- `t2s-tmu: tz 3 G3D ret 0 temp 41`.
- No ITMON, SError, oops, soft-reset or power-on error lines. The fault/timeout grep hits were systemd/udev noise.
- `no regulator (mali)` message: expected dummy-regulator fallback. The "400 MHz" clock is the fixed-clock stub and controls nothing.

**Inferences [I]:** Panfrost powers L2/tiler/shaders during probe and logs on timeout; none was logged, so core power-on probably works from the bootloader state without our own TZ restore (`need_smc` `0x18410204`). **Not confirmed**: `*_READY` registers were not read after probe.

**Not proven:** the IRQ mapping (SPI 339/340/338), any job or MMU activity, DMA through the S2MPU, the real G3D clock.

### 11.19 Mesa userspace: render node answers, EGL falls back to llvmpipe (2026-10-16)

**Setup [B]:** Arch Linux ARM userspace, Mesa `libgallium-26.2.4-arch1.1`, test program `./gputest` (headless EGL, `EGL_PLATFORM=surfaceless`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost`).

**Observed [B]:**
- Every test reports renderer `llvmpipe`. Mesa creates no DRI screen on the Panfrost node. The GPU IRQ counters stay at zero (user report). **No hardware rendering has been demonstrated.**
- `strace`: the ioctls are on fd 5 (an earlier grep assumed fd 3 and showed nothing). `DRM_IOCTL_VERSION` returned 0, then 17-19 `PANFROST_GET_PARAM` calls on each of two screen-creation attempts, all returning 0. After the last GET_PARAM Mesa issues no `CREATE_BO` or any other ioctl on the render node and falls back to llvmpipe.
- No failing syscall explains the fallback. ENOENT on `card128` and `/sys/dev/char/226:128/device/vendor` is normal for a platform GPU; the `madvise`/`udmabuf` errors come from later software-renderer startup.
- `strings` on the Mesa library found `OG78`/`LG78` only; strings shorter than 4 characters are skipped, so this says nothing about a bare `G78` entry.

**Conclusions:** the kernel uAPI is ruled out as the failure point for those queries. Mesa decides itself after reading the parameters. **Leading hypothesis [I, unverified]:** Mesa's model lookup rejects the ID/feature values the kernel returns (the kernel logs `0x9202` and its own table masks to `0x9002`). The missing `mali` regulator is **not** shown to be the cause.

**Tool:** `panparams.c` prints every `PANFROST_GET_PARAM` value (params 0-44) via the same ioctl Mesa uses. Build `gcc panparams.c -o panparams -I/usr/include/libdrm`; run `./panparams`. **Its output has not been seen yet.** Compare `GPU_PROD_ID`, `GPU_REVISION`, `SHADER_PRESENT`, `MMU_FEATURES`, `THREAD_FEATURES`, `COHERENCY_FEATURES` and `TEXTURE_FEATURES*` against what Mesa's Valhall path requires.

**Further read-only checks [proposed]:** `MESA_DEBUG=1`/`LIBGL_DEBUG=verbose` and `EGL_LOG_LEVEL=debug` for Mesa's own message; `eglinfo` or `modetest`-free `ls /usr/lib/dri` for `panfrost_dri.so`; confirm the Mesa package actually ships the panfrost gallium driver for this arch; `grep -iE 'job|mmu|gpu|18500000' /proc/interrupts` and `cat /sys/devices/platform/18500000.gpu/power/runtime_status`; `ls /sys/fs/pstore/` before any job-submission test.

### 11.20 GPU roadmap status (2026-10-16 17:00)

| Phase | Status | Evidence / blocker |
|---|---|---|
| 1. Kernel recognizes the GPU | **Done** | Panfrost binds `18500000`, GPU ID `0x9202` r0p1, feature registers read, DRM `card1` + `/dev/dri/renderD128` (11.18). |
| 2. Panfrost and Mesa work together | **Current blocker** | Mesa opens the node and reads params, but EGL creates no DRI screen; all tests report `llvmpipe`; GPU IRQ counters zero (11.19). Next: `panparams` output, Mesa debug output. |
| 3. Correct GPU power and DT integration | **Not verified** | v30 node has a fixed 400 MHz placeholder clock and no power-domain, IOMMU or `mali-supply`. Vendor DTS has `pd-embedded_g3d` (`cal_id 0xb1380009`, `need_smc 0x18410204`) and richer wiring. |
| 4. Prove a real GPU workload | **Not started successfully** | Needs a test that confirms a Panfrost renderer, completes rendering, and shows GPU IRQs/jobs. A pass on `llvmpipe` does not count. |
| 5. Stable acceleration | **Future** | Repeated workloads, memory management, runtime PM, thermal behaviour (TMU tz 3 readable, 11.6-11.8); Vulkan and display/compositor acceleration separately. |

**Findings from the latest source inspection (reported, not re-verified here):**
- A real Samsung power-domain driver exists in the vendor tree: `exynos-pd.c` registers `samsung,exynos-pd` generic power domains. Before wiring Panfrost to it, verify that the required CAL/CMUCAL pieces and the secure-monitor call are built and initialised in our tree; the mainline `exynos-pm-domains.c` cannot express the FlexPMU sequence (11.1).
- The vendor GPU node shows no `iommus` property in the pasted excerpt. Inspect the full vendor DT and the SysMMU client wiring rather than guessing a phandle. The running kernel reports an Exynos SysMMU, but GPU attachment is not established. The S2MPU bitmap has bit 9 set (11.11), so a G3D window is likely needed for job/MMU DMA.
- The `mali` regulator warning is real but not shown to cause the EGL failure; diagnose Mesa's fallback independently.

**Next, in order (one change per test):** (1) run `panparams`, (2) Mesa debug output and driver-presence checks, (3) only then decide between a kernel-side parameter fix, a Mesa-side workaround, or DT/power-domain work, (4) job-submission test with pstore ready, (5) G3D S2MPU window if jobs fault.

### 11.21 `panparams` result and the Mesa model-table hypothesis (2026-10-16 evening) — measured + inferred

**Measured on the phone (kernel v30 image):**
- `GPU_PROD_ID 0x9202`, `GPU_REVISION 0x10`, `SHADER_PRESENT 0xee0cee`, `TILER_PRESENT 1`, `L2_PRESENT 1`, `AS_PRESENT 0xff`, `JS_PRESENT 0x7`, `MMU_FEATURES 0x2830`, `THREAD_FEATURES 0x48000`, `COHERENCY_FEATURES 0x1`, `TEXTURE_FEATURES0..3 = 0xf7fe007e / 0xc3fff7ff / 0xbfe1ff9f / 0x10c6`, `MAX_THREADS 0x400`. All sane and non-zero: the kernel uAPI answers correctly.
- `panfrost_dri.so` is installed (Mesa 26.2.4-arch1.1). EGL surfaceless with `MESA_LOADER_DRIVER_OVERRIDE=panfrost` still prints `failed to create dri2 screen` and falls back to llvmpipe. No explanatory Mesa message.
- `/proc/interrupts`: `panfrost-gpu` (370), `panfrost-mmu` (372), `panfrost-job` (371) registered, all counters 0. No job has ever reached the GPU.

**Inference (not yet verified on the device):** Mesa keys its Panfrost device setup on an exact GPU-ID match in a model table (`src/panfrost/model/pan_model.c`). Mesa's docs list Valhall v9 support for the **G57** only (drm-shim ID 9093), and I found no G78/0x9202 entry. The earlier trace (17-19 GET_PARAM calls, no CREATE_BO, then fallback) fits Mesa querying the properties, failing the model lookup, and aborting screen creation. This would explain why EGL fails with a healthy kernel. The openSUSE page says an unknown model prints `panfrost: Unsupported model %X`, but we saw no such line, so this is still a hypothesis.

**Consequence:** if confirmed, no kernel or DT change fixes Phase 2. The missing piece is a Mesa-side model entry for 0x9202 (Mali-G78 MP14, Valhall v9). It is a userspace patch and a Mesa rebuild. The properties Mesa needs (core counts, texture features, thread limits) are in the dump above.

**Next checks (read-only):**
1. `strings -a $(readlink -f /usr/lib/dri/panfrost_dri.so) | grep -E 'Mali-G|Unsupported model'` to list the models this Mesa knows.
2. Same run with `PAN_MESA_DEBUG=trace` or `strace -f -e trace=ioctl` and check where it stops.
3. If 0x9202 is absent: build Mesa with a G78 model entry (cross-build on a PC, not on the phone).

### 11.22 Mesa accepts the GPU: Mali-G78 MC14 (Panfrost), no job submitted yet (2026-10-16 21:20) — measured

**Cause of the llvmpipe fallback (confirmed from Mesa 26.2.4 source):** `pan_get_model()` returns NULL for an unknown GPU and `panfrost_open_device()` bails ("If we don't recognize the model, bail early"). The table had Valhall v9 only for `PAN_PROD_ID(9,0,1)` and `(9,0,3)` (G57). The message in `pan_screen.c` uses `debug_printf`, so release builds fail silently. The kernel `GPU_PROD_ID` 0x9202 becomes `gpu_id = prod<<16` in `panfrost_kmod.c`, which `pan_prod_id()` decodes to `PAN_PROD_ID(9,2,2)`; `gpu_variant` is 0 on the Panfrost path.

**Fix:** `patch_mesa_g78.py` inserts `VALHALL_MODEL(PAN_PROD_ID(9,2,2), 0, "G78", "G77", ...)` into `src/panfrost/model/pan_model.c` (backup `.pre-g78`). **Tilebuffer sizes, rates and the "G77" counter set are copied from G57 and are UNVERIFIED for G78.**

**Build:** Mesa 26.2.4 tag, native on the phone (qemu-arm64 container was far too slow). `meson setup build --prefix=/opt/mesa-g78 --libdir=lib -Dgallium-drivers=panfrost -Dvulkan-drivers= -Dplatforms= -Dglx=disabled -Dgles1=disabled -Dgles2=enabled -Degl=enabled -Dgbm=enabled -Dglvnd=enabled -Dllvm=enabled`, `ninja -j6`, about 12 minutes. System Mesa untouched.

**Result with the patched build** (`__EGL_VENDOR_LIBRARY_FILENAMES=/opt/mesa-g78/share/glvnd/egl_vendor.d/50_mesa.json LIBGL_DRIVERS_PATH=/opt/mesa-g78/lib/dri LD_LIBRARY_PATH=/opt/mesa-g78/lib MESA_LOADER_DRIVER_OVERRIDE=panfrost EGL_PLATFORM=surfaceless ./gputest 0`):
- `GL_RENDERER=Mali-G78 MC14 (Panfrost)`, `GL_VERSION=OpenGL ES 3.1 Mesa 26.2.4`, stage 0 OK. Phase 2 (Mesa + Panfrost) is done.
- **panfrost-gpu/mmu/job IRQ counters are still 0 after the run.** Nothing has been shown to execute on the GPU. Stage 0 probably only creates the context. Phase 4 is still open.
- The `dmesg` tail was systemd noise only; no panfrost lines were in the last 25 lines (not a full check).
- `ldd` without `LD_LIBRARY_PATH` reports `libgallium-26.2.4.so` not found. This is expected (it lives in `/opt/mesa-g78/lib`); the run with the variable set works.
- Note: `/opt/mesa-g78/lib/dri/panfrost_dri.so` does not exist in this build; the driver is in `libgallium` and loads through EGL.

**Next:** a test that actually draws and reads back pixels, with pstore ready. Watch for MMU/job faults (S2MPU G3D window risk, 11.11).

### 11.23 First GPU job: reaches the hardware, faults at the first descriptor (2026-10-16 21:40) — measured + hypotheses

**Measured, `./gputest 1` (clear + readback) on the patched Mesa, kernel v30 image:**
- Run A (plain): `clear: 4096/4096 pixels wrong; px[0]=00000000`, `stage 1 FAILED`. dmesg: `js fault, js=1, status=DATA_INVALID_FAULT, head=tail=0xa11e380` and `js=0 ... DATA_INVALID_FAULT, head=tail=0xa11e780`.
- Run B (`PAN_MESA_DEBUG=trace,sync`): Mesa aborts with `Incomplete job or timeout`; dmesg `js=1 INSTR_INVALID_ENC, head=tail=0xa11e380`. The trace file had no job decode (7 lines), so this release build gives no decoder output.
- No MMU/page-fault message, no ITMON/SError/S2MPU line in dmesg. Phone did not reset.
- IRQs (full lines): `panfrost-job` 3 -> 5 and `panfrost-mmu` 0 -> 1 in run B, `panfrost-gpu` 0. **Correction:** the earlier "all zero" counters came from an awk that printed one CPU column only; the interrupts do arrive.
- v30 GPU node: `arm,mali-valhall-jm`, one clock stub, no `dma-coherent`, no `iommus`, no power-domains, no OPP, no regulator (dummy). The GPU uses Panfrost's own io-pgtable MMU, not the Exynos SysMMU.

**Correction to my earlier reading:** I called the change from DATA_INVALID_FAULT to INSTR_INVALID_ENC a sign of nondeterminism. Runs A and B also differed by `PAN_MESA_DEBUG=sync`, so the changed status is not evidence of that. What is stable is the fault address: same head 0xa11e380 for js=1 in both runs (GPU VA). By Panfrost convention js=0 is the fragment slot and js=1 vertex/tiler/compute **[?]**.

**Hypotheses (none verified):**
1. G3D master blocked or only partly allowed by the hypervisor S2MPU (bitmap bit 9 set, subsystem index 10, 11.11), so descriptor/shader reads return junk. Weakened, not excluded, by the single silent `panfrost-mmu` IRQ: Panfrost handles faults on growable tiler-heap BOs silently, which would mean the GPU MMU walked its page tables from RAM. That reading is itself unverified.
2. CPU/GPU cache visibility (no `dma-coherent`, write-combined BO mappings).
3. G3D bus attributes/TZPC/BTS state the vendor sets (`sysreg_g3d 0x18420000`, `need_smc 0x18410204`, `gpu_bts_support`) that we never replay.
4. Wrong `hw_features_g78`/`hw_issues_g78` (dmesg shows issues 0x400) or Mesa model values copied from G57.

**Not done, deliberately:** no kernel/DT/S2MPU change until the S2MPU window code (`t2s_set_dev_stage2_ap`, `t2s_s2mpu_open_regions`) and the G3D subsystem-index source have been read. Do not re-run the GPU test repeatedly.

### 11.24 v31 G3D S2MPU window: built, booted, rejected with `0x702` (2026-10-16 22:25) — measured + hypotheses

**What was built.** `patch_g3d_s2mpu.py` (kernel backup `exynos-s2mpu.c.pre-g3d`) adds a second initcall `t2s_s2mpu_open_g3d()` after `t2s_s2mpu_open_regions` (the PCIe path is untouched). It reads a new `t2s,g3d-regions` property (64-bit base/size pairs) from the `s2mpu-subsys` node and calls `t2s_set_dev_stage2_ap("G3D", off, 32 KiB, RW)` over each range, edges rounded inward to 32 KiB. It logs the first 8 failures and gives up if the first 8 calls all fail. `exynos2100-t2s-firstlight-v31.dts` (v30 untouched) carries the property with the 23 System RAM ranges from `/proc/iomem` (about 5.3 GiB). `step31.sh` is `step30.sh` with `sed` (v31 DTS, `OUT=boot-mainline31gpu.img`). Expected cost was about 175k HVC calls; never reached.

**Build problems (host tools, not the patch).** In order: `make: Error 127` at `tinyconfig` (`scripts/kconfig/conf` could not run), then `fixdep: error opening file: scripts/kconfig/.menu.o.d`, then `./scripts/mod/modpost: not found` at the link step. Cause: half-built host tools under `linux/scripts/` left by the Konsole crash and killed builds. Fix: delete host-built objects/tools (`scripts/kconfig/*.o`, `.*.d`, `.*.cmd`, `conf`, `scripts/basic/fixdep`, `scripts/mod/modpost` and friends) with `sudo` (the container builds as root), `rm -f Image`, rebuild once. Run long builds detached: `nohup ./step31.sh > step31.log 2>&1 &`. Pasting the kill-and-clean block a second time killed the build that was already running (container and `step31.sh`), so do not re-run it. Final build 22:18: `Image`, `t2s.dtb`, `boot-mainline31gpu.img` all 22:18:3x; `grep -a -c 'G3D RW windows' Image` = 1, `grep -a -c 'g3d-regions' t2s.dtb` = 1. `file: command not found` and the `init.c` unused-function warnings are noise.

**Boot result [B] (`boot-mainline31gpu.img`).**
- `t2s-s2mpu: PCIE_GEN2 RW window 0x92400000..0x933fffff open` (0.0558 s): the HVC path works.
- `t2s-s2mpu: G3D open 0x80008000 failed (0x702)`, then `0x80010000` ... `0x80040000`, all `0x702` (8 failures, 0.0559-0.0560 s), then `G3D RW windows: 0 x 32 KiB open (0 MiB), 8 failed`. The first address is `0x80008000`, not `0x80002000`, because of the 32 KiB rounding: not the problem.
- No GPU test was run on this image, so it is otherwise the v30 behaviour. The S2MPU hypothesis (11.23 hypothesis 1) is **still untested**: no window was opened.

**What `0x702` means: unknown.** The error enum was not read. Candidates **[?]**: invalid subsystem index or name lookup, G3D not controllable through this HVC (no S2MPU block for that master), or address/size rejected. Note PCIE_GEN2 (index 7) works through the same function, so index 10 or the G3D master is the difference. The bitmap in 11.11 (bit 9 set) is the power-domain bitmap (`pd` from the SMC `res.a1`), not a subsystem index, so it does not prove a G3D subsystem entry exists.

**Next (read-only, nothing changed yet):**
```sh
cd ~/s21
grep -n '0x702\|0x7[0-9][0-9]\b' kernel/include/soc/samsung/exynos-hvc.h kernel/include/soc/samsung/exynos-s2mpu.h linux/include/soc/samsung/exynos-hvc.h 2>/dev/null | head -20
grep -n 'ERROR_\|HVC_UNK' linux/include/soc/samsung/exynos-hvc.h kernel/include/soc/samsung/exynos-hvc.h | head -40
sed -n '/t2s_set_dev_stage2_ap/,/^}/p' linux/drivers/soc/samsung/exynos-s2mpu.c | head -60
grep -n 'subsys_idx\|get_subsys\|subsystem_num\|subsystem-names' kernel/drivers/soc/samsung/exynos-s2mpu.c | head -30
```
Decode `0x702` first, then check how the vendor turns the name "G3D" into an index and whether our port does the same. If the hypervisor says G3D has no S2MPU, hypothesis 1 is dead and the next candidates are the TZ restore (`0x82000410` with `0x18410204`, 11.2), cache visibility, and the G78 masks. Fallback image stays `boot-mainline30gpu.img`; v30 files untouched.

### 11.25 Decoding `0x702`, v32 probe: G3D index rejected outright (2026-10-16 22:45) — measured + hypotheses

**Read-only checks (all [B] from the source tree).**
- `0x702` is not in `exynos-hvc.h` or `exynos-s2mpu.h`. Nearest values are the SMC returns `S2MPUFD_ERROR_INVALID_CH_NUM 0x600` and `S2MPUFD_ERROR_INVALID_FAULT_INFO_SIZE 0x601`. The wrapper errors are `ERROR_INVALID_SUBSYSTEM_NAME 0x1` and `ERROR_DO_NOT_SUPPORT_SUBSYSTEM 0x2`, so `0x702` is **not** our name lookup failing: the HVC was issued and the hypervisor rejected it. Meaning of `0x702` itself: **undecoded**.
- `subsystem-names` in `exynos2100.dts` (live DT) and in v31 DTS are identical, 13 entries: DPU 0, CAMERA 1, MFC0 2, MFC1 3, AUD 4, NPUS 5, VPC 6, PCIE_GEN2 7, VTS 8, DIT 9, G3D 10, PCIE_GEN4 11, DEFAULT 12.
- Our `t2s_set_dev_stage2_ap()` matches vendor `exynos_set_dev_stage2_ap()`: same `HVC_FID_SET_S2MPU`, same argument order (idx, base, size, ap). `enum stage2_ap`: NO_ACCESS 0, RO 1, WO 2, RW 3, so `T2S_S2MPU_ATTR_RW 0x3` is right. The vendor PCIe caller uses the same 32 KiB RW windows.
- No vendor caller in this tree uses G3D (only PCIe and `"hsi2"`), so there is no known-good G3D call to copy.

**v32 probe (`patch_g3d_probe.py`, backup `exynos-s2mpu.c.pre-probe`; `step32.sh` = `step31.sh` with `OUT=boot-mainline32gpu.img`).** `t2s_s2mpu_open_g3d()` first calls `"G3D"` at `0x92400000` (the window PCIE_GEN2 had just opened), then would probe each region and open only accepted ones. Build 22:39, `grep -a -c 'G3D probe ctrl' Image` = 1, `g3d-regions` in `t2s.dtb` = 1.

**Boot result [B] (`boot-mainline32gpu.img`).**
```
t2s-s2mpu: PCIE_GEN2 RW window 0x92400000..0x933fffff open
t2s-s2mpu: G3D probe ctrl 0x92400000 ret 0x702
t2s-s2mpu: G3D regions: 0 accepted, 0 rejected; 0 x 32 KiB open (0 MiB), 0 failed
```
The code stops after a failed control, so no region was probed.

**Reading.** Index 10 got `0x702` at low DRAM (v31, `0x80008000..0x80040000`) and at `0x92400000` (v32), same code, same call shape that works for index 7. So the address range is unlikely to be the cause **[I]**. Caveat: `0x92400000` overlaps the window already open under PCIE_GEN2; low DRAM did not, and failed identically. Still **not known**: whether `0x702` means no S2MPU block for G3D, G3D owned by secure world, or something else **[?]**. No G3D window was opened, so **11.23 hypothesis 1 (S2MPU) stays untested**, not refuted: the GPU may still be blocked, we just cannot lift it through this call.

**Possible next steps (none done, none approved).**
1. Cheap discriminator: same call at the same address with other indices (e.g. 9 DIT, 12 DEFAULT, and an out-of-range 13) to see whether `0x702` is "this index" or "any index but 7". Opens access only, but it is a hypervisor call, so ask first.
2. Move to the other candidates from 11.23: TZ restore (`0x82000410` with `0x18410204`), cache visibility (`dma-coherent`, BO mappings), G78 masks/issues.
3. Look for S2MPU fault info for G3D after a GPU job (read-only), to see whether S2MPU is faulting at all.

Fallback image stays `boot-mainline30gpu.img`. Do not run `gputest` on v32; it is v30 behaviour plus one rejected HVC.

**v33 index sweep (`patch_g3d_idxprobe.py`, backup `exynos-s2mpu.c.pre-idx`, `boot-mainline33gpu.img`) — measured [B].** `HVC_FID_SET_S2MPU`, 32 KiB RW at `0x92400000`, indices 7..14:
```
idx 7 ret 0x0     (PCIE_GEN2)
idx 8 ret 0x702   (VTS)
idx 9 ret 0x702   (DIT)
idx 10 ret 0x702  (G3D)
idx 11 ret 0x0    (PCIE_GEN4)
idx 12 ret 0x702  (DEFAULT)
idx 13 ret 0x702  (out of list)
idx 14 ret 0x702  (out of list)
```
**Reading.** Out-of-range indices 13 and 14 return the same `0x702` as G3D, so `0x702` is a generic reject for an index the call does not accept, not something G3D-specific **[I]**. At runtime the hypervisor accepts this call only for the two PCIe subsystems (7 and 11) **[B, for 8..14 only]**; indices 0..6 were not tested. This fits the vendor tree, where the only callers are PCIe and `"hsi2"`. The exact meaning of `0x702` stays unsourced (no header defines it).
**Consequence.** The S2MPU-window route for G3D is closed. The vendor kernel also never opens a G3D window, yet its GPU works, so S2MPU is probably not what blocks our job **[I, not proven]**: 11.23 hypothesis 1 is demoted, not excluded. Next: hypothesis 3 (what the vendor programs into `sysreg_g3d`: `AWUSER 0x0440`, `ARUSER 0x0420`, `USER_REG4 0x0010`, and the `need_smc` / `0x18410204` / `0x82000410` path). Remove the probe code from the next GPU image: v34 should be v30 behaviour plus whatever the sysreg work needs.

### 11.26 G3D power-domain TZ restore is the missing vendor step (2026-10-16 23:30) — source read [B] + hypothesis

- `pd-embedded_g3d@15862280` has `need_smc = <0x18410204>`; the vendor Mali node has `power-domains = <&pd-embedded_g3d>`; ours has none (v31 DTS comment), so the vendor power-domain code never runs for our GPU.
- Vendor power-on (`pmucal_local.c`): after the power-up sequence, before `pmucal_rae_restore_seq()`, `exynos_pd_tz_restore(need_smc)` runs: `smc(0x82000410, EXYNOS_WAKEUP_PD_DOWN=1, need_smc, RUNTIME_PM_TZPC_GROUP=2)`; error string "DTZPC restore smc error". If `a0 == 0` it then calls `exynos_pd_restore_s2mpu(a1)` (`a1` = bitmap of S2MPU blocks in that domain), which issues `HVC_FID_BACKUP_RESTORE_S2MPU` (`HVC_FID_BASE + 0x108`) with `EXYNOS_PD_S2MPU_RESTORE` (1) and the bitmap, skipping blocks without an S2MPU. Power-off does the mirror (`..._tz_save`, mode 0, then S2MPU backup).
- This is why the kernel never opens G3D itself (11.25): firmware saves/restores that S2MPU around power cycles. The r38p0 Kconfig default is `MALI_DDK_VALHALL_R38P0`; no file in `drivers/gpu` outside `v_r2*`, `bv_r25*`, `bv_r26*` mentions `sysreg_g3d`, so the AWUSER/ARUSER writes belong to older driver versions (not proven for r38p0).
- Hypothesis [?]: the bootloader leaves G3D DTZPC/S2MPU in a state that does not allow the job's accesses, and the restore SMC is the missing step. Unproven; the restore of a never-saved state could also apply defaults.
- **v34 (`patch_g3d_pdsmc.py`, backup `exynos-s2mpu.c.pre-pdsmc`, `boot-mainline34gpu.img`):** boot-time `smc(0x82000410, 1, 0x18410204, 2)` only, logs `a0..a3`; no S2MPU HVC afterwards. Check `dmesg | grep t2s-s2mpu`; if `a0 == 0`, run `./gputest 1` once with pstore ready. Outcomes: px[0] red = fixed; same fault at head=0xa11e380 = this step is not the cause, remaining candidates are cache visibility and the G78 masks/issues (dmesg shows 0x400). Fallback `boot-mainline30gpu.img`.

**v34 result — measured [B] (`boot-mainline34gpu.img`).**
- Boot: `t2s-s2mpu: G3D pd tz restore smc a0 0x0 a1 0x21 a2 0x0 a3 0x0`. EL3 accepted the restore; `a1 = 0x21` (bits 0 and 5) is, by the vendor code, the S2MPU block bitmap for the G3D domain **[I]**. The follow-up S2MPU restore HVC (`HVC_FID_BACKUP_RESTORE_S2MPU` mode 1 with `a1`) was **not** issued.
- A bare `./gputest 1` printed `GL_RENDERER=llvmpipe`: **invalid, CPU rendering** (stage 1 "OK" there means nothing). Valid run needs the patched-Mesa env from 11.22.
- Valid run (`GL_RENDERER=Mali-G78 MC14 (Panfrost)`): `clear: 4096/4096 pixels wrong; px[0]=00000000`, stage 1 FAILED; dmesg `panfrost 18500000.gpu: js fault, js=1, status=DATA_INVALID_FAULT, head=0xa11e380, tail=0xa11e380`; IRQs: `panfrost-job` 3, `panfrost-mmu` 0, `panfrost-gpu` 0. Same status and same head as Run A in 11.23 (the second `js=0` fault at `0xa11e780` did not appear in this tail).
- **Conclusion:** the G3D TZ restore SMC does not change the symptom. DTZPC restore is unlikely to be the cause; S2MPU is not excluded only because the S2MPU restore HVC was not tried (state never saved on our boot, so it is risky and low value). The S2MPU/TZ line is parked. Remaining: cache visibility / GPU bus attributes (what the GPU reads at GPU VA `0xa11e380`), Panfrost Valhall MMU `MEMATTR`/`TRANSCFG` for G78 vs vendor, G78 masks/issues (`0x400`).

### 11.27 Fault-time descriptor dump (v35): GPU view of the job header is consistent, header words are empty (2026-10-17 00:20) — measured + inference

**Method.** `patch_panfrost_descdump.py` (backup `panfrost_job.c.pre-desc`, `boot-mainline35gpu.img`): on `js fault`, translate `JS_HEAD` through the job's `pgtbl_ops->iova_to_phys`, log the 64-byte line twice: A = through the kernel linear map, B = after `dcache_inval_poc` on that line (what DRAM holds). Valid run needs the patched-Mesa env (`/root/gpu1.sh` on the phone wraps it); a bare `./gputest` is llvmpipe and invalid (happened twice).

**Measured [B]** (`Mali-G78 MC14 (Panfrost)`, 4096/4096 wrong):
```
js fault, js=0, status=DATA_INVALID_FAULT, head=0xa00b180, tail=0xa00b180
t2s-desc: head va 0xa00b180 -> pa 0x00000008ec195180 ; line pa 0x8ec195180 head off 0
A cpu  00010258 00000000 0a00b180 00000000 00000000 ... (all remaining words 0)
B dram 00010258 00000000 0a00b180 00000000 00000000 ... (identical to A)
```
**Reading.**
1. A == B: no CPU-cache vs DRAM difference on this line. Cache visibility is not what we see here **[B]**.
2. Words 0-3 are not Mesa's: with the standard job header layout (word0 exception status, word2-3 fault pointer) they look like what the **GPU wrote back** at fault time (`0x10258` has exception type 0x58 = DATA_INVALID_FAULT; fault pointer = the head address itself) **[I, from the usual layout]**. If so, GPU writes reach the page the CPU reads, so the GPU's VA->PA translation and write path agree with ours for that PA.
3. Words 4-7 (job type/size/index, dependencies, next job) are all zero **[B]**; a job type of 0 is not a valid job, which explains DATA_INVALID_FAULT without any hardware wall **[I]**.
4. So the question is why Mesa's header is not in that physical line at fault time: never written, written to a different page, or written and not yet visible.
5. This run faulted at head `0xa00b180` (js=0); earlier runs showed `0xa11e380`/`0xa11e780`; the address differs per run, the symptom does not.

**Next: v36 `patch_panfrost_submitdump.py`** logs the same line read-only (no invalidate) at submit, right before `JS_HEAD_NEXT` is written, as `t2s-sub:`. Submit nonzero / fault zero => data was in CPU cache or got overwritten; submit zero => Mesa's write never arrived at that PA before the job started (mapping or userspace problem).

**Follow-up (00:40) — measured [B].** The `boot-mainline36gpu.img` that was flashed (kernel `#222`, built 22:54:54 UTC, files written 23:55 BST) does **not** contain the step36 patch: `grep -a -c 't2s-sub' Image` = 0. The output of `patch_panfrost_submitdump.py` was not captured, so the cause (anchor mismatch against the real `panfrost_job_hw_submit()`) is **unconfirmed**; the image is effectively step35. A valid `/root/gpu1.sh 1` on it gave the same fault, deterministic across boots at the same GPU VA: `js=0 DATA_INVALID_FAULT head=tail=0xa00b180`, line at pa `0x8bd845180` (previous boot `0x8ec195180`), words 4-15 zero, words 0-3 `00010258 00000000 0a00b180 00000000` in both A and B. One earlier check right after a run showed no `js fault` line at all while the job/mmu IRQ counters rose; the fault line was present on the next run, so that miss is unexplained (possibly timing of the dmesg read) and no conclusion was drawn from it. The kernel has no `dynamic_debug` (`/sys/kernel/debug/dynamic_debug/control` missing).

### 11.28 ROOT CAUSE FOUND: stale dirty cache lines clobber Mesa's descriptors; userspace flush makes the GPU render (2026-10-17 18:20) — measured + inferred

**First verified hardware render on this GPU.** `Mali-G78 MC14 (Panfrost)`, `clear: 0/4096 pixels wrong; px[0]=ff0000ff`, no `js fault`. Every pass below used the valid patched-Mesa env (`/root/gpu1.sh`); runs that did not print the Mali renderer were discarded. No kernel rebuild was used for any of these tests; all are `LD_PRELOAD` shims on the phone, written to `/root` (`/tmp` is wiped at reboot).

**What the earlier dumps and shims showed [B]**
- `shim.c` (wraps `ioctl`/`mmap`, tracks BO handle/VA/CPU mapping, prints 64 bytes at `jc` through Mesa's mapping before submit and again 300 ms after) **passed**. Mesa's BO mappings are `MAP_SHARED`, prot 3. Three jobs per run: `jc=0xa00b180` (BO h=8, VA `0xa00b000`), `0xa11e380` and `0xa11e780` (BO h=11, VA `0xa11e000`).
- At submit, words 4+ of each header are valid (`00010012`, `00010016`, pointers such as `0a11e540`, `0a00b003`). So Mesa did write the descriptors; the kernel dumps (11.27) found zeros in the same pages at fault time.
- At +300 ms word 0 of each header is `00000001` (GPU write-back/completion). The GPU executed all three jobs when the pass happened. That rules out the S2MPU/TZ/DTZPC routes (11.24-11.26) as the blocker; all remain parked.

**Correction to an earlier statement in this session:** I said only the pre-submit step of `shim.c` could have helped because the 300 ms sleep ran after the ioctl. That ignored that a run has three submits, so the sleep also delayed the next submit. The first shim changed more than one thing, which is why the bisect below was needed.

**Bisect, all valid runs [B]**

| Shim / mode | Runs | Result |
|---|---|---|
| `shim2` none, `dsb sy`, 2 ms pre-submit sleep, plain syscall | 5 each (20) | all 4096/4096 wrong |
| `shim3` none, pre-submit 16-word read through the mapping, 20 ms post-submit sleep | 5 each | all failed |
| `shim3` `post300` (300 ms post-submit sleep) | 5 | 4 failed; run 4 gave **3840/4096 wrong, `px[0]=ff0000ff`** (256 px = one 16x16 tile: one job right, rest bad) |
| `shim4` none | 8 | **8/8 fail** |
| `shim4` **flush**: `dc civac` over each BO's whole mapping right after `mmap`, then `dsb sy` | 8 | **8/8 pass** |

Barriers, a short delay, a syscall, and reading through the mapping do nothing; cleaning+invalidating the BO's lines by VA right after `mmap` fixes it deterministically. `dc civac` from EL0 is permitted on this kernel.

**Root cause (mechanism inferred, effect proven) [I]:** the kernel zeroes fresh BO pages through the cacheable linear map and leaves those lines dirty. Mesa then writes its descriptors through a write-combined mapping straight to DRAM. Later the stale zero lines are evicted and overwrite Mesa's data, so which job is hit depends on timing (`post300` partial pass). This matches 11.27: words 0-3 are the GPU's write-back (landed after the clobber), words 4+ zero, kernel views A and B identical because DRAM itself had already been overwritten. The earlier reading "A == B means cache visibility is not the issue" was wrong: it ruled out CPU-view vs DRAM difference at fault time, not a clobber that had already happened.

**Kernel source facts [V, `~/s21/linux/drivers/gpu/drm/panfrost`, grep output only, bodies not read]**
- `panfrost_gem.c:439` `obj->base.map_wc = !pfdev->coherent;`, `:448` `should_map_wc()` (body not read; comment near `:457` says the driver cannot rely on `dma_map_sgtable()`/`dma_sync_sgtable_for_xxx()` to flush), `:495` `bo->base.map_wc = should_map_wc(bo);` in `panfrost_gem_create()`.
- `panfrost_gem.c:548-625` (function name not printed): `if (shmem->map_wc)` at `:570`, then `drm_gem_shmem_get_pages_sgt()`, a `for_each_sgtable_dma_sg` loop, and `dma_sync_single_for_device(..., DMA_TO_DEVICE)` at `:618` with `dma_sync_single_for_cpu(..., DMA_FROM_DEVICE)` at `:620` (condition not printed), preceded by a long comment at `:599-614` about whether `dma_sync_xxx()` is the right API for CPU cache maintenance. **Existing upstream code therefore already tries to clean the pages for WC BOs; why it does not clean the zeroed lines here is not established.** Candidates [?]: the branch condition, the sync being a no-op for this device, or the zeroing happening after the sync.
- `panfrost_mmu.c:685` `dma_map_sgtable()` is only on the heap-growth path; the normal mapping path is `drm_gem_shmem_get_pages_sgt()` at `:477`.
- Device has no `dma-coherent` (v30 DTS), so `pfdev->coherent` should be false and BOs WC; `of/address.c:1022` is the generic `of_dma_is_coherent()` check. Whether `pfdev->coherent` is actually false at runtime is **not verified**.

**Workaround that works today (no rebuild):** `LD_PRELOAD=/root/shim4.so SHIM_MODE=flush ./gpu1.sh 1`. It only cleans a BO's lines at `mmap` time (after `CREATE_BO`/`MMAP_BO`), so it does not cover pages the kernel reuses or re-zeroes later. Treat it as a workaround, not the fix. Files on the phone: `/root/shim.c`, `shim2.c`, `shim3.c`, `shim4.c` (+ `.so`), `/root/gpu1.sh`.

**Next (the one rebuild worth doing; nothing built yet):**
1. Read-only, from the PC: `sed -n 440,470p`, `sed -n 540,630p` of `panfrost_gem.c` (`should_map_wc()` and the sync block), and `grep -n 'coherent' panfrost_device.c panfrost_drv.c`.
2. Phone: `cat /sys/devices/platform/18500000.gpu/of_node/dma-coherent` (expect "No such file").
3. Write a kernel patch that cleans the BO pages after allocation/zeroing (candidates: fix the existing sync block's condition, or an explicit `dcache_clean_poc` over the pages, same family as the `dcache_inval_poc` call used in the 11.27 dump patch). Use `assert count == 1` anchors, confirm `grep -a -c` of a unique string in `Image` before flashing, keep `boot-mainline30gpu.img` as fallback.
4. After the fix: run the flush-less `none` mode 8+ times; all must pass before declaring Phase 4 done. Then remove the 11.27 descdump, v34 TZ-restore SMC, and the v32/v33 S2MPU probe leftovers from the GPU image if still present.

**Roadmap (11.20) update:** Phase 4 (a real GPU workload) is **reached with the workaround** (clear + readback correct, jobs executed), not yet without it. Phase 3 (power domain, real clock, DT wiring) and Phase 5 remain open.

### 11.29 Kernel fix (v37 `patch_panfrost_wcflush.py`): GPU clear+readback passes 10/10 with no shim (2026-10-17 18:44) — measured

**Change.** `patch_panfrost_wcflush.py` (backup `panfrost_gem.c.pre-wcflush`, `step37.sh` = `step36.sh` with `OUT=boot-mainline37gpu.img`) replaces `.mmap = drm_gem_shmem_object_mmap` in `panfrost_gem_funcs` with `t2s_panfrost_gem_mmap()`. For write-combined, non-heap, non-imported BOs it runs `dcache_clean_inval_poc()` over every sg page through the linear map, then calls the normal shmem mmap. This is the kernel equivalent of the 11.28 `dc civac` shim, at the same point (userspace mmap, before Mesa writes). Not isolated from the rest of the v36-era image (descdump, v34 TZ SMC still present). Built after re-registering qemu binfmt (a `exec format error` from the arm64 build container meant the binfmt handler had been lost; `sudo docker run --privileged --rm tonistiigi/binfmt --install arm64`, lost again at reboot).

**Result [B] (`boot-mainline37gpu.img`, valid patched-Mesa env via `/root/gpu1.sh`, no `LD_PRELOAD`).** 10/10 runs: `GL_RENDERER=Mali-G78 MC14 (Panfrost)`, `clear: 0/4096 pixels wrong; px[0]=ff0000ff`. `dmesg | grep -c 'js fault'` = 0. Before the fix the same test failed every time (4096/4096 wrong), so this is the first working GPU path without a userspace workaround. The shim is no longer needed.

**Open items.**
- **Coherence line found [B]** (`journalctl -k`, the `dmesg` ring had rotated): `t2s-wcflush: map_wc 1 dev_is_dma_coherent 0 heap 0`, and the string is in `Image` (count 1). So BOs are write-combined and the DMA layer correctly treats the GPU as **non-coherent**. That **eliminates** the hypothesis that `dma_map_sgtable()`'s clean was skipped as a no-op. The `dma_map_sgtable()` clean should therefore have run at BO creation, yet dirty lines still clobbered Mesa's writes; remaining explanations are (a) something re-dirties the pages between `panfrost_gem_open`/`panfrost_mmu_map` and the userspace mmap, or (b) the sync does not cover the zeroed lines **[?]**. Not resolved; the mmap-time clean works empirically. A cheap discriminator for later (not needed for function): move the clean into `panfrost_mmu_map()` after `drm_gem_shmem_get_pages_sgt()` and see whether it still passes.
- Only the single clear+readback test was run. Not yet tested: other `gputest` stages (draw, shaders, texture), a cold boot, repeated runs over time, a real compositor/GL client.
- Cost: every BO mmap now cleans+invalidates the whole BO; fine for now, could be narrowed to the first mapping.
- Root-cause mechanism (stale dirty zero lines evicted over write-combined writes) is still inferred from the shim bisect, 11.28.
- Cleanup before a final image: descdump (11.27), v34 TZ-restore SMC (11.26), v32/v33 S2MPU probe/index sweep code (11.25) if still present; the TZ SMC and S2MPU routes were not the cause.
- GPU roadmap: Phase 4 reached on the kernel side for a basic clear; Phase 3 (real G3D clock via ACPM id 11, power domain, DT wiring) and Phase 5 (stability, thermal, display path) remain open.

### 11.30 Stage 2 passes; residual ~1% failure rate is NOT the cache clobber (2026-10-17 18:56) — measured + inference

**Stage 2 [B].** `/root/gpu1.sh 2` (`gputest` has stages 1 and 2 only; `3` just reruns 2): stage 1 clear+readback and stage 2 "shader + draw (tiler/vertex/fragment jobs)" both `0/4096 pixels wrong`, `px[0]=00ff00ff` for the draw. First proof that Mesa-compiled shaders and the tiler/vertex/fragment job chain execute correctly on this GPU.

**Correction to 11.29:** "10/10 passes" was too small a sample. A 50-run loop of stage 2 gave 48 pass / 2 fail (stage 1 readback `4096/4096 wrong`, stage 2 passed in the same runs). The deterministic failure is gone; a residual failure remains.

**Failure-rate measurements [B]** (stage 2 loop, valid Mali renderer, kernel v37 image):

| Test | Failures |
|---|---|
| first 50-run loop, no shim | 2/50 |
| `auto` (default runtime PM) | 1/100 |
| `pm_on` (`power/control = on`, GPU never suspends) | 3/100 |
| `shim_flush` (`LD_PRELOAD=/root/shim4.so SHIM_MODE=flush`, extra userspace `dc civac`) | 0/100 |
| interleaved 300-run loop: `auto` | 3/300 |
| interleaved 300-run loop: `shim_flush` | 1/300 |

Pooled no-shim rate about 6/450 (1.3%). The shim is not significantly better (3/300 vs 1/300 is within noise; 1% vs 0.3% needs over 1000 runs per arm to separate). `pm_on` is no better than `auto`, so runtime suspend/resume is probably not the cause **[I, small numbers]**. In the 300-run loop 4 runs failed but only 2 `js fault` lines were logged: two failures without a logged fault (silent wrong pixels, or log loss) **[?]**.

**Fault log [B]** (`journalctl -k`; the `dmesg` ring rotates; `grep -i oops` also matches `ramoops` boot lines, ignore those): six `js fault` lines seen so far, all on the first jobs at fixed GPU VAs:
- `js=1 JOB_BUS_FAULT head=0xa11e380` (once)
- `js=0 TILE_RANGE_FAULT head=0xa00b180` (4 times)
- `js=0 TILE_RANGE_FAULT head=0xa11e780` (once)
Earlier (before the v37 kernel fix) the single deterministic failure was `DATA_INVALID_FAULT`.

**Descriptor dump of all six residual faults [B] (the 11.27 `t2s-desc` code is still in the image):** in every case the job header is **intact**, words 4+ valid (`00010012` or `00010016`, job pointers such as `0a00b003`, `0a11e540`), and **A (CPU view) == B (DRAM)**. So these failures are **not** the stale-cache clobber of 11.28; that bug is fixed by the v37 kernel hook.
- `TILE_RANGE_FAULT` blocks: header words 0-3 = `00000059 00000000 00200000 00000000` (status `0x59`, fault pointer `0x00200000`, not the head address as in the old `DATA_INVALID_FAULT` case).
- `JOB_BUS_FAULT` block: words 0-3 all zero (GPU wrote nothing back), words 4+ valid.

**Reading [I, unverified].** A tile-range fault means the fragment job found tile data out of range, i.e. bad tiler output (polygon lists/heap) or a bad framebuffer descriptor, not a bad job header. The fault pointer `0x200000` equals 2 MiB, the size Panfrost uses to grow tiler heaps; this may be coincidence **[?]**. GPU-only BOs (tiler heap, never CPU-mapped) are skipped by the v37 hook (`!bo->is_heap`, and only BOs that userspace mmaps are cleaned), and heap pages are mapped on demand through the MMU fault path (`panfrost_mmu.c:~596-710`, `dma_map_sgtable`). The earlier unexplained fact that `dma_map_sgtable()`'s cache clean evidently does not protect normal BOs (11.29: device is non-coherent, `dev_is_dma_coherent 0`) could affect heap pages the same way **[?]**. Other candidates: a race or timing issue in the first jobs, Mesa model values copied from G57 (11.22), G78 hw feature/issue masks (11.16).

**Next (no rebuild first):** correlate failures with `panfrost-mmu` IRQ activity per run (a failing run that raised the MMU counter points at heap growth). Command: per run, sum the `panfrost-mmu` line of `/proc/interrupts` before and after `gpu1.sh 2`, tally (delta, failed) pairs over 300 runs. Only if that points at heap growth, extend the kernel clean to heap pages (`panfrost_mmu_map_fault_addr` after `dma_map_sgtable`) and to BOs never CPU-mapped, in one patch. Otherwise park as a known ~1% issue and continue with the Phase 3 items (real G3D clock via ACPM id 11, power domain, thermal) before relying on the GPU.

**Debug leftovers still in the image (remove before a final image):** 11.27 descdump (`t2s-desc`), v34 TZ-restore SMC (11.26), v32/v33 S2MPU probe code (11.25) if present, the `t2s-wcflush` info line (harmless, one line).

### 11.31 Display path: Mali renders to fb0 and into a GNOME window; GNOME compositing stays on llvmpipe (2026-10-17 19:37) — measured + inference

**Framebuffer test [B].** `/root/gpufb.c`: offscreen Panfrost render at 1080x2400, `glReadPixels`, CPU swizzle, write to `/dev/fb0` (simple-framebuffer, 32 bpp, stride 4320, BGRA offsets r16 g8 b0), GDM stopped. First run printed `GL_RENDERER=(null)` and a black screen: `eglChooseConfig` without `EGL_SURFACE_TYPE, 0` found no config, so no context existed (invalid run). Fixed run: `Mali-G78 MC14 (Panfrost)`, 158 frames, 15.8 fps, colour plasma visible, `js fault` stayed 6. fps is the copy path, not the GPU.

**GNOME on the Mali does not work [B].**
- Global `/etc/environment.d` override (`LD_LIBRARY_PATH=/opt/mesa-g78/lib`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost`, vendor/DRI vars): gnome-shell failed with `Failed to open gpu '/dev/dri/card1': No suitable mode setting backend found`, `card0: Failed to create gbm device`, `No GPUs found`; GDM gave up. Reverted by deleting the file; GDM and GNOME came back.
- DRM layout: `card0` = simple-framebuffer (display), `card1` = panfrost (render-only, no connectors), `renderD128`. Mutter has no KMS device that can use the Mali. `/opt/mesa-g78/lib/dri` does not exist (driver is inside `libgallium`), so `LIBGL_DRIVERS_PATH` there is a no-op.
- `kmsro` is not a valid `gallium-drivers` value in Mesa 26.2.4 (support is built into panfrost). Rebuilt Mesa with `-Dplatforms=wayland` (about 20 min, install clean; the one `error:` grep hit was `-Wno-error`). Surfaceless still passes `gpu1.sh 2`.
- `es2gears_wayland` on our Mesa: `failed to create dri2 screen` (as `alarm` and as root, IRQs unchanged); system Mesa run is llvmpipe (`failed to get driver name for fd -1`, Zink `VK_ERROR_INCOMPATIBLE_DRIVER`).
- Mutter does advertise `zwp_linux_dmabuf_v1` v3 with XR24/RG16 etc. (`wayland-info`), so the missing piece is device selection, not formats. Root cause **[I, unverified]**: no render/KMS device advertised to clients.

**Works: Mali render in a GNOME window [B].** Two processes so the Mesa stacks never share one: `/root/gpurender` (our Mesa, surfaceless, writes BGRA frames to stdout) piped into `/home/alarm/gpuview` (system SDL2, `SDL_VIDEODRIVER=wayland`, `wl_shm` window, 540x1200). An in-process attempt (`gpuwin`) segfaulted after `dri2` failures (SDL + our Mesa clash, and `/root` is mode 700 for `alarm`). Result: `Mali-G78 MC14 (Panfrost)`, 430 frames, 30.5 fps, `panfrost-job` IRQs 7332 -> 9052, `js fault` stayed 6, window looked smooth.

**GPU-only benchmark [B]** (`gpurender N bench`, 540x1200, `glFinish` each frame, 5 s): 1 octave 681.9 fps, 8 octaves 206.3 fps, 32 octaves 59.8 fps. Streamed (8 octaves, shader does BGRA swizzle, no CPU loop): render side 28.8 fps, viewer 30.5 fps, IRQs 18534 -> 20262, `js fault` still 6. Removing the CPU swizzle did not change the streamed fps, so the limit is `glReadPixels` + pipe + `wl_shm` copy; which stage dominates is **not measured**.

**Not checked:** G3D temperature after the 32-octave run (`t2s-tmu/temp`; the CPU governor does not watch G3D); pixel-exact failure rate of the ~1% residual (11.30) in these workloads; GPU clock is still the bootloader value.

**Copy-path timing [B] (19:39).** `gputime` (offscreen, 540x1200, stdout to /dev/null, 200 frames): draw+`glFinish` 0.89 ms, `glReadPixels` 3.68 ms per frame (about 4.6 ms total, roughly 200 fps possible). G3D temperature (TMU tz 3) 52 C before, 53 C after three 32-octave runs; those runs gave 59.8 / 59.8 / 59.5 fps, so no heat-related drop; `js fault` stayed 6. The 32-octave result sits at about 60 fps every time (cap vs real cost not separated). Viewer timing (`gpuview2`, system SDL2, Wayland `wl_shm`, 1 octave): 461 frames, 32.7 fps; per frame pipe read 9.10 ms (mostly waiting on the slow consumer, i.e. backpressure), pixel copy 0.68 ms, **`SDL_UpdateWindowSurface` 20.76 ms**. So the ~30 fps limit is the desktop's buffer commit/compositing of the `wl_shm` window, not the Mali, `glReadPixels`, the pipe or the copy. Likely CPU compositing by GNOME on llvmpipe at the low CPU boot clocks **[I, not measured]**.

**Next (item 0 answered more decisively by 11.32, which removes GNOME entirely):** (0) cheap checks on the 20.8 ms: raise CPU clocks with the governor (`t2s-gov` `max 3`, `on`) and rerun, and try a 270x600 window to see if it scales with pixel count; (1) ~~time `glReadPixels`, pipe write and `SDL_UpdateWindowSurface` separately~~ done above; (2) long pixel-exact loop against a CPU reference; (3) Phase 3: real G3D clock via ACPM id 11 plus a G3D thermal limit; (4) GPU compositing needs a KMS driver for the panel (DPU), a large separate project. Phone helper files: `/root/gpufb.c`, `gpurender.c`, `gpuview.c`, `/home/alarm/gpuview`, `/opt/mesa-g78` (Wayland-enabled build; source in `/root/mesa-build-src`).

### 11.32 Direct to simpledrm, no compositor: GNOME compositing was the 30 fps wall (2026-10-17) — measured + inference

**Test [B].** `/root/gpudrm.c` (run as root, `systemctl stop gdm` first, `systemctl start gdm` after; it restores the saved CRTC on exit). Opens `/dev/dri/card0` (driver `simpledrm`), takes DRM master, sets the connector's native mode `1080x2400` (crtc 37, connector 39) on two dumb buffers (XRGB8888). Each frame: Panfrost offscreen render (surfaceless EGL, FBO, shader outputs `.bgr` so the `GL_RGBA` readback bytes are already XRGB8888), `glReadPixels` into a malloc buffer, one memcpy into the back dumb buffer, then flip. `drmModePageFlip` failed on the first frame and the program fell back to `drmModeSetCrtc` (both runs report `SetCrtc`; the errno line was not in the pasted output). Env as before: `LD_LIBRARY_PATH=/opt/mesa-g78/lib`, `__EGL_VENDOR_LIBRARY_FILENAMES=.../50_mesa.json`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost`, `EGL_PLATFORM=surfaceless`. `GL_RENDERER=Mali-G78 MC14 (Panfrost)`.

| Run | fps | draw+readback | copy to dumb buffer | flip (`SetCrtc`) | panfrost-job IRQs | js fault |
|---|---|---|---|---|---|---|
| 1 | 35.5 (533 frames) | 18.74 ms | 1.02 ms | 8.42 ms | 25500 -> 27632 (about 4/frame) | 6 -> 6 |
| 2 (+ `glFinish` after the draw) | 22.1 (334 frames) | 33.64 ms | 1.38 ms | 10.18 ms | 27632 -> 28968 (about 4/frame) | 6 -> 6 |

`glFinish` (Mali draw only) in run 2 = **6.03 ms/frame**, so the GPU alone could do about 160 fps at 1080x2400, and `glReadPixels` was the rest (about 27.6 ms in run 2; run 1 allows at most 12.7 ms). The Mali did the same work in both runs (about 4 IRQs per frame); copy and flip also got slower in run 2 (1.02 -> 1.38 ms, 8.42 -> 10.18 ms), which points at a system-wide slowdown such as CPU clocks or thermal state rather than the GPU **[I, not measured; the CPUs are still at the A55 1066 / A78 1040 / X1 1040 MHz boot clocks]**. Run-to-run variance on this phone is large.

**Conclusions.**
- **[B]** Mali -> panel works with no Mutter, llvmpipe or `wl_shm`: 35.5 fps at 2.59 Mpixel, versus about 30 fps at 0.65 Mpixel through GNOME (11.31).
- **[I]** GNOME's `SDL_UpdateWindowSurface` cost 20.8 ms per 0.65 Mpixel; here copy plus flip cost about 9.4 ms per 2.59 Mpixel, roughly 10x cheaper per pixel. This supports (does not prove) that the 11.31 wall was CPU compositing in GNOME.
- **[B]** simpledrm's copy to the bootloader framebuffer is not the limit from a dumb buffer: 8.4 ms per frame would allow about 119 fps.
- **[B]** `glReadPixels` (CPU detile and copy of 10 MB) is the dominant cost of this path, and it scales linearly with pixel count (4.6 ms at 540x1200 in 11.31, 18.7 ms at 1080x2400).

### 11.33 Zero-copy scanout works: Panfrost GBM buffer imported into simpledrm (2026-10-17) — measured + inference

**Test [B].** `/root/gpuzc.c` (same stop/start gdm procedure). Opens `/dev/dri/card0` (simpledrm, KMS) and `/dev/dri/renderD128` (panfrost, render), `gbm_create_device(renderD128)` (backend `drm`; GBM comes from the `/opt/mesa-g78` build: `libgbm.so.1` and `gbm/dri_gbm.so`, run with `GBM_BACKENDS_PATH=/opt/mesa-g78/lib/gbm`), `gbm_surface_create(1080x2400, XRGB8888, RENDERING|LINEAR)`, EGL via `eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR)` with a config whose native visual id is XRGB8888, `eglSwapInterval(0)`. Each frame: draw, `eglSwapBuffers`, `gbm_surface_lock_front_buffer`, and for a buffer seen for the first time `gbm_bo_get_fd` -> `drmPrimeFDToHandle(simpledrm fd)` -> `drmModeAddFB2` (framebuffer id cached in the bo user data), then `drmModeSetCrtc` with that fb. **simpledrm accepted the foreign dma-buf**: `first import ok: stride 4352 modifier 0x0` (linear, 1080*4 = 4320 padded to 4352), 2 distinct buffers imported, no errors. There is no `glReadPixels` and no CPU memcpy of the frame.

| Run | fps | render+swap | lock/import | `SetCrtc` (simpledrm copy) | panfrost-job IRQs |
|---|---|---|---|---|---|
| `glFinish` every frame | 10.3 (104 frames) | 11.82 ms | 0.00 ms | 85.15 ms | 28968 -> 29176 (2/frame) |
| `NOFINISH=1` (no `glFinish`) | 38.4 (385 frames) | 0.15 ms | 0.00 ms | 25.88 ms | 29176 -> 29946 (2/frame) |

`js fault` stayed 6 -> 6 over both runs. The operator reported the no-finish run as "1000% smoother" (subjective; no pixel or tearing check was made).

**Reading [I, not verified].**
- The CPU spends 0.15 ms per frame submitting; the Mali does about 6 ms in the background (11.32). The CPU only waits when it must (`SetCrtc`).
- With no `glReadPixels`, the whole remaining cost is simpledrm copying the imported buffer into the bootloader framebuffer: 25.9 ms from the Mali's GBM buffer versus 8-10 ms from a CPU dumb buffer (11.32). A likely reason is that the GPU buffer is mapped write-combined or uncached for the CPU on arm64, so the copy reads it slowly; **not measured**. Part of the 25.9 ms may also be an implicit-fence wait for the Mali to finish (that run has no explicit sync), so copy time and wait time are not separated.
- The first run's `SetCrtc` of 85 ms is unexplained (the GPU should have been idle at that point); given the variance seen in 11.32 it should be repeated before it is interpreted **[?]**.
- Per-frame Mali IRQs drop from about 4 (readback path, 11.32) to 2 (zero-copy path); cause not investigated.
- Full-screen animation through simpledrm cannot beat roughly 40 fps whatever the GPU does, because simpledrm copies the whole buffer on every update. Partial updates (damage clips) would scale with the changed area; not tested.

**Next options (no kernel work first):** (a) repeat 11.32/11.33 3x with CPU clocks pinned high via `t2s-gov` (`max 3`, `on`) and log temperatures, to separate copy time from fence wait and from clock effects; (b) a kernel module that exports the bootloader framebuffer region as a dma-buf so Panfrost renders straight into scanout memory (about 100-200 lines; no vsync, likely tearing unless the region holds two frames; assumes the panel keeps scanning that region, which the working `fb0` path suggests but is unconfirmed); (c) test a wlroots compositor (`sway`/`labwc`) with `WLR_DRM_DEVICES=card0:card1`-style render/scanout split so composition itself runs on the Mali (done in 11.34: it works after a simpledrm pitch patch); (d) the real fix, a KMS driver for the panel (DPU: DECON, DSIM, panel, probably DSC), a large separate project that this data suggests is optional for ~40 fps and required for vsync/tear-free 60 fps and power management. Phone helper files added: `/root/gpudrm.c`, `/root/gpuzc.c`, logs `/root/gpudrm.log`, `/root/gpudrm2.log`, `/root/gpuzc.log`. Remember `systemctl start gdm` after any of these if the script is interrupted.

### 11.34 cage (wlroots) composites on the Mali and scans out through simpledrm; Panfrost GL client works; Minecraft prerequisites (2026-10-17) — measured + inference

**Desktop GL on the Mali [B].** `eglinfo -B` under our Mesa (`/opt/mesa-g78`, 26.2.4, surfaceless): default is OpenGL core **3.1** and compatibility **3.1** (GLSL 1.40), ES 3.1. With `PAN_MESA_DEBUG=gl3` it reports core **3.3** and compatibility **3.3** (GLSL 3.30), ES 3.1. The flag is described by third parties as experimental; which 3.3 features are missing is not known and Minecraft shader behaviour is untested. Minecraft 1.17+ needs GL 3.2 core (so needs the flag); versions up to about 1.16 use legacy GL (compatibility profile, 3.1 default may suffice, not tested).

**wlroots on simpledrm, step by step [B].**
1. `cage -D -- es2gears_wayland` with `LIBSEAT_BACKEND=builtin` failed at session setup (`No backend matched name 'builtin'`; this libseat has no builtin backend). Fix: run `seatd` (`SEATD_VTBOUND=0 seatd -g root &`) and `LIBSEAT_BACKEND=seatd`.
2. With seatd, wlroots drove simpledrm up to modeset (`Initializing DRM backend for /dev/dri/card0 (simpledrm)`, atomic interface, `ADDFB2 modifiers supported`, 1 CRTC, 1 plane, connector `Unknown-1` 1080x2400 @ 60 Hz, XR24). Then it failed: wlroots allocated the output buffer as a 1080x2400 DRM dumb buffer (`gbm_create_device failed` on card0 first, simpledrm has no GBM) and Mesa refused to import it: `MESA: error: WSI pitch not properly aligned`, `eglCreateImageKHR failed: EGL_BAD_ALLOC (createImageFromDmaBufs failed)`. simpledrm's dumb pitch was 1080 x 4 = 4320 bytes (4320 mod 64 = 32); the Panfrost GBM buffer in 11.33 had stride 4352 (68 x 64). Mismatch with a 64-byte requirement is the **[I]** cause; the exact alignment Panfrost needs was not read from source.
3. Check that wlroots can scan out through simpledrm at all (no vblank, flips): `WLR_RENDERER=pixman` with `foot` (`wl_shm`, a loop printing `date +%T.%N` every 0.1 s): the long lines of numbers were visible on the panel and updated, no `ERROR`, `flip`, `vblank` or `commit` lines. So the missing vblank on simpledrm is **not** a blocker for wlroots **[B, visual + log grep]**. (An earlier pixman run with `es2gears_wayland` was inconclusive: the client crashed.)

**Kernel patch `patch_simpledrm_pitch.py` [B applied, effect B].** Edits `drivers/gpu/drm/sysfb/simpledrm.c` (backup `simpledrm.c.pre-pitch`): adds `simpledrm_dumb_create()` = `drm_mode_size_dumb(dev, args, SIMPLEDRM_PITCH_ALIGN /*64*/, 0)` then `drm_gem_shmem_create_with_handle()`, and sets `.dumb_create = simpledrm_dumb_create` next to `.gem_prime_import = drm_gem_shmem_prime_import_no_map` in the driver ops (replacing `DRM_GEM_SHMEM_DRIVER_OPS`; `DRM_FBDEV_SHMEM_DRIVER_OPS` untouched). Kernel facts from the tree: `drm_gem_shmem_dumb_create()` calls `drm_mode_size_dumb(dev, args, 0, 0)`; `drm_mode_size_dumb` and `drm_gem_shmem_create_with_handle` are both exported. The first script version asserted on `static const struct drm_driver`, which does not match this tree, and aborted without changing the file; the second version matches the plain `struct drm_driver` token and inserts the function before that declaration line. The image tag for the build that contains this patch is not recorded here.

**Result after the patch [B].** `cage` with `WLR_DRM_DEVICES=/dev/dri/card0 WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128 WLR_RENDERER=gles2` (Mali compositing, simpledrm scanout), `foot` clock client: smooth, no `pitch` or `eglCreateImageKHR` errors in the log, panfrost-job IRQs 0 -> 838 (counters were reset by a reboot), `js fault` 0. The only remaining wlroots error is `gbm_create_device failed` on card0 (expected, simpledrm has no GBM; buffers fall back to dumb) **[I]**. `cage` log confirms: `Opening DRM render node '/dev/dri/renderD128' from WLR_RENDER_DRM_DEVICE`, EGL device `/dev/dri/card1`, `EGL driver name: panfrost`, `GL renderer: Mali-G78 MC14 (Panfrost)`; Panfrost advertises linear, `16X16_BLOCK_U_INTERLEAVED` and AFBC modifiers for dmabuf formats. So the compositor renders on the Mali straight into simpledrm's own dumb buffers, no readback, no CPU frame copy.

**GL client under cage [B].**
- `weston-simple-egl` (rainbow rotating triangle, "very smooth"): panfrost-job IRQs 840 -> 17430 over about 20 s (about 830/s) and 17442 -> 26833 over 12 s (about 780/s), versus about 56/s for the `foot` test; fps lines `952 frames in 5 seconds: 190.4 fps` and `1145 frames in 5 seconds: 229.0 fps` (needed `stdbuf -oL` to see them); `js fault` stayed 0. The IRQ rate counts compositor plus client jobs, and the fps is unthrottled (simpledrm has no vblank), so how many frames reach the panel was not measured.
- **Proof of client renderer:** `eglinfo -B` run as a cage child (`cage -D -- sh -c 'eglinfo -B ...'`) printed `Mali-G78 MC14 (Panfrost)` for core, compatibility and ES profiles on the **Wayland**, GBM, Surfaceless and Platform Device platforms, exit 0. So a Wayland client under cage gets Panfrost; this is the path a GLFW window will use.
- **Clients that crash [B], cause unknown [?]:** `es2gears_wayland` segfaults (signal 11) in every setup tried (GNOME 11.31, cage+pixman, cage+Mali, 2.3 to 5 s in); `es2_info` fails with `eglGetDisplay() failed` (exit 255; it uses the default display path, not Wayland). Neither points at Panfrost; use `weston-simple-egl` and `eglinfo` as test clients.

**Not measured / open [?].** Stale or torn frames (the Mali is not cache-coherent, 11.28; simpledrm copies the buffer with the CPU; only visual smoothness seen so far); actual panel fps; input (all cage tests ran with `WLR_LIBINPUT_NO_DEVICES=1`, so no keyboard, mouse or touch yet); CPU clocks (still the 1 GHz boot defaults; Java is single-thread heavy); behaviour of Prism's Qt UI and Java under cage; Minecraft with `PAN_MESA_DEBUG=gl3`.

**Next, toward Prism Launcher + Minecraft.** (1) `pacman -Ss prismlauncher; pacman -Ss glfw; pacman -Ss jre17-openjdk` to see what Arch Linux ARM carries (Prism may need a build or AppImage). (2) Set up the instance and account under GNOME first (software GL is fine): Minecraft 1.20.1, Java 17, Prism "use native GLFW" (Mojang's bundled GLFW is X11-only; the X11 route would go through cage's XWayland as an extra risk). (3) Launch under cage from a shell with Mesa vars set only for the game process (`LD_LIBRARY_PATH=/opt/mesa-g78/lib`, `__EGL_VENDOR_LIBRARY_FILENAMES`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost`, `PAN_MESA_DEBUG=gl3`), not for Prism's Qt process. (4) Input: get USB keyboard and mouse or touch working under cage (drop `WLR_LIBINPUT_NO_DEVICES=1`, check seatd/libinput access). (5) Raise CPU clocks via `t2s-gov` and watch temperatures (2 GHz hit 68 C in 5 s under all-core load, section 10). Phone test helpers: the `cg()` shell function and `/root/cage*.log`, `/root/eglinfo.txt`, `/root/es2info.txt`; scripts always need `systemctl stop gdm` first and `systemctl start gdm` after (kill the seatd child too). **Update: a GDM-launched labwc session now does this without stopping GDM, see 11.35; USB keyboard input is blocked on USB host mode, section 12.**

### 11.35 GDM login into a Mali-composited desktop: `labwc` session (2026-10-17) — measured + inference

**Goal.** Stop running the desktop on llvmpipe and CPU `wl_shm` copies: log in through GDM into a session whose compositor renders on the Mali.

**Why GNOME itself still cannot do it [B + I].** The 11.31 failure had two separate errors: `card1` (Panfrost, render-only) gives `No suitable mode setting backend found` because mutter wants every GPU to have KMS, and `card0` (simpledrm) gives `Failed to create gbm device` because Mesa's GBM cannot wrap the simpledrm fd. The second one is the real blocker and was not retried; mutter version and render-only-GPU support were not checked. A wlroots compositor avoids both: render on `renderD128`, scan out through dumb buffers on `card0` (11.34). GNOME stays the default session; the GDM greeter itself still runs on llvmpipe, which is fine for a static login screen.

**What was set up [B].**
- Packages: `labwc`, `foot`, `mesa-utils` (`pacman -S --needed`). User `alarm` added to `render`, `video`, `input`.
- `/usr/local/bin/s21-mali-session` (executable): exports `LD_LIBRARY_PATH=/opt/mesa-g78/lib`, `__EGL_VENDOR_LIBRARY_FILENAMES=/opt/mesa-g78/share/glvnd/egl_vendor.d/50_mesa.json`, `GBM_BACKENDS_PATH=/opt/mesa-g78/lib/gbm`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost`, `WLR_DRM_DEVICES=/dev/dri/card0`, `WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128`, `WLR_RENDERER=gles2`, `XDG_SESSION_TYPE=wayland`, `XDG_CURRENT_DESKTOP=labwc`, then `exec labwc > /tmp/mali-session.log 2>&1`.
- `/usr/share/wayland-sessions/s21-mali.desktop` (`Name=S21 Mali (labwc)`, `Exec=/usr/local/bin/s21-mali-session`). The list in that directory is `gnome.desktop labwc.desktop s21-mali.desktop weston.desktop`.
- **The GDM gear icon is not visible on the phone's screen**, so the session was chosen over SSH by writing `/var/lib/AccountsService/users/alarm` (`[User]`, `Session=s21-mali`, `XSession=s21-mali`; the file did not exist before, `alarm.bak` holds the earlier content) and running `systemctl restart gdm`. Revert to GNOME: `mv /var/lib/AccountsService/users/alarm.bak /var/lib/AccountsService/users/alarm && systemctl restart gdm`.
- No seatd needed: under GDM logind provides the seat (seatd in 11.34 was only for the GDM-stopped case).

**Result [B] (kernel `#225`-era image, session logged in on the phone).**
- `/tmp/mali-session.log`: only `gbm_create_device failed` (expected, simpledrm has no GBM, falls back to dumb buffers) and a libinput complaint about `sec_touchproximity` (`kernel axis range [0, -1] ... too extreme`, harmless); no `pitch` or `eglCreateImage` errors. `XCURSOR_*` and a `foot` locale warning only.
- Compositor environment confirmed through `/proc/<labwc pid>/environ` (panfrost, `WLR_*`, `LD_LIBRARY_PATH`, `GBM_BACKENDS_PATH`).
- `eglinfo -B` run as `alarm` inside the session (our Mesa env): `Mali-G78 MC14 (Panfrost)` for core, compatibility and ES profiles on the GBM, **Wayland** and Surfaceless platforms.
- `panfrost-job` IRQs: 1192 right after login, 3436 to 3717 over 5 s idle (about 56/s, cause not checked; probably compositor repaints for the clock/cursor, **[?]**).
- Load test `weston-simple-egl` for 12 s: `1237 frames in 5 seconds: 247.4 fps`, IRQs 4878 to 13855 (about 750/s), `js fault` count 0. The fps is unthrottled (simpledrm has no vblank); the panel is still limited by simpledrm's CPU copy to roughly 40 fps (11.33).
- TMU after the load: BIG 48 C, MID 47, LITTLE 47, G3D 50 C, ISP 46, NPU 47, CP 48; clocks still A55 1066 / A78 1040 / X1 1040 MHz.
- Operator, subjective: the labwc menu appears on tap, touch works, dragging the `foot` window is "very fast and smooth". No frame-rate, tearing or stale-frame measurement was made.

**Input facts [B].** `/proc/bus/input/devices` before any USB device: `gpio-keys-polled` (event0), `gpio-keys-polled-hall` (event1), `sec_touchscreen` (event2), `sec_touchpad` (event3), `sec_touchproximity` (event4). `libinput list-devices | grep -E 'Device:|Capabilities:'` printed nothing when run as root over SSH (the filter hid whatever message libinput gave; the raw output was not captured). The USB keyboard did not work: see section 12.

**Desktop background.** labwc draws none by default. The suggested fix (not confirmed applied): `pacman -S swaybg`, then `~/.config/labwc/autostart` containing `swaybg -c '#1e2a3a' &`, owned by `alarm`.

**Open [?].** Visible fps and tearing on the panel, CPU load of the compositor, whether `weston-simple-egl` frames all reach the panel, why idle IRQs sit near 56/s, GTK/Qt app behaviour with our Mesa env inherited (launch such apps with `env -u LD_LIBRARY_PATH -u __EGL_VENDOR_LIBRARY_FILENAMES -u MESA_LOADER_DRIVER_OVERRIDE` if they misbehave), a panel/launcher, and the original goal of Prism/Minecraft (11.34 next steps still apply).

---

### 11.36 Exynos2100 display/KMS investigation: vendor DECON/DPP/DSIM resources and implementation decision (2026-10-23) — source inspection

**Current working display path [B]:** the bootloader framebuffer at `0xfa000000` is still handed to Linux as `/chosen/framebuffer@fa000000`, and `simpledrm` is `/dev/dri/card0`; Panfrost is the separate render device (`card1` / `renderD128`). Panfrost rendering and the `labwc` desktop work, but the display KMS device remains simpledrm, whose update path copies into the bootloader framebuffer. The DECON/DPP raw-register flip experiment previously demonstrated that the hardware can latch a different source address; that experiment is not a driver and does not establish correct DRM synchronization, buffer mapping, or error handling.

**Active boot DT [B]:** compatible values include `samsung,t2s` and `samsung,exynos2100`. It does **not** currently expose the vendor DECON/DPP/DSIM platform nodes. The only display node seen in the active tree is the simple framebuffer. Thus enabling a Kconfig symbol alone cannot bind a native display driver: the required display devices/resources are absent from the boot DT.

**Vendor reference [V]:** `kernel/arch/arm64/boot/dts/exynos/exynos2100.dts` contains the reference platform descriptions. DECON0 is at `0x19F00000`; its vendor node supplies five register resources around `0x19f00000`, `0x19f10000`, `0x19f20000`, `0x19f30000`, and `0x19f70000`. DECON1–3 are at `0x19F01000`, `0x19F02000`, and `0x19F03000`. The vendor node also has GIC-encoded interrupt specifiers and non-mainline properties including `max_win`, `default_win`, `default_ch`, `psr_mode`, `trig_mode`, `dsi_mode`, `out_type`, `out_idx`, `ppc`, `dpp_cnt`, `dsim_cnt`, and `decon_cnt`. The values printed in the vendor DTS are not Linux virtual IRQ numbers and must not be copied as such.

**Vendor DECON driver [V]:** `kernel/drivers/video/fbdev/exynos/dpu30/decon_core.c`, OF compatible `samsung,exynos9-decon`. `decon_probe()` (`~5907`) allocates `decon_device`, parses vendor DT settings, initializes vendor locks/wait queues/threads/timeline, performs shutdown/reset, maps resources, registers subdevices/windows, sets up runtime PM, and calls `decon_initial_display()`. `decon_init_resources()` (`~5505`) maps five DECON resources. On DSI output it also obtains clocks and registers IRQs. The same vendor module init registers panel, MCD HDR, DPP, FCMD, DSIM, DisplayPort and DECON platform drivers.

The DT parser `decon_parse_dt()` (`~5324`) reads the vendor properties listed above, plus settings such as `chip_ver`, counts, and `pd_name`. It is not a small standalone DRM probe: the rest of the probe expects Samsung vendor display services, panel drivers, clock/power sequencing, DPP registration and other fbdev-era infrastructure. **Do not transplant `decon_probe()` wholesale into the mainline DRM driver.** The vendor `panel_0` compatible `samsung,exynos-panel` and its `ddi_id`/`lcd_info` references are likewise not a standard upstream panel binding.

**Vendor DPP/DSIM resource handling [V]:**
- `kernel/drivers/video/fbdev/exynos/dpu30/dpp_drv.c`, OF compatible `samsung,exynos9-dpp`: `dpp_init_resources()` maps DMA registers from resource 0 and requests DMA IRQ 0; when the vendor `DPP_ATTR_DPP` bit is set, it maps resource 1 and may request DPP IRQ 1. Exynos2100 VOTF resources are conditional. Vendor DPP nodes also carry proprietary `attr`, `port`, `fmt`, `fmt_cnt`, scaling, and channel metadata; these are not ready-made upstream bindings.
- `kernel/drivers/video/fbdev/exynos/dpu30/dsim_drv.c`, OF compatible `samsung,exynos9-dsim`: `dsim_init_resources()` maps DSIM registers, PHY registers, extra PHY registers, and optional VOTF resource, requests the DSIM IRQ, and obtains a vendor sysreg mapping. The vendor DSIM example at `0x19EC0000` uses additional PHY resources and vendor IOMMU/PHY properties. It also expects vendor panel registration/state.
- The vendor drivers call shared services such as `dpu_get_sysreg_addr()` and use vendor clock/power and panel infrastructure. Their resource code is useful as a hardware reference, not as a drop-in upstream driver.

**Mainline tree/config [B]:** Linux tree is `~/s21/linux`, kernel version 7.3, commit previously recorded as `e767a4ea7`. `CONFIG_DRM_KMS_HELPER=y`, `CONFIG_DRM_GEM_SHMEM_HELPER=y`, `CONFIG_DRM_PANFROST=y`, and `CONFIG_DRM_SIMPLEDRM=y`; `CONFIG_DRM_EXYNOS` is unset. The grep output did not show `CONFIG_DRM_GEM_DMA_HELPER=y`, so do not assume the DMA GEM helper is enabled. Existing `drivers/gpu/drm/exynos/exynos5433_drm_decon.c` is a component driver for DECON5433 and is **not** an Exynos2100-compatible driver. The legacy Exynos DRM master/component architecture is also not a reason to claim the Exynos2100 display is supported.

**Implementation decision [I]:** write a small, separate native DRM/KMS driver for the minimum working scanout path: DECON0 + one suitable DPP DMA channel (initial candidate: DMA1), while preserving the bootloader-programmed DSI/panel timing initially. Start with one primary plane/CRTC and a fixed 1080×2400 mode; validate packed RGB formats, pitch, dimensions, address width, and register update/latch behaviour. Add vblank/page-flip completion only when tied to a verified hardware event/IRQ; include pending-flip handling, timeout/error paths, and orderly shutdown. Do not reinitialize DSIM or panel power/timing in the first milestone unless evidence shows it is necessary.

**Critical DMA/IOMMU requirement:** a framebuffer address programmed into the DPP must be an address valid in the display device's DMA/IOMMU domain. Do not assume a Panfrost GEM/physical address can be written directly. For imported GBM/dma-buf buffers, attach and map the dma-buf for the display device and program the resulting mapped DMA address/IOVA; verify that the Exynos IOMMU setup allows the display device to access it. Correct PRIME import and synchronization are essential to the zero-copy goal. Keep simpledrm enabled during development and only remove/disable it after the native KMS device works reliably.

**Known hardware observations from earlier experiments [B]:** the raw DMA1/DECON register test changed the source address between two reserved framebuffer buffers at `0xfa000000` and `0xfaa00000`; source-size/address shadow registers latched after an update request, with observed request-to-latch around 12–13 ms and a roughly 60 Hz cadence. Those timings are observations from the raw-register test only. They do not yet prove which IRQ is appropriate for DRM vblank/page-flip completion. `WIN_CHMAP_F(ch) = ((ch & 0xf) << 4)` with mask `0xf << 4`; vendor mapping says DPU_DMA1 CH0 serves layers 8–11 and CH1 layers 12–15. `DMA1_SRC_SIZE`/base-address register findings are recorded in the earlier display investigation; recheck offsets against the exact Exynos2100 register header before writing a driver.

**Immediate next source extraction (read-only):** print the complete vendor DECON0 DTS node at `exynos2100.dts` around line 13513, then inspect `decon_init_resources()` and the IRQ/clock setup it calls. Use the exact resource/interrupt/clock data to define a *minimal, private experimental binding* in the active `samsung,t2s` DTS; do not copy raw phandle integers or the entire vendor node. Separately confirm the precise DPP DMA1 node/resources/IRQ and its format/channel attributes. Only after that should the new DRM platform driver and its Kconfig/Makefile entry be added.

**Status:** no native Exynos2100 DRM/KMS driver has been implemented or tested yet. The path forward is now specifically a minimal DECON0 + DPP DMA1 DRM driver, not enabling the existing DECON5433 driver and not porting the vendor fbdev subsystem wholesale.

### 11.37 Exact Exynos2100 DECON0 and DPP DMA1 resources extracted (2026-10-23)

**Source [V]:** inspected the actual vendor DTS and resource setup from `s21-display-sources.tar.gz`; these are now exact source-derived values, not inferred from grep-only output.

**DECON0 node** (`kernel/arch/arm64/boot/dts/exynos/exynos2100.dts`, `decon_0@0x19F00000`):

- `compatible = "samsung,exynos9-decon"`.
- Five `reg` resources, each size `0xffff`: `0x19f00000` (main registers), `0x19f10000` (window registers), `0x19f20000` (sub-registers), `0x19f30000` (window-control registers), `0x19f70000` (DQE registers).
- Interrupt specifiers: `<0 0xfa 4>`, `<0 0xf9 4>`, `<0 0xf8 4>`, `<0 0x216 4>`. These are DT/GIC specifiers, **not** Linux IRQ numbers; use `platform_get_irq()`/managed IRQ request APIs.
- Vendor properties include `max_win=<16>`, `default_win=<13>`, `default_ch=<1>`, `psr_mode=<2>`, `trig_mode=<0>`, `dsi_mode=<0>`, `out_type=<0>`, `out_idx=<0>`, `ppc=<2>`, `dpp_cnt=<0x11>`, `dsim_cnt=<1>`, `decon_cnt=<4>`, plus vendor-specific performance/clock and pinctrl properties.
- The vendor `decon_init_resources()` maps all five windows for DECON0, but for DECON1–3 shares the first three and DQE mappings from DECON0. This is a warning not to model all five as independent per-instance hardware blocks without checking the SoC register map.

**DPP DMA1 node** (`dpp@0x19CB1000`):

- `compatible = "samsung,exynos9-dpp"`.
- DMA registers at `0x19cb1000`, size `0x1000`; second DPP register block at `0x19cd1000`, size `0x1000`.
- Interrupt specifiers `<0 0x11d 4>` and `<0 0x126 4>`; again these must be translated by the IRQ subsystem, not hard-coded as Linux IRQ numbers.
- Vendor attributes: `attr=<0x5043d>`, `port=<0>`, `scale_down=<4>`, `scale_up=<8>`, `fmt_cnt=<0x23>`. The `fmt` list contains many vendor numeric format IDs; decode them against the vendor DPP format definitions before mapping to DRM FourCC formats.
- Vendor `dpp_init_resources()` maps resource 0 as DMA registers and requests IRQ 0. It maps resource 1 and may request IRQ 1 only if the vendor `DPP_ATTR_DPP` attribute bit is set; VOTF handling is conditional. Do not assume both IRQs are required for the initial RGB DMA-only experiment.

**Driver consequence [I]:** the first native KMS milestone should use a small driver-owned DT binding with named resources/IRQs and only the clocks/resets/power dependencies actually proven necessary. Do not copy vendor `phandle` values, proprietary `attr`/`fmt` properties, or the full DECON node into the active `samsung,t2s` tree. First test that the driver can safely map DECON0 and DMA1 without disturbing the bootloader's already-running panel; then add the primary plane and modeset/flip logic. For the first bring-up, keep a known-good reserved scanout buffer path available so DMA/IOMMU uncertainty is isolated from basic DECON register and update behaviour.

**Still unresolved:** which DECON IRQ reports the right frame/latch event for vblank and page-flip completion; required clock/reset/regulator/power-domain sequencing; whether the active device tree exposes the relevant IOMMU attachment for DPP DMA1; and exact DRM format IDs supported by the selected DMA channel. Do not advertise vblank or dma-buf zero-copy as working until each is tested.

---

### 11.38 DECON0 interrupt path and DRM-driver shape (2026-10-23) — source-derived; no hardware driver yet

The vendor `cal_2100/decon_reg.c` confirms that DECON has distinct interrupt-enable and pending registers (`DECON_INT_EN`, `DECON_INT_PEND`, plus `DECON_INT_EN_EXTRA` / `DECON_INT_PEND_EXTRA`). Its frame-done path explicitly enables `INT_EN_FRAME_DONE`, checks `INT_PEND_FRAME_DONE`, and acknowledges the pending bit by writing the bit back (write-one-to-clear). This is the best source-supported starting point for page-flip completion; it does **not** yet prove which of DECON0's four DT IRQ specifiers carries frame-done on this board.

DECON0 DT IRQ specifiers, in order, are `<0 0xfa 4>`, `<0 0xf9 4>`, `<0 0xf8 4>`, `<0 0x216 4>`. The vendor resource setup calls `decon_register_irq()` for DSI output and `decon_register_ext_irq()` when `psr_mode != DECON_VIDEO_MODE`; the excerpted source bundle does not include those helper definitions, so do not assign frame-start/frame-done meanings to the IRQ indices by guess. The register-level IRQ status bit and the DT IRQ routing are separate facts that must be connected by the missing helper source or a controlled IRQ test.

**Important resource ownership correction:** DECON0 maps resources 0, 1, 2 and 4 itself; resources 1, 2 and 4 are shared by DECON1-3 in the vendor driver. Resource 3 is the per-instance `wincon_regs` mapping (DECON0 `0x19f30000`, DECON1 `0x19f40000`, DECON2 `0x19f50000`, DECON3 `0x19f60000`). A native driver should therefore not independently `devm_ioremap_resource()` overlapping shared windows for multiple DECON platform devices. For the initial single-DECON0 experiment, map only the ranges actually touched and document which are shared.

#### Minimal first patch (proposed, not built)

1. Add a new `drivers/gpu/drm/exynos/exynos2100_drm.c` (or a dedicated `drivers/gpu/drm/exynos2100/` directory) rather than extending the Exynos5433 driver; the existing Exynos5433 DECON implementation is not the Exynos2100 register model.
2. Bind a single DECON0 node using a new experimental compatible, e.g. `samsung,exynos2100-decon`; do not bind the vendor compatible `samsung,exynos9-decon` to an incomplete driver.
3. Start with a fixed 1080x2400 mode and a primary plane. Preserve the already-running DSI/panel configuration initially; avoid reinitializing DSIM, PHY, panel power or mode timings until DECON register ownership and clocks/resets are understood.
4. For the first milestone, use a known display-visible framebuffer address only as a diagnostic (never as a general dma-buf API). The production plane path must map/import the buffer against the display device and program the returned DMA address/IOVA, with appropriate dma-buf attachment and synchronization.
5. Implement DECON frame-done interrupt handling with correct pending-bit acknowledgement, and wire `drm_crtc_handle_vblank()` / pending page-flip completion only after the actual IRQ index is confirmed. Include IRQ-safe pending-state locking, disable/teardown, timeout/error handling, and avoid claiming a flip completed merely because the update request register was written.
6. Keep simpledrm in place while validating native KMS. Remove or disable it only after the new driver reliably takes over and modesetting/scanout survive repeated flips.

#### Immediate missing source needed to finish IRQ mapping

The current source bundle contains `decon_core.c` and `cal_2100/decon_reg.c`, but not the translation unit defining `decon_register_irq()` / `decon_register_ext_irq()` (and the relevant interrupt handler). Extract those definitions and the `DECON_INT_*` register/bit definitions from the vendor tree. Then map each DT IRQ index to its handler and identify which handler observes frame-done. Until then the correct status is **frame-done register semantics identified; Linux IRQ routing unconfirmed**.

### 11.39 DECON0 IRQ follow-up: frame-done ack semantics and what is still missing (2026-10-23)

**Source inspected:** `kernel/drivers/video/fbdev/exynos/dpu30/decon_core.c`, `kernel/drivers/video/fbdev/exynos/dpu30/cal_2100/decon_reg.c`, and `kernel/arch/arm64/boot/dts/exynos/exynos2100.dts` from the supplied source archive.

#### Confirmed from the source

- DECON0's vendor DTS node has four interrupt specifiers, in this order: `<0 0xfa 4>`, `<0 0xf9 4>`, `<0 0xf8 4>`, `<0 0x216 4>`. These must be translated by the DT IRQ domain; do not pass the SPI values directly to `request_irq()`.
- In `decon_core.c`, `decon_init_resources()` calls `decon_register_irq(decon)` for DSI output and additionally calls `decon_register_ext_irq(decon)` when `psr_mode != DECON_VIDEO_MODE`. This confirms the driver has a distinct primary IRQ path and an additional IRQ path for non-video/command mode, but the supplied archive does **not** include the definitions of those registration helpers or their IRQ handlers.
- `decon_reg_set_int()` enables `INT_EN_FRAME_DONE`, `INT_EN_FRAME_START`, and `INT_EN_EXTRA` together with `INT_EN`; it separately enables `INT_EN_RESOURCE_CONFLICT` and `INT_EN_TIME_OUT` in `DECON_INT_EN_EXTRA`.
- `decon_reg_get_interrupt_and_clear()` reads `DECON_INT_PEND`, acknowledges each observed frame-start/frame-done bit by writing that bit back (write-one-to-clear semantics), and handles `INT_PEND_EXTRA` by reading `DECON_INT_PEND_EXTRA` and acknowledging resource-conflict/timeout bits.
- `decon_reg_clear_int_all()` clears pending frame-start/frame-done and the extra resource-conflict/timeout flags before enabling interrupts.
- The DTS sets DECON0 `psr_mode = <0x02>` and `out_type = <0x00>`. Interpreting those numeric enum values without the exact enum definitions would be speculation; do not assume whether the extra IRQ path is active until those definitions and the registration helpers are present.

#### DRM implementation consequence

The future driver's threaded/hard IRQ handler should read the pending status once, acknowledge only the bits it actually observed, then report a vblank/page-flip event only for the verified frame boundary. Do not treat every DECON IRQ as vblank: frame-start and frame-done are distinct. Register the interrupt only after clocks/register access are valid, disable it before power-down, and ensure `drm_crtc_handle_vblank()` and pending flip-event completion cannot run twice for the same frame.

#### Blocker / next source needed

The source archive has calls to `decon_register_irq()` / `decon_register_ext_irq()` but no definitions, and it omits the relevant DECON header files containing interrupt enum/mask definitions. Therefore the precise mapping from the four DTS IRQ indices to frame-start/frame-done, and the numeric register offsets/masks, remain **unverified**. Before writing the final IRQ code, obtain the vendor files defining those helpers/handlers and the `DECON_INT_*` / `INT_*` macros (likely in the DPU30 headers and IRQ implementation files). Do not guess an IRQ index from the DTS order alone.

**Status:** source-derived interrupt acknowledgement behavior is known; Linux IRQ-index mapping and a working native DRM driver remain unimplemented/unverified.

### 11.40 DECON/DPP initialization-path findings and custom-driver status (2026-10-23)

**New vendor-source inspection [V]:** inspected `kernel/drivers/video/fbdev/exynos/dpu30/cal_2100/decon_reg.c`, `dpp_drv.c`, `decon_core.c`, `regs-decon.h`, and the DECON/DPP portions of the supplied vendor source archive (`dpu30.zip`). These findings extend 11.36–11.39; they do not represent a working native DRM driver.

#### DECON window setup and update semantics

- `regs-decon.h` defines `SHD_REG_UP_REQ` at offset `0x0050`. `SHD_REG_UP_REQ_WIN(win)` is `1 << win`; `SHD_REG_UP_REQ_FOR_DECON` is `0xffff`. The shadow-update request bit is therefore selected by DECON window index, but that does **not** establish which DPP channel is routed to that window.
- `WIN_CHMAP_F(ch) = ((ch & 0xf) << 4)` and `WIN_CHMAP_MASK = 0xf << 4`. `decon_reg_config_win_channel()` writes this channel field to `DECON_CON_WIN(win_idx)`. The channel is explicit configuration, not inferable from the window number.
- `decon_reg_set_window_control()` configures the window boundary/geometry, start and end positions, start-time control and optional window-colour mapping when enabled; it configures the channel and then enables/disables the window. `decon_reg_win_enable_and_update()` enables the window and requests its update.
- `decon_reg_start()` calls `decon_reg_direct_on_off(id, 1)`, performs conditional DQE/DSC shadow updates, requests a global update, waits for run status (up to 2 seconds), and enables the trigger for MIPI command mode. It is not equivalent to setting one shadow-update bit; it depends on panel/PSR mode and prior initialization.

#### DPP configuration path

- In `dpp_drv.c`, `dpp_set_config()` obtains parameters and checks limitations. If the DPP is off, it calls `dpp_reg_init()`, enables DMA and optional DPP IRQs, then calls `dpp_reg_configure_params()` and marks the DPP on.
- `dpp_reg_configure_params()` configures image coordinates/sizes, base address, format, and applicable rotation/scaling/block/compression options. `dpp_get_params()` supplies the selected input format and buffer address. This is a real DPP setup path, not just a write to the DMA base-address register.

#### Legacy framebuffer initialization and panel branch

- The vendor legacy framebuffer setup in `decon_core.c` (around lines 5775–5844 in the supplied tree) derives the DPP channel and DECON window from device configuration; it configures the DPP through `DPP_WIN_CONFIG`, configures the DECON window, requests shadow update, starts DECON, and invokes the panel `DISPLAYON` operation.
- **Important branch:** with `CONFIG_MCD_PANEL`, the inspected function takes a different branch to `decon_init_done` rather than executing the legacy framebuffer setup block. Therefore, copying that legacy block blindly is not a general solution and may bypass the initialization path actually used by the target build.
- `decon_core.c` initialization also calls `decon_reg_init()` and constructs PSR information; the command-mode/trigger path may configure a black window and start DECON as part of panel bring-up. `dsim_drv.c` performs separate DSIM/runtime-power/PHY/DSIM initialization and start operations. The vendor source depends on panel registration, DSI PHY and timing data, DSC/PPS setup, clocks/power and vendor services. Do not transplant `decon_reg_start()` alone or copy the full fbdev subsystem into the newer kernel as a quick fix.

#### Custom `exynos2100_scanout.c`: observed gap and non-result

- The custom driver currently maps platform resources 0 and 1 as DECON and DMA, respectively; the active boot DT described in 11.36 does not expose the vendor DECON/DPP/DSIM platform nodes. These custom resource assumptions therefore are not validated against a complete active device tree.
- Its `x2100_flip()` only writes the low 32 bits of the GEM DMA address to `x->dma + 0x40` and sets `BIT(2)` at `x->decon + 0x50`. It does not run the vendor DPP initialization/configuration sequence, set the DECON window's channel/geometry/control, or perform the vendor DECON start/panel sequence.
- `SCANOUT_WIN 2` and `BIT(2)` express an assumed DECON window; they do not prove that this window is routed to DPP1. Verify `dft_win`, `dft_ch`/channel-map configuration and the actual DMA resource before using these assumptions.
- A later phone DRM-state snapshot showed the custom `DSI-1` connector unattached (`crtc=(null)`, `enable=0`, `active=0`) and the custom plane without a framebuffer; simpledrm was still registered. Therefore, a successful build or module registration does not demonstrate that the custom driver is driving the visible panel. The last reported reboot still had the same diagonal distortion; no fix has been verified.

#### Stride discrepancy — keep separate from pipeline bring-up

- The boot DT framebuffer node reports 1080×2400, format `a8r8g8b8`, stride **4320** bytes (`1080 × 4`). The Linux fb sysfs snapshot reported stride **4352** bytes, a 32-byte difference (8 pixels per row). The source inspection of simpledrm showed that it reads the DT `stride` property into `sysfb->fb_pitch`; the reason the observed sysfs value differs remains unexplained.
- Do not change the pitch as a proposed cure until the actual active scanout path and the source of the sysfs stride discrepancy are established. The same diagonal distortion after the latest build is not evidence that a pitch edit would fix it.

#### Engineering decision / next milestone

1. Keep `simpledrm` enabled as the working/recovery path; preserve Panfrost/Mali compositing and PCIe Wi-Fi.
2. Do not add guessed MMIO writes or assume window 2 maps to DPP1. Do not claim the custom driver owns scanout until DRM state proves a CRTC/mode/framebuffer is active and real flips are observed.
3. The minimal native driver still needs a verified experimental DT binding for DECON0 and the selected DPP DMA channel, accurate resource mapping, correct display-device DMA/IOMMU mapping, and a confirmed IRQ/vblank path. Reusing the native panel/DSIM path or explicitly preserving a known-good bootloader panel state must be a deliberate design choice.
4. The vendor sources establish that the current custom driver omits essential pipeline configuration, but do not alone establish the precise cause of the diagonal distortion or provide a drop-in patch for Linux 7.3. Treat native scanout as **not implemented/verified**, and the display distortion as **unresolved**.

### 11.41 Live DMA1/DECON framebuffer-slot test — straight test pattern, slot 1 latched (2026-10-23)

**Hardware result [B, user-reported visual observation + captured register output]:**

The phone ran a Python `/dev/mem` test against `DECON = 0x19f00000`, `DMA1 = 0xfb000000`, `PITCH = 4352`, `H = 2400`, with framebuffer slots at `0xfa000000` and `0xfb000000`. The test filled slot 1 with a repeated test row containing a white line and a red line, then requested the DMA1 shadow update.

- Slot 1 latch reported: `latched fb000000 09600440 dma+04=00001ff6`.
- The user confirmed both lines looked straight on the phone; no visible slant was present in this test.
- The restore latch reported: `latched fa000000 09600438 dma+04=00001ff6`, then `restored`.
- The two source-size values differ by `0x8` in the low bits, consistent with the test using a 4352-byte pitch for slot 1 and the existing 4320-byte-pitch value for slot 0. The visual result supports the tested slot-1 layout; do not generalize it to every pitch/mode or claim a native DRM fix from this experiment alone.

**Reservation warning:** at the time of the test, `/proc/iomem` reported `fa000000-fb3fffff : reserved` and `fb400000-feeeffff : System RAM`. Slot 1 extends from `0xfb000000` to `0xfb9f6000` for a 4352 × 2400 frame, so part of the test write was outside the existing reservation and inside System RAM. The test appeared visually successful, but this was an unsafe overlap. Do not repeat it with the old DTB. First expand `fb_scanout` in the target DTS to cover both slots, rebuild/flash the correct image, reboot, and verify `/proc/iomem` reports the complete pool reserved. The suggested 32 MiB pool is `reg = <0x0 0xfa000000 0x0 0x02000000>;`, covering `0xfa000000-0xfbffffff`; after boot, verify the actual range rather than assuming the edit took effect.

**Scope:** this is a live register/latch and framebuffer-layout test, not a native DECON/KMS driver milestone. The gaps in 11.36–11.40 remain: native DT binding and resource mapping, proper DPP/window/channel setup, clock/reset/power sequencing, IRQ/vblank semantics, and the panel/DSIM/PHY integration. Do not use arbitrary MMIO writes beyond this recorded experiment.

### 11.42 Desktop and touch status refresh (2026-10-23)

- **Touch input:** working in the `S21 Mali` `labwc` session; the menu opens on tap and dragging a `foot` window was observed to be smooth. No USB keyboard success is implied.
- **Accelerated compositor:** the `labwc` Wayland session runs on Panfrost and scans out through `simpledrm`. This remains the supported working desktop path.
- **GNOME renderer label:** the `org.gnome.SessionManager` D-Bus property query failed because the name was not activatable; the session bus showed `gnome-shell` but not a running `org.gnome.SessionManager`. The attempted `pacman -Ql gnome-session | grep ...` returned no matching files. The “software rendering” label is therefore not authoritative for this custom session and is likely a fallback when the renderer property is unavailable. This diagnosis does not establish that Mutter itself is accelerated; the known working GPU-composited session is `labwc`.
- **Follow-up only if needed:** for a real application, inspect the process's DRM fdinfo and look for `drm-driver: panfrost`; do not infer GPU use solely from the Settings label or from another process's renderer.

## 12. USB host mode for a wired keyboard — IN PROGRESS, NOT WORKING (2026-10-17)

**Goal.** A wired USB keyboard (no Bluetooth keyboard available) for the labwc session. Wi-Fi SSH (`wlp1s0`, `192.168.1.66` at the time) is the way in once USB is in host mode.

**Starting point [B].** `/sys/bus/usb/devices` did not exist: no USB core, no xhci, no usbhid. Kernel config had `CONFIG_USB_DWC3_GADGET=y`, `CONFIG_USB_DWC3_EXYNOS=y`, `CONFIG_USB_GADGET=y`, `CONFIG_USB_ROLE_SWITCH=y`, `# CONFIG_TYPEC`, `# CONFIG_PHY_EXYNOS5_USBDRD` and no `CONFIG_USB=y` (the `linux/.config` copy; the phone has no `/proc/config.gz`). The only controller is `10e00000.usb` (DWC3, `dr_mode = "peripheral"`, `maximum-speed = "high-speed"`, `phys = <&usb2_phy>`), bound to the built-in `g_cdc` gadget (`usb0`, `10.21.0.2`, the flash/SSH link), UDC state `configured`. The PHY is our own `t2s_usbphy.c` (`samsung,exynos2100-usb2-phy`, PHY control block `0x10c00000`, PMU isolation `0x15860000 + 0x72c`), a kernel port of the userspace device-mode sequence in `init.c` (`phy_full()`): it forces B-session/VBUS valid, clears the DP/DM pulldowns, and applies no HS tuning. There is no `.set_mode` op. `max77705-charger: Failed to locate of_node` and `max17042 ... IRQ index 0 not found` appear in dmesg, so no OTG VBUS source driver is known to run; `/sys/class/usb_role` is missing.

**Build steps [B].**
- `step38.sh`: copy of the newest step script (it builds `exynos2100-t2s-firstlight-v31.dts`) with `OUT=boot-mainline38usb.img`, plus a DTS edit `dr_mode = "peripheral"` to `"host"` in `usb@10e00000` only (backup `exynos2100-t2s-firstlight-v31.dts.pre-usbhost`).
- **First build did not change the kernel config**: the step scripts merge an explicit list of fragments, so the new `t2s-usbhost.fragment` was never merged. The phone booted with `dr_mode: host` in the DT but still no USB core (`uname -v`: `#225 ... Sat Oct 17 20:26:02 UTC 2026`; `usb0` still listed).
- Second build: `t2s-usbhost.fragment` added to the file-check list and to a `merge_config.sh -m .config ../t2s-usbhost.fragment` line in `step38.sh`. Fragment: `CONFIG_USB=y`, `CONFIG_USB_XHCI_HCD=y`, `CONFIG_USB_XHCI_PLATFORM=y`, `CONFIG_USB_DWC3_DUAL_ROLE=y` (or `CONFIG_USB_DWC3_HOST=y` if the tree has no `DUAL_ROLE` symbol; which one was chosen was not recorded), `CONFIG_HID=y`, `CONFIG_USB_HID=y`, `CONFIG_USB_ANNOUNCE_NEW_DEVICES=y`. The resulting `.config` was not pasted back.
- **Rule:** any new fragment must be added to the explicit merge list in the step script, and the result checked with `grep -E '^CONFIG_USB=|XHCI|DWC3_(DUAL|HOST|GADGET)|USB_HID=' linux/.config` before flashing.
- `step39.sh` (Bluetooth HID, section 8) was copied from `step38.sh`, so later images keep the host-mode DTS and USB config.

**Result [B].**
- The USB core and xhci come up: `usb1` (480 Mb/s) and `usb2` (10000) root hubs, `xhci-hcd.0.auto` in debugfs; `/sys/kernel/debug/usb/10e00000.usb/{mode,link_state,testmode,lsp_dump,regdump}` exist.
- Plugging a device (through a powered hub per the advice given; what was actually plugged in was **not** reported) gives, every time: `usb 1-1: new high-speed USB device`, `device descriptor read/64, error -71`, `Device not responding to setup address`, `device not accepting address N, error -71`, `usb usb1-port1: attempt power cycle`, `unable to enumerate USB device`. So connect detection and a high-speed reset work, and the first control transfer fails.
- `GUSB2PHYCFG = 0x00101508` (16-bit UTMI interface, `USBTRDTIM = 5`, ULPI off).

**Live PHY experiments through `/dev/mem` (all reset by a reboot) [B], none changed the failure.** Scripts `/root/phyx.py` (`dump`/`pd`/`nob`/`restore`, PHY `UTMI` `+0x50`) and `/root/phytune.py` (`show`/`tune`/`restore`, `HSP_TUNE` `+0x58`). Baseline dump: `VER=03020241 LNK=00043ff0 CLK=00001004 PWR=00000000 UTMI=00000030 HSP=15003300 TEST=16080000`. The top bits of `TEST` and bit 16 of `HSP` changed between reads (`42080000`, `76180000`, `46080000`; `HSP` `15013300`) with no write in between, so they look like live status; meaning not determined.
1. `UTMI |= 0x0c` (DP/DM pulldowns on): same `-71` errors.
2. `UTMI &= ~0x30` (drop forced B-session/VBUS valid): same errors.
3. `HSP_TUNE` from `31233333` (TXVREF 3, TXRISE 1, TXRES 1, PRE+ 0, PREEMP 0, HSXV 3, FSLS 3, SQRX 3, OTG 3, COMPDIS 3) to `702b3537` (tx_vref 7, tx_rise 0, tx_res 1, tx_pre_emp 2, rx_sqrx 5, compdis 7): same errors.
The state of the live registers after the last test was not confirmed (restore commands were given).

**Vendor facts [B, read from source].** `HSP_TUNE` is PHY `+0x58`: TXVREF `[31:28]`, TXRISE `[25:24]`, TXRES `[22:21]`, TXPREEMPA_PLUS `[20]`, TXPREEMPA `[19:18]`, HSXV `[17:16]`, TXFSLS `[15:12]`, SQRX `[10:8]`, OTG `[6:4]`, COMPDIS `[2:0]`. The vendor enable path (`phy_exynos_usb_v3p1_enable`) clears the DP/DM pulldowns (lines ~453, ~1105) and calls `phy_exynos_usb_v3p1_tune()` right after (line ~499); the disable path sets the pulldowns (~1219). Stock `hs_tune` values (`t2s_eur_openx_w01_r18.dts` lines ~2890-2930, `live.dts` ~18057), two values per entry, **identical** in both slots (so the vendor uses the same tuning for device and host): `tx_pre_emp 2`, `tx_vref 7`, `rx_sqrx 5`, `utmi_clk 1`, `compdis 7`, `tx_res 1`, `tx_rise 0`. Where `utmi_clk` takes effect was not found: a `grep` of `phy-exynos-usb3p1.c` for `utmi_clk`, `UTMI_PHYCLOCK`, `FREECLOCK` returned nothing (the other files in that directory were not searched yet).

**Reading [I].** Pulldowns, the forced B-session bits and the HS tuning values are probably not the cause. Remaining suspects, none tested: clocks the DWC3 core runs on (the DTS uses fixed stand-in clocks, no CMU driver), `utmi_clk`/UTMI clock source, power or quality of the attached hub/device/cable, D+/D- routing (the MAX77705 includes a MUIC; no driver here), and VBUS supply from the phone (no OTG source driver). A hub negotiates high-speed, which is the hard case; a bare low/full-speed keyboard on an externally powered OTG Y-cable would avoid the HS path and separate the PHY theory from signal quality. **This has been asked for repeatedly and not answered: what exactly was plugged in, with which cable/adapter.**

**Next.**
1. State what was plugged in; try a bare keyboard on a powered OTG Y-cable, no hub.
2. Run, with the device attached: `echo 1 > /sys/module/usbcore/parameters/old_scheme_first` (then replug), `for f in $(find /sys/kernel/debug/usb/xhci -name portsc); do cat $f; done`, and `cat /sys/kernel/debug/usb/10e00000.usb/{mode,link_state}` plus the `GCTL`/`GUSB2PHYCFG`/`GSTS`/`GUCTL`/`GFLADJ` lines of `regdump` (outputs not yet received).
3. `grep -n 'utmi_clk\|UTMI_PHYCLOCK\|UTMI_FREECLOCK\|PHYCLOCK' ~/s21/kernel/drivers/phy/samsung/*.c *.h` to find the UTMI clock selection.
4. If a fix is found, move it into `t2s_usbphy.c` as a `.set_mode` host path (dwc3 calls `phy_set_mode()` with `PHY_MODE_USB_HOST`), leaving the proven device-mode sequence untouched.
5. Later: a runtime host/gadget switch (`usb-role-switch` or the DWC3 debugfs `mode` file with `dr_mode = "otg"`; untested) so the `usb0` SSH link comes back without a rebuild.

**Safety.** Fallback image is the previous `boot-mainline3Xgpu.img`. Keep Wi-Fi SSH working before flashing a host-mode image (`go2.sh` waits for the USB NIC and probably hangs). Do not read multi-word values past a mapped PHY/DWC3 register (v8 SError panic note); the experiments above used single 32-bit reads/writes inside the `0x00-0x60` PHY block.

---

## 13. Windows ARM64 on bare metal — research workstream (2026-10-18)

**Goal:** attempt a native Windows ARM64 / WinPE boot on the Galaxy S21+ (`SM-G996B`, Exynos 2100), despite the substantial firmware and driver gaps. This is a separate research workstream from running Windows applications under Linux. The user explicitly wants to attempt bare-metal boot.

### 13.1 Current assessment

Native boot is **not demonstrated and remains a high-risk, from-scratch port**. The known Linux boot path is Samsung's bootloader loading a Linux `Image` plus DTB; no working Exynos 2100 EDK2/UEFI platform or Windows ACPI description has been established in these notes.

Windows ARM64 expects a UEFI environment and ACPI tables rather than the Linux device tree. The following are blockers or unverified assumptions, not confirmed solutions:

- No known working EDK2/UEFI port for this Exynos 2100 phone has been identified in this work.
- The Samsung hypervisor is reported to occupy EL2 (the Linux work has used `exynos_hvc` for S2MPU interactions). The actual exception level at which the custom Linux kernel starts still needs to be recorded. This matters for firmware assumptions and for any later virtualization work, but EL2 availability is not itself proof that Windows cannot boot.
- Windows has no known working drivers here for the custom UFS host, USB host, touchscreen, Wi-Fi, or the Mali/display hardware. USB host currently detects a device but enumeration fails with `-71` (section 12). Linux Panfrost and labwc desktop success do **not** imply Windows GPU-driver support.
- The currently working Linux framebuffer is provided by the bootloader and used through simpledrm. A Windows Basic Display path may be possible if the framebuffer can be described and handed off correctly, but this is a hypothesis, not a demonstrated Windows capability.
- The boot-image path's maximum payload size and whether it can load a sufficiently large UEFI image plus WinPE RAM disk have not been established. Do not modify `go.sh`; inspect the packaging/flash path read-only first.

**Most realistic first target:** a minimal EDK2 application that writes text to the existing framebuffer, followed by a minimal UEFI handoff test. Only after that should the project attempt to boot Windows PE (`WinPE`) from RAM. RAM boot would avoid needing a Windows UFS driver for the initial experiment, but it does not remove the need for working UEFI, ACPI, memory handoff, and Windows-compatible platform setup.

### 13.2 Proposed architecture and requirements

1. **UEFI / EDK2 platform**
   - Establish a way for the Samsung boot chain to load and enter the EDK2 image. The exact image format and handoff mechanism are unknown.
   - Implement the platform memory map, required UEFI boot/runtime services, and a Graphics Output Protocol (GOP) implementation or equivalent framebuffer handoff.
   - Reuse only hardware facts confirmed from the target DTS, live DT, vendor source, or read-only runtime evidence. Do not guess register addresses or memory ranges.

2. **ACPI tables for Windows**
   - Build and validate at least the required platform description, including a MADT for the GIC, timer description (GTDT), FADT using an appropriate hardware-reduced model if applicable, and a DSDT. DBG2/SPCR may be useful for diagnostics if a real supported debug path exists.
   - Windows does not consume the Linux DTB as its platform description. Any ACPI table contents and addresses must be derived from verified device-tree/vendor/runtime evidence, not copied blindly from a different Exynos device.
   - PSCI through SMC, GICv3, and the ARM architectural timer are candidate facilities because Linux uses them, but their UEFI/Windows handoff must be independently validated.

3. **First visible output**
   - Try to preserve and describe the bootloader framebuffer (the Linux notes report 1080×2400 and stride 4320 via simpledrm). These values are a starting point from the project transcript, not a substitute for rechecking the exact boot and framebuffer metadata.
   - Prefer a framebuffer text test before attempting Windows. Debug output may need to use the display and/or ramoops/pstore because a usable UART console has not been established for this workflow.

4. **WinPE from RAM**
   - Once UEFI and ACPI are credible, investigate loading the ARM64 Windows Boot Manager (`bootmgfw.efi`), BCD configuration, and `boot.wim` as a RAM disk.
   - RAM-disk size, available contiguous memory, boot-image payload limits, secure-boot/signing constraints, and the exact Windows PE boot configuration remain unknown. Do not assume test-signing bypasses firmware or boot-chain requirements.
   - Initial success criteria should be narrowly defined: Windows Boot Manager starts, then the Windows kernel progresses, then WinPE reaches a visible screen. Touch, USB, networking, storage, audio, and GPU acceleration are separate later projects.

### 13.3 Staged milestones

| Milestone | Work | Pass condition |
|---|---|---|
| 1. Collect facts | Record exception level, RAM/reserved-memory map, framebuffer details, GIC/timer/PSCI information, ramoops/pstore availability, and current boot-image packaging limits | A dated, reproducible facts log tied to the exact running kernel/DTB/image |
| 2. EDK2 hello | Establish the boot-image handoff and run a minimal EDK2 image/application | Visible text or a clear framebuffer pattern on the phone panel |
| 3. Minimal platform | Add verified memory map, required UEFI services, GOP, PSCI reset/off handling, GIC/timer platform support | Repeatable UEFI startup and basic platform tests without unexplained faults |
| 4. ACPI | Construct minimal tables from verified hardware data and validate table structure/addresses | Tables are internally consistent; no guessed MMIO ranges or phandles |
| 5. WinPE from RAM | Load ARM64 Windows Boot Manager and RAM-disk image | Progression through boot manager/kernel to a visible WinPE screen |
| 6. Device support | Investigate input, USB, UFS, Wi-Fi, audio, and GPU drivers individually | Each device is claimed working only after its own observable test passes |

### 13.4 Read-only milestone-1 collection

Run on the phone after booting the intended Linux image. This block gathers evidence only; it does not use `/dev/mem` or write hardware registers.

```sh
{
  echo '== exception level =='
  dmesg | grep -iE 'started at EL|EL2|EL1|hyp mode|kvm'

  echo '== kernel and command line =='
  uname -a
  cat /proc/cmdline

  echo '== RAM and reserved map =='
  cat /proc/iomem

  echo '== framebuffer =='
  dmesg | grep -iE 'simple-framebuffer|simpledrm|fb0'
  cat /sys/class/graphics/fb0/{virtual_size,stride,bits_per_pixel} 2>&1

  echo '== GIC / timer / PSCI =='
  dmesg | grep -iE 'GICv3|arch_timer|psci|smccc|cntfrq'

  echo '== device tree chosen / reserved memory =='
  ls /sys/firmware/devicetree/base/chosen \
     /sys/firmware/devicetree/base/reserved-memory 2>&1

  echo '== ramoops / pstore =='
  dmesg | grep -iE 'ramoops|pstore'
  ls /sys/fs/pstore 2>&1
} 2>&1 | tee /root/winboot_facts.txt
```

Copy `/root/winboot_facts.txt` off the phone and retain it with the image/kernel/DTB identity. If `dmesg` does not state the starting exception level, mark it unknown rather than inferring it from the presence of `exynos_hvc`.

### 13.5 Windows kernel timer inspection (`findfrq.py`)

A local analysis helper was prepared in `~/s21/winwork/findfrq.py` to scan ARM64 PE executable sections for instructions reading timer registers. It looks for encodings associated with `CNTFRQ_EL0`, `CNTPCT_EL0`, and `CNTVCT_EL0`, and uses `pefile`/`capstone` when installed to report section offsets, RVAs, and disassembly. It warns if the PE machine type is not ARM64 and falls back to scanning the whole file if `pefile` is unavailable.

The transcript reports **seven `CNTFRQ_EL0` reads in `ntoskrnl.exe`** and says the disassembly appeared to clarify Windows' handling of the timer frequency. However, the actual `findfrq.out`, the seven instruction sites, and the subsequent helper mentioned in the transcript are not included in the available notes. Therefore, no specific conclusion about Windows' timer assumptions is recorded here yet.

Recreate/run the helper from `~/s21/winwork` if the files are still present:

```sh
cd ~/s21/winwork
python3 -m venv venv
venv/bin/pip install pefile capstone
venv/bin/python -I findfrq.py ntoskrnl.exe hal.dll 2>&1 | tee findfrq.out
```

If dependency installation fails, run `python3 -I findfrq.py ntoskrnl.exe hal.dll`; output may then use file offsets rather than RVAs and omit disassembly. Inspect the real output before making claims about timer behaviour. Treat binary scanning as static evidence only; it does not prove the phone's firmware timer setup is compatible.

### 13.6 Practical constraints and decision points

- **Do first:** collect milestone-1 facts and identify how the existing boot workflow packages/loads the image, including format and payload size. Read the relevant script/configuration; **never modify `go.sh`**.
- **Do not begin with Windows drivers.** Prove that EDK2 can start and draw to the panel first.
- **Do not assume Linux device-tree values automatically form valid ACPI values.** Resolve addresses, interrupts, memory regions, and PSCI conventions against the exact target sources and runtime data.
- **Do not write raw Android UFS partitions, use arbitrary `/dev/mem` writes, or alter the known-good Linux boot/rootfs workflow** while researching Windows.
- Preserve the working Linux image as a fallback and verify artifact timestamps/build logs before testing any new image.
- A successful WinPE screen would establish only a basic boot milestone. It would not establish a usable Windows phone, hardware acceleration, touch, USB, or persistent storage.
- Running Windows applications under Linux (Wine/FEX/Box64) remains a separate and more practical route, but it is not a substitute for this requested bare-metal experiment.

### 13.7 Current status / next action

**Status: research and static inspection only; no EDK2 image, ACPI tables, Windows boot, or WinPE screen has been demonstrated in the supplied transcript.** The next action is to run the read-only facts block, preserve its output, and inspect the image handoff/size limit. Then make the smallest EDK2 framebuffer test possible. Do not proceed to WinPE until the UEFI hello milestone is repeatable.

### 13.8 Continuation update — `go2.sh`, platform-fact interpretation, and kexec build (2026-10-18)

This subsection records the subsequent Claude conversation. Values below are **reported in that conversation**, not independently verified here; retain the raw logs before treating them as platform facts.

#### Workflow clarification

- The user confirmed that **`go2.sh` is the normal way they boot the Linux image**. Use that existing workflow for controlled tests and keep it unchanged. Any future EDK2 test must fit the verified image/loader flow rather than assuming a generic UEFI boot path.
- The user reported that the kernel/kexec build was still compiling (“still compiling alot rn”). At the time of this update, there is **no supplied build completion log**, no confirmed `CONFIG_KEXEC=y`, and no evidence that a newly built image has booted successfully. Do not mark kexec as complete until the build result and `.config` have been checked.
- The conversation asks for `exynos9810-woa-main.zip` to be re-uploaded so its EDK2 platform layout can be inspected. No ZIP contents are available in this record, so no source-layout conclusions are drawn from it.

#### Reported platform facts and caveats

| Topic | Reported observation | Interpretation / caveat |
|---|---|---|
| Exception level | Linux log reportedly says `All CPU(s) started at EL1` | Treat EL1 entry as reported, pending the raw log. This does not by itself prove Windows will boot or that firmware/EDK2 can initialize the platform. |
| PSCI | Reportedly PSCI v1.1 via SMC | Candidate CPU power/reset interface; validate exact DT/runtime details before implementing EDK2 services or ACPI. |
| GIC | Reported GICv3; redistributors at `0x10240000`, stride `0x20000`; distributor at `0x10200000` | Candidate MADT data only. Confirm register ranges, interrupt topology, and affinity data from the target's live DT/vendor sources before emitting ACPI. |
| Timer | Linux reportedly uses 26 MHz from the device tree; `CNTFRQ_EL0` reportedly reads zero on CPU0 and “garbage” on CPUs 4–7 | **High-priority unresolved risk.** The raw test method/output is not included, so the per-CPU readings need reproduction. Do not assume Windows necessarily fails, or that patching `ntoskrnl.exe` is required, based solely on static read-site counts. |
| Boot image | Reportedly a v3 header, packaged with `s21stub/pack.py`; boot partition reportedly 64 MiB | Inspect the actual packer and exact image sizes. A boot partition limit is not automatically the same as the maximum size of a payload loaded by `go2.sh`; determine whether the payload is embedded, loaded separately, or constrained by another partition/format. |
| Framebuffer | Reported base `0xfa000000`, dimensions 1080×2400, region `0xfa000000–0xfa9fffff`; one log reportedly showed stride 4352 while an earlier value was 4320 | Conflicting stride values remain unresolved. The arithmetic for 1080 pixels at 32 bpp gives 4320 bytes per row, but padding or a patched driver could change the reported pitch. Read the exact live framebuffer node and driver metadata; do not hard-code either value yet. |
| RAM map | Reportedly ranges include `0x80000000–0xffffffff` and `0x880000000–0x9ffffffff`, with fragmentation/reservations | Preserve the full `/proc/iomem` and live DT reserved-memory output. Do not infer usable RAM from broad ranges; carve out reserved regions based on evidence. |
| Timer binary scan | Earlier transcript reported seven `CNTFRQ_EL0` reads in `ntoskrnl.exe` | `findfrq.out` was not accessible in the conversation. The number of read sites alone does not establish how the kernel uses the value or whether it is fatal. Re-run the scan and preserve disassembly/RVAs before drawing conclusions. |

**Important correction in certainty:** the earlier conversation stated that EDK2 cannot fix `CNTFRQ_EL0` at EL1 and that Windows almost certainly cannot tolerate a bad value. Treat this as a hypothesis to investigate, not a demonstrated conclusion. Architectural access controls and any firmware mediation need to be checked against the actual SoC/firmware. Likewise, the presence of EL1 entry does not establish whether the Samsung hypervisor exposes any relevant SMC/HVC service.

#### Read-only commands requested in the continuation

On the phone, after booting the usual Linux image through `go2.sh`, the conversation proposed collecting the live framebuffer node and timer evidence:

```sh
{
  for n in /sys/firmware/devicetree/base/framebuffer@fa000000 \
           /sys/firmware/devicetree/base/reserved-memory/fb@fa000000; do
    echo "== $n"
    for p in "$n"/*; do
      printf '%s: ' "$(basename "$p")"
      xxd -p "$p" 2>/dev/null | head -c 64
      echo
    done
  done
  echo '== arch timer / CNTFRQ logs =='
  dmesg | grep -iE 'arch_timer|CNTFRQ'
  echo '== timer clock-frequency property (if present) =='
  xxd -p /sys/firmware/devicetree/base/timer/clock-frequency 2>/dev/null
} 2>&1 | tee /root/winboot_fb.txt
```

The original continuation also showed a `taskset`/Python loop, but its Python body only imported `ctypes` and `os`; **it does not read `CNTFRQ_EL0`** and should not be mistaken for a valid per-CPU register test. A correct test would require an explicitly reviewed, safe method to execute the register read on each CPU; do not use arbitrary `/dev/mem` access or writes. Preserve the exact test source and output if such a test is run.

On the PC, from `~/s21`, inspect the current packer, its directory, and the timer scan output without changing the boot scripts:

```sh
cd ~/s21 && {
  echo '== pack.py =='; cat s21stub/pack.py
  echo '== s21stub directory =='; ls -la s21stub
  echo '== findfrq.out =='; cat winwork/findfrq.out
} 2>&1 | tee /tmp/winboot_pc2.txt
```

The broader milestone-1 PC collection from §13.7 should also be run to capture the exact `go2.sh`/packer flow, image sizes, header fields, partition-size evidence, and whether the EDK2 work directory exists. Keep `go.sh` and `go2.sh` read-only during inspection.

#### Build state and immediate next steps

1. Let the current build finish; capture the complete build log and exit status.
2. Check the resulting kernel `.config` for `CONFIG_KEXEC=y` (and any relevant kexec-file-load setting if the workflow depends on it). Do not infer success merely because compilation is still progressing or object files exist.
3. Before booting any new image, verify which exact artifact `go2.sh` loads and preserve a known-good image. If the kexec-enabled image is tested, record the exact command, artifact hash, and result; do not overwrite the fallback.
4. Re-upload `exynos9810-woa-main.zip` if its EDK2 layout is to be reviewed. Until its contents are available, the S9+ platform remains a possible reference only, not evidence that its board support is portable to the S21+ Exynos 2100.
5. Resolve the real framebuffer stride and memory map from raw logs. Only then begin a minimal EDK2 framebuffer-pattern build; keep WinPE and Windows-driver work deferred until that test is repeatable.

**Status at this update:** user says the build is still compiling. The `go2.sh` workflow is clarified, but the requested raw phone/PC logs, packer contents, timer disassembly, EDK2 ZIP, build completion, and any EDK2 framebuffer test have not been supplied in this conversation. No Windows or WinPE boot has been demonstrated.

### 13.9 Build #40 (`step40.sh`, kexec fragment) — built, NOT yet booted (2026-10-18)

Everything below is taken from the pasted build output unless marked as hypothesis. This supersedes the "build still compiling" status in 13.8.

#### Build command (as used)

`sudo docker run --privileged --rm tonistiigi/binfmt --install arm64 && rm -f Image && ./step40.sh 2>&1 | tee step40c.log` (arm64 Debian container under qemu on an amd64 host). `rm -f Image` deletes the previous image, so copy it to `Image.good-<date>` first. The known-good "stock" image is `~/shtuff/s21-safe/boot-stock.img` (correction 2026-10-20: the user states this file is the **Magisk-patched** Android boot image, not a pristine stock one; see section 14).

#### Failure 1: stale host tool `relacheck` (fixed)

- Symptom (first `step40.log`): `/bin/sh: 1: arch/arm64/kernel/pi/relacheck: not found`, `Error 127` on `idreg-override.pi.o`, `map_kernel.pi.o`, `map_range.pi.o`; `arch/arm64` target fails, so `vmlinux`/`Image` could never link.
- Cause (measured): `linux/arch/arm64/kernel/pi/relacheck` was an x86-64 ELF (`readelf`: `Advanced Micro Devices X86-64`, dated Oct 4) in a tree otherwise built as AArch64. Make considered it up to date, so it was never rebuilt for the arm64 container; the x86-64 loader does not exist there, hence "not found". All other host tools (`fixdep`, `dtc`, `kallsyms`, `modpost`, `sorttable`, `conf`, `asn1_compiler`, `mk_elfconfig`) were AArch64.
- Fix: delete the binary so it rebuilds. **Mistake made:** the delete pattern `*relacheck*` also removed the source `relacheck.c`; it was restored from upstream (`raw.githubusercontent.com/torvalds/linux/<tag>/arch/arm64/kernel/pi/relacheck.c`, identical on v6.18 through master, 3165 bytes, sha256 `797d7f37d23e2db40b5111e06490658a2ef5d261e18b0309750040cef73733de`). The tree reports kernel version `7.3.0-rc5`; the git tag form is `v7.3-rc5`, and the tree has no `.git`.
- Verified in the next run: `HOSTCC arch/arm64/kernel/pi/relacheck` appears and all five `.pi.o` steps pass.
- Lesson: when switching between a native host build and the arm64 container, remove host-built tools with an exact path (`rm arch/arm64/kernel/pi/relacheck`), never a wildcard.

#### Failure 2: objects vanishing mid-build (resolved by clean rebuild; cause unproven)

- Symptom (`step40b.log`): `ar: drivers/ptp/ptp_vclock.o: No such file or directory`, same for `drivers/gpu/drm/drm_debugfs_crc.o` and `drivers/bluetooth/hci_ldisc.o`, and `fixdep: error opening file: drivers/ufs/core/.ufs-sysfs.o.d`. The compiles themselves had succeeded; no source errors.
- Hypothesis (not confirmed): a second build still running in a leftover container from the first run (Ctrl+C often does not stop `docker run` without `-t`), or a full disk. `docker ps` / `df -h` output was not supplied. Procedure used: stop every container, delete zero-size `.o` and tiny `built-in.a` files, rebuild with only one build running. The rebuild completed.

#### Result

- `Image`: 18,212,872 bytes, Oct 18 17:55, sha256 `0bf217744c64dd2653b5f413a722c07cd3a9518befe0c90e83f81219ec0f47ff`.
- `t2s.dtb`: 30,659 bytes, sha256 `47d2340c29a8468deb5554c2a11fc0916147b115e8cad338d17fd14a15c4690d` (built from `../exynos2100-t2s-firstlight-v31.dts`; dtc warnings only: empty `ranges` in `/abox@18c50000`, duplicate unit-address `15860000` between `system-controller` and `pmu-if`).
- `boot-mainline40kx.img`: 67,108,864 bytes (same as stock), boot header v3, page 4096, kernel section 18,212,872 -> 20,342,723 bytes, tail 45,858,816 bytes; sha256 `1e939c1d938415326b23215b26fb919086e9eaa181d0cb4791a346d639182780`.
- Script output: the AVB footer step prints `hash descriptor is now stale`; the script's own message says to flash the image and then run `./pushroot.sh` (needs `ArchLinuxARM-aarch64-latest.tar.gz`). The `go2.sh` relationship to this image is still unconfirmed.
- The script's config assertion list (REGULATOR, I2C_EXYNOS5, UFS/SCSI, EXT4, USB gadget, BT HCIUART/BCM, PCI, BRCMFMAC_PCIE, DMA_RESTRICTED_POOL, etc.) all print `=y`; embedded-string checks for `t2s-s2dos05`, `t2s-poweroff`, `t2s_usbphy` and the init v5.0 string are all >=1.

#### What is and is not established about kexec

- Established: the fragment `t2s-kexec.fragment` merged (only reported change: `CONFIG_SUSPEND=y`), and `machine_kexec.o`, `relocate_kernel.o`, `kernel/kexec_core.o`, `kernel/kexec.o` compile. No `kexec_file.o` appeared, so only the `kexec_load` syscall path is expected.
- **Not established:** `CONFIG_KEXEC=y` in the final `.config` (the script's assertion list does not include it), that this image boots, and that `kexec` works on this phone. Do not mark kexec as working yet.

#### Next steps (in order)

1. `grep -E '^CONFIG_KEXEC=|^CONFIG_KEXEC_CORE=|^CONFIG_CRASH_DUMP=' ~/s21/linux/.config`.
2. Confirm the fallbacks exist: `Image.good-*` and `~/shtuff/s21-safe/boot-stock.img`.
3. Boot `boot-mainline40kx.img` through the normal flow and confirm Linux comes up exactly as before (UFS root, USB networking) before testing anything kexec-related.
4. On the phone, with `kexec-tools` installed: first `kexec -l` only (no `-e`) with the same Image, DTB and command line, and check `/sys/kernel/kexec_loaded` reads `1`. Run `kexec -e` only after that, and record the result either way; shutdown of Samsung-specific devices (S2MPU, ACPM) before the jump is an untested risk.
5. In parallel (read-only): the `winboot_fb.txt` phone block and the PC `pack.py` / `s21stub` / `findfrq.out` collection from 13.8; real per-CPU `CNTFRQ_EL0` reads still need a correct test (the 13.8 Python loop does not read the register).

### 13.10 kexec test results and boot-stub probe values (2026-10-18) — measured + inference

Image under test: `boot-mainline40kx.img` (build #229, `uname`: `Linux 7.3.0-rc5 #229 SMP PREEMPT Sun Oct 18 16:55:13 UTC 2026`). It boots normally (Arch Linux ARM, Wi-Fi up, f2fs data mounted, Mali listed by fastfetch).

#### Measured

- `.config`: `CONFIG_KEXEC=y`, `CONFIG_KEXEC_CORE=y`, `CONFIG_CRASH_DUMP=y` (this closes the open item in 13.9). `/sys/kernel/kexec*` entries exist.
- `kexec-tools 2.0.32` installed with pacman. `kexec -l /root/Image.kx --reuse-cmdline` (Image sha256 `0bf21774...ec0f47ff`, matches the build) succeeded: `/sys/kernel/kexec_loaded` read `1`, and `0` after `kexec -u`. Warnings `Can't open (/proc/kcore)` / `can't get the VA_BITS from kcore` appeared (no `/proc/kcore` in this kernel); load still worked. The live DTB `/sys/firmware/fdt` is 30659 bytes (same size as `t2s.dtb`).
- Running cmdline: `console=tty0 ignore_loglevel loglevel=8 panic=0 oops=panic clk_ignore_unused pd_ignore_unused systemd.mask=alsa-restore.service systemd.mask=alsa-state.service systemd.log_level=debug systemd.log_target=kmsg systemd.show_status=1 log_buf_len=4M`. `oops=panic panic=0` turns any oops into a hang.
- `systemctl kexec` (after `kexec -l`): systemd shut down and pivoted into the exitrd, the ext4 loop root unmounted, all loop devices detached, driver shutdown hooks ran (`slsi_ts`, `samsung_abox_shutdown`, `[sda] Synchronizing SCSI cache`), then `kexec_core: Starting new kernel`. Immediately after:
  - `psci: CPU1 killed (polled 0 ms)` at 166.355441
  - `Internal error: Oops - BUG: 00000000f2000800 [#1] SMP` at 166.355445, `CPU: 1 ... Comm: swapper/1`, `pc : cpu_die+0x34/0x38`, call trace `cpu_die` <- `do_idle` <- `cpu_startup_entry` <- `secondary_start_kernel`, then `Kernel panic - not syncing` and a hang.
  - Code bytes `... d63f0020 (d4210000)`: `blr x1` (the `cpu_ops->cpu_die` call) followed by `brk #0x800` (`BUG()`).
- The phone needed a hard reset. After boot, f2fs ran `f2fs_recover_fsync_data` and mounted at checkpoint `36d5cf39` (expected: the f2fs holding the loop image could not be unmounted at shutdown). No ext4 recovery messages were seen in the grep.
- Full crash text is in `console-ramoops-0` (copied to `/root/console-prev.txt` on the phone). `dmesg-ramoops-0` instead contained boot-stub output (below), apparently written after the panic.

#### Interpretation (inference, return value not yet observed)

- The jump itself was never attempted. `kexec` first runs `machine_shutdown()`, which offlines every secondary CPU starting with CPU1. In `cpu_die()` the PSCI `CPU_OFF` call returned to CPU1 (upstream `cpu_die()` does `ops->cpu_die(cpu); BUG();`). In this kernel version `cpu_psci_cpu_die()` discards the return value of `psci_ops.cpu_off()`, so the PSCI return code is unknown and there is no "unable to power off" message.
- The boot CPU's `AFFINITY_INFO` poll for CPU1 reported OFF at once ("polled 0 ms"), 4 microseconds before CPU1 hit the BUG, while CPU1 was still executing. So the firmware reports CPU1 off (or treats it as off) yet `CPU_OFF` returned to the caller. Which firmware component answers PSCI here (hypervisor or secure monitor) and what it returns is unproven.
- Consequence: CPU hotplug-off has probably never worked on this firmware. No test of offlining a CPU is recorded in these notes. Suspend and `echo 0 > .../online` would likely hit the same path.

#### Boot stub probe values (`s21 probe stub`, from `dmesg-ramoops-0`)

| Item | Value | Meaning |
|---|---|---|
| `CurrentEL` | `0x4` | EL1 at entry (measured; matches the earlier "started at EL1" report) |
| `CNTFRQ_EL0` | `0x0` | **Zero on the boot CPU at stub entry, before Linux ran.** Per-CPU values for CPUs 1-7 are still unmeasured. Linux works because the DT supplies 26 MHz. This remains the open Windows blocker. |
| `MIDR_EL1` | `0x412fd050` | Arm Cortex-A55 (boot CPU is a little core) |
| `MPIDR_EL1` | `0x81000000` | Aff0/1/2 = 0, CPU0 |
| `ID_AA64PFR0_EL1` | `0x11112222` | EL0-EL3 all implemented in hardware (so something owns EL2/EL3 above the EL1 entry); GICv3 system-register interface present |
| `ID_AA64MMFR0_EL1` | `0x101122` | 40-bit physical address range |
| `x0` at entry | `0x8b080000` | pointer passed by the bootloader (meaning not yet determined) |
| copy layout | `ml.src=0x80290000`, `ml.kdst=0x80200000`, `ml.kend=0x81740000`, `ml.dtb=0x81750000`, `ml.dtbsz=0x77c3` | kernel copied to `0x80200000`; DTB 30659 bytes placed after it |

The same record contains DECON/display register dumps (framebuffer base `0xfa000000`, `DMA1_SRC_SIZE=0x09600438` = 2400x1080, `WIN2` enabled, `DMA1_STRIDE_0` reads 0). This shows the stub already uses the ramoops region as a debug channel that survives a reset, which is usable for the EDK2 hello test.

#### Next steps

1. Find the PSCI return code: temporarily print the result of `psci_ops.cpu_off()` in `arch/arm64/kernel/psci.c` (one-line debug patch, backup first), rebuild, and rerun the same `kexec -l` + `systemctl kexec` test, reading `console-ramoops-0` afterwards.
2. Independent of that, avoid the failing step: with `maxcpus=1` on the first kernel's command line there are no secondary CPUs to offline, so kexec can reach the actual jump. The cmdline location (boot header via `pack.py`, DT `chosen`, or `step40.sh`) still needs to be found; do not edit `go.sh`/`go2.sh`.
3. Keep `oops=panic` in mind when testing: any fault hangs the phone and needs a hard reset. Keep `Image.good-*` and `boot-stock.img` available.
4. Still pending from 13.8: framebuffer stride (4320 vs 4352) and `pack.py` / `s21stub` listing.

### 13.11 kexec works with `maxcpus=1` (2026-10-18) — measured + inference

**Change:** `maxcpus=1` added at the start of `chosen/bootargs` (line 153) in `exynos2100-t2s-firstlight-v31.dts` (backup `exynos2100-t2s-firstlight-v31.dts.pre-maxcpus`), rebuilt with `step40.sh`. With one CPU online, `machine_shutdown()` has no secondary CPUs to offline, so the failing PSCI `CPU_OFF` path from 13.10 is never reached. (The `step40d.log` build output and the new image hashes were not supplied; record them next time.)

**Evidence the jump happened:**
- Previous kernel's `console-ramoops-0` ends `kexec_core: Starting new kernel` then `Bye!`, with no Oops/BUG after it (`Bye!` is printed by `machine_kexec()` just before the jump).
- The running kernel's `/proc/iomem` shows `Kernel code 81800000-825dffff`, `Kernel data 82860000-82d3ffff`. The boot stub always copies the kernel to `0x80200000` (stub `ml.kdst`, DTB at `0x81750000`), so this kernel was not placed by the stub. Caveat: no normal-boot `/proc/iomem` baseline is recorded; take one next time to make the comparison exact.
- `nproc` = 1, `/proc/cmdline` contains `maxcpus=1`, `dmesg` restarts at 0.0 s with the same kernel (`#229`).
- Wall-clock times are unreliable (journal boot -1 started before boot -2 ended); do not use them as evidence.

**Second kernel's state:**
- UFS enumerated again (`/dev/sda*`), `F2FS-fs (sda34)` mounted with `f2fs_recover_fsync_data` and checkpoint `36d5cf9b` (the data partition could not be unmounted cleanly at shutdown, so recovery is expected), `EXT4-fs (loop0)` mounted r/w, `/` shows 19G used of 32G.
- Slow bring-up under one core (f2fs mount at about 10 s).

**Still not fixed / not known:**
- PSCI `CPU_OFF` still returns to the caller (13.10); CPU hotplug-off is unproven on this firmware. The return code is still unknown (the debug print patch in `arch/arm64/kernel/psci.c` has not been done).
- The second kernel inherits `--reuse-cmdline`, so it also runs on one CPU unless a different cmdline is passed to `kexec -l`.
- `CNTFRQ_EL0=0` on the boot CPU (13.10) remains the open Windows risk; CPUs 1-7 are unmeasured.

**What this enables:** a payload can now be tested without reflashing. `kexec -l` of an arm64 Image-format binary enters at EL1 with the MMU off and `x0` = DTB address (same contract as the boot stub); a failed payload is recovered with a hard reset back to the flashed image. A first payload candidate is a tiny bare-metal program with a 64-byte arm64 Image header that fills the framebuffer at `0xfa000000` (1080x2400, 32 bpp) with a test pattern, which would also settle the stride (4320 vs 4352) by eye. Not started.

### 13.12 First bare-metal payload and framebuffer stride (2026-10-18) — measured + inference

**Payload `fbtest.Image`** (4096 bytes, sha256 `a9f4627df456b4d307a5160aec7d969a2400d63d56c6bb747a8aa91211f6e146`, source `fbtest.S`): a Linux arm64 "Image"-format file (64-byte header: `b start`, `text_offset=0`, `image_size=0x1000`, `flags=0xA`, magic `ARM\x64`) loaded with `kexec -l /root/fbtest.Image --reuse-cmdline`, started with `systemctl kexec` (first kernel running with `maxcpus=1`, see 13.11). It paints 12 vertical colour stripes (90 px each, white, red, green, blue, yellow, cyan, magenta, orange, grey, dark red, dark green, dark blue) into the framebuffer at `0xfa000000`, assuming a row stride of 1080 px (4320 bytes), then parks the CPU. A hard reset returns to the flashed Linux image; nothing is written to flash.

**Result (user report):** the stripes appeared upright and vertical in the expected order, white on the left to dark blue on the right. A wrong stride would shear them diagonally (8 px per row for 4352), so **the hardware scan-out stride is 4320 bytes (1080 x 4 bytes, XRGB8888)**; this supersedes the conflicting-stride row in 13.8. The shear check was by eye; no photo was kept.

**Consequences:**
- The 4352 seen in one earlier log is very likely the pitch of Linux dumb buffers after `patch_simpledrm_pitch.py` (64-byte alignment: 4320 rounds up to 4352); this is inference from the arithmetic and the patch description, not a measured fact.
- Non-Linux code entered via kexec (EL1, MMU off, `x0` = DTB) can draw to the panel: the display keeps scanning out after the Linux shutdown path. Milestone 2 of 13.3 ("EDK2 hello": visible output from non-Linux code) is met in its minimal form.
- Not yet checked: whether the whole 2400 rows were painted, or any gaps (not reported).

**Payload `timerprobe.Image`** (8192 bytes, sha256 `a191b93881095687b9bddd232aa21992031d47919f32ccdcee06c5f194ebfcf8`; sources `start.S`, `probe.c`, `link.ld`; built with `aarch64-linux-gnu-gcc 13.3`, `-mcmodel=tiny -mstrict-align -mgeneral-regs-only`, no relocations, no `adrp`): same Image-header format, 1080-px stride, installs `VBAR_EL1` (vectors at image offset `0x800`, assumes the usual 2 MiB-aligned load), clears the screen, then prints 16-digit hex values with a 3x5 pixel font (yellow digit at left = line number):

| Line | Value |
|---|---|
| 1 | `CurrentEL` (expect `4` = EL1) |
| 2 | `MIDR_EL1` (expect `412fd050` on CPU0) |
| 3 | `CNTFRQ_EL0` read inside the payload (the boot stub read 0) |
| 4 | `CNTVCT_EL0` |
| 5 | `CNTVCT_EL0` delta across a 5,000,000-iteration busy loop (non-zero means the counter ticks; absolute value depends on loop speed with caches off) |
| 6 | `ID_AA64ISAR0_EL1` |
| 7 | `SCTLR_EL1` |
| 8 | marker `5555...`: printed immediately before the write |
| 9 | `CNTFRQ_EL0` read back after `msr cntfrq_el0, 26000000` (26 MHz = `0x18CBA80`) |
| A | marker `600D600D600D600D`: printed only if no exception was taken |
| B, C, D | only if the write trapped: exception vector index (4 = synchronous, current EL), `ESR_EL1`, `ELR_EL1` |

Interpretation plan: line 9 = `18CBA80` with line A shown means EL1 code can set the frequency (on that CPU only); line 9 unchanged/0 with line A shown means the write is silently ignored; lines B-D shown means the write trapped (ESR EC `0` = UNDEFINED). Run result in 13.13. Per-CPU values (CPUs 1-7) are still unmeasured and need PSCI `CPU_ON` from a payload.

### 13.13 Timer probe result (2026-10-18) — measured (read from a photo)

Payload `timerprobe.Image` (sha256 `a191b938...ebfcf8`, verified on the PC) was copied to the phone, loaded with `kexec -l ... --reuse-cmdline` and started with `systemctl kexec` (first kernel on `maxcpus=1`). Values below are transcribed from a photo of the panel (`IMG_0118`); digits of line 4 are the least certain.

| Line | Value | Meaning |
|---|---|---|
| 1 | `0000000000000004` | `CurrentEL` = EL1 |
| 2 | `00000000412FD050` | `MIDR_EL1` = Cortex-A55 (boot CPU) |
| 3 | `0000000000000000` | `CNTFRQ_EL0` = 0, read inside the payload |
| 4 | `00000002484FAEEB` (approx.) | `CNTVCT_EL0` |
| 5 | `000000000003ED74` | `CNTVCT_EL0` delta over 5,000,000 loop iterations (257,396 ticks): the counter ticks |
| 6 | `0000100010211120` | `ID_AA64ISAR0_EL1` |
| 7 | `0000000030500800` | `SCTLR_EL1`: M=0, C=0, I=0 (MMU and caches off) |
| 8 | `5555555555555555` | marker printed before the write |
| 9, A | not shown | the write never completed |
| B | `0000000000000004` | exception vector 4 (synchronous, current EL) |
| C | `0000000002000000` | `ESR_EL1`: EC = 0 (unknown reason / UNDEFINED), IL = 1 |
| D | `00000000802011E0` | `ELR_EL1`: offset `0x11E0` into the payload image (loaded at `0x80200000`) |

**Conclusions**
- `msr cntfrq_el0, 26000000` at EL1 raised an UNDEFINED exception (EC 0). Our own vector caught it, so the exception vector setup worked. This is consistent with the Arm rule that `CNTFRQ_EL0` is writable only at the highest implemented exception level; `ID_AA64PFR0` (13.10) shows EL3 and EL2 are implemented. That rule is from my knowledge of the architecture, not checked against the manual in this session.
- `CNTFRQ_EL0` is 0 on the boot CPU, measured twice (boot stub, 13.10, and this payload). EL1 code, which includes a UEFI image running at EL1, cannot fix it. It would need code at a higher level (the Samsung hypervisor/monitor, which we do not control) or a workaround on the Windows side.
- The counter does tick (line 5 non-zero). The counter frequency itself is still unmeasured: the delta depends on loop speed, and no time reference was used. Linux runs correctly because the DT supplies 26 MHz.
- ELR (line D) was not checked against a disassembly; it should be the `msr` instruction.

**Still unknown:** `CNTFRQ_EL0` on CPUs 1-7; whether Windows needs `CNTFRQ_EL0` to be non-zero (not verified); the PSCI conduit (smc or hvc) and whether `CPU_ON` works from a payload.

### 13.14 PSCI conduit, CPU affinities, and the PSCI/CPU_ON probe payload (2026-10-18)

**Measured on the phone (device tree, running kernel):**
- `/psci/compatible` = `arm,psci-1.0`; `/psci/method` = `hvc`. PSCI calls from EL1 therefore go to EL2, not directly to EL3.
- Eight CPU nodes `cpu@0`, `cpu@100`, ..., `cpu@700`, each with `enable-method = "psci"`. The 64-bit `reg` of CPU n is `n << 8` (Aff1 = n, Aff0 = 0). These are the target values for PSCI `CPU_ON`. The boot CPU's `MPIDR_EL1` read by the stub was `0x81000000` (affinity fields 0, matching `cpu@0`).

**Inference (not verified):** something at EL2 answers PSCI. That would fit the `CPU_OFF` that returned to the caller (13.10), but what runs at EL2 and how it handles `CPU_OFF` is unknown.

**Payload `psciprobe.Image`** (22464 bytes, sha256 `b3d5c952491c0ca788510317f41b39b0c2cfcd86aab4775bfca943bc8b1c1df6`; sources `start.S`, `probe.c`, `link.ld`, `build.sh` in `psciprobe-src.tar.gz`; `aarch64-linux-gnu-gcc 13.3`, same flags as the timer probe). Same Image header, 1080-px stride, 3x5 font (scale 6), exception vectors at image offset `0x800`; an exception prints rows B, C, D in red (vector index, `ESR_EL1`, `ELR_EL1`). Rows are drawn progressively; the value `CAFEF00DCAFEF00D` means a call is in progress (if it stays on screen, that call hung). All PSCI calls use `hvc #0`. Secondary CPUs are started with `CPU_ON` (function `0xC4000003`), context id = address of a per-CPU mailbox slot, entry `sec_entry` (pure register reads, no stack, no vector table), then park in `wfe`. The boot CPU waits about 26,000,000 counter ticks per CPU for the mailbox flag.

| Row | Content |
|---|---|
| 1 | `CurrentEL` (boot CPU) |
| 2 | `CNTFRQ_EL0` (boot CPU, green; expected 0) |
| 3 | `PSCI_VERSION` (`0x84000000`) |
| 4, 5, 6 | `PSCI_FEATURES` for `CPU_ON` 64-bit, `CPU_OFF`, `AFFINITY_INFO` 64-bit (0 = supported, `...FFFF` = not supported) |
| 7 | `AFFINITY_INFO` before: one hex digit per CPU0..7 in the 8 leftmost digits: 0 on, 1 off, 2 on-pending, F = -1 not supported, E = -2 invalid parameters, other low digits = other negative codes |
| 1-7 (4 rows each, label colour alternates yellow/magenta) | CPU n: `CPU_ON` return value; `MPIDR_EL1` read by that CPU (0 = it never arrived); `CNTFRQ_EL0` read by that CPU (green); `CurrentEL` read by that CPU |
| 8 | `AFFINITY_INFO` after, same layout as row 7 |
| 9 | marker `600D600D600D600D`: the payload reached the end |

**Testing done (emulation only):** run in QEMU 8.2.2 `virt`, `cortex-a55`, 8 CPUs (PSCI 1.1, hvc conduit), with the framebuffer base and CPU affinity shift changed by `-D` options for the test only (`FBBASE`, `AFFSHIFT=0`, because QEMU numbers CPUs `0x1`, `0x2`...). The framebuffer was dumped and rendered. Result: layout and font correct, `PSCI_VERSION` = `0x10001`, `CPU_ON` returned 0 for CPUs 1-7, each secondary reported its own MPIDR, `CNTFRQ_EL0` and `CurrentEL` = 4, and all CPUs showed ON afterwards. The shipped image (`FBBASE` `0xfa000000`, `AFFSHIFT` 8) is byte-identical to the one built before those options were added. **This says nothing about how the Samsung EL2/EL3 firmware behaves**; the phone run is in 13.15.

**Risk:** a `CPU_ON` on this firmware may hang the phone or return an error; recovery is a hard reset (nothing is written to flash). Run with the first kernel on `maxcpus=1` as in 13.11.

### 13.15 PSCI probe on the phone (2026-10-18) — measured (read from a photo, `IMG_0119`)

`psciprobe.Image` was loaded with `kexec -l ... --reuse-cmdline` and started with `systemctl kexec` (first kernel on `maxcpus=1`). It ran to the end (row 9 marker `600D600D600D600D` shown); no exception rows, no row stuck on the in-progress marker.

| Row | Value | Meaning |
|---|---|---|
| 1 | `0000000000000004` | boot CPU at EL1 |
| 2 | `0000000000000000` | `CNTFRQ_EL0` on the boot CPU = 0 (third measurement) |
| 3 | `0000000000010001` | `PSCI_VERSION` = 1.1 |
| 4, 5, 6 | `0000000000000000` each | `PSCI_FEATURES` says `CPU_ON` (64-bit), `CPU_OFF` and `AFFINITY_INFO` (64-bit) are supported |
| 7 | `1111111100000000` | `AFFINITY_INFO` before: all eight CPUs, **including CPU0 which is running**, reported 1 = OFF |
| CPU 1-7, row 1 of each block | `0000000000000000` | `CPU_ON` returned 0 (success) for every CPU |
| CPU 1-7, other rows | all `0000000000000000` | MPIDR, `CNTFRQ_EL0`, `CurrentEL` all 0: **no secondary CPU wrote its mailbox** within about 1 s per CPU (assuming a 26 MHz counter; the real frequency is unmeasured) |
| 8 | `1111111100000000` | `AFFINITY_INFO` after: still all OFF |
| 9 | `600D600D600D600D` | payload finished |

**What this shows**
- `CPU_ON` reports success but no CPU reached our entry point (or none made its write visible to CPU0). The payload did not distinguish these cases.
- `AFFINITY_INFO` is wrong for the running boot CPU (OFF instead of ON), so on this firmware it cannot be trusted. This matches the "polled 0 ms" at `kexec` time (13.10): the firmware answers OFF immediately for any CPU. That the PSCI service behind `hvc` is a stub or emulation is an inference, not proven.
- Linux itself did get at least CPU1 running before `maxcpus=1` was added: the crash log (13.10) shows `CPU: 1 ... swapper/1` executing in `secondary_start_kernel`. So `CPU_ON` worked from Linux in that state. What differs for this payload is unknown. Candidates (none tested): the entry address or its memory region is rejected or ignored by the EL2 layer; the secondary starts in a state where its mailbox write is not visible to CPU0 (caches/attributes); it needs more than 1 s; the firmware keeps per-CPU state that this path does not match.

**Next test (no new payload):** online CPU1 from Linux with `echo 1 > /sys/devices/system/cpu/cpu1/online` on the `maxcpus=1` kernel, check `dmesg` and `/sys/devices/system/cpu/online`. If CPU1 comes up, the firmware `CPU_ON` works in this state and the payload's entry is the problem. Do not offline it afterwards (13.10); `kexec` will then crash again, so end with a hard reset.

### 13.16 Onlining secondary CPUs from Linux on the `maxcpus=1` kernel (2026-10-18) — measured + inference

Command: `echo 1 > /sys/devices/system/cpu/cpuN/online` for N = 1..7, while the kernel runs with `maxcpus=1`. Boot log lines: `psci: PSCIv1.1 detected in firmware`, `Using standard PSCI v0.2 function IDs`, `MIGRATE_INFO_TYPE not supported`, `SMC Calling Convention v1.1`.

**Measured:**
- CPU1 came online: `CPU1: Booted secondary processor 0x0000000100 [0x412fd050]` (Cortex-A55). `/sys/devices/system/cpu/online` read `0-1`, later `0-3`; `/proc/cpuinfo` lists processors 0-3, all `CPU part 0xd05`. So CPUs 1-3 start via PSCI `CPU_ON` and run Linux.
- CPUs 4-7: for each, the kernel printed `CPU features: CPUn: Detected conflict for capability 84 (Spectre-v4), System: 0, CPU: 1`, then `CPUn: will not boot`, `CPUn: failed to come online` (after about 5 s), `CPUn: is stuck in kernel`; the sysfs write returned an I/O error.

**Inference:**
- CPUs 4-7 did run Linux boot code (the capability check runs on the secondary itself), so the firmware powered them on and started them at EL1. Linux then refused to keep them because their features differ from the boot CPU (an A55). That they are a different core type is inferred from this; their MIDR was not printed. The Exynos 2100 is publicly described as 4x A55 + 3x A78 + 1x X1, which would match, but I did not check that here.
- The "stuck in kernel" CPUs stay parked until a reset.
- **Consequence for 13.15:** the firmware's `CPU_ON` works from Linux for all eight CPUs (at least to the point of starting them). So the payload's failure (success return, no arrival) comes from something in the payload's call or environment, not from missing firmware support. Candidates (untested): entry address or its memory region; context id; mailbox write not visible to CPU0; arrival later than 1 s.
- Any further `kexec` in this boot would crash (13.10); end the session with a hard reset.

**Payload `psciprobe2.Image`** (22720 bytes, sha256 `c56c6522333dff1e0978ff2a6db514978de6c89e29b56d0f4414da139b5e2650`, sources in `psciprobe2-src.tar.gz`): same as `psciprobe.Image` (13.14) with these changes: (1) each secondary draws a 40x40 **green** block as its first action and a **blue** block after its register reads, at x = 550 + 50 x CPU index, y = 100 (green) and y = 160 (blue), so arrival is visible even if the mailbox is not; (2) the mailbox line is flushed (`dc civac`) by both sides; (3) per-CPU wait raised to about 3 s (at 26 MHz); (4) after the last CPU the payload waits about 3 s more, then row A shows one digit per CPU (CPU0 = 1, CPUs 1-7 = their flag at that moment: 1 = arrived at some point). QEMU test (same method as 13.14): all 14 markers drawn, all flags 1. Phone run not yet done.

### 13.17 `psciprobe2` on the phone (2026-10-18) — measured (read from a photo, `IMG_0120`)

Loaded with `kexec -l /root/psciprobe2.Image --reuse-cmdline` (kexec placed the image at `0x80200000`, DTB at `0x80206000`), first kernel on `maxcpus=1`, `nproc` = 1, then `systemctl kexec`. The payload ran to the end (row 9 `600D600D600D600D`).

- Rows 1-7 are the same as in 13.15: EL1, `CNTFRQ_EL0` = 0, `PSCI_VERSION` 1.1, `PSCI_FEATURES` 0 for `CPU_ON`, `CPU_OFF`, `AFFINITY_INFO`, `AFFINITY_INFO` before = `11111111` (all OFF, including the running CPU0).
- CPUs 1-7: `CPU_ON` returned 0 for every CPU; MPIDR, `CNTFRQ_EL0` and `CurrentEL` rows all 0; `AFFINITY_INFO` after still `11111111`.
- Row A = `1000000000000000`: no CPU raised its mailbox flag even after the extra wait (about 3 s per CPU plus about 3 s at the end, assuming 26 MHz).
- **No green or blue marker squares appear anywhere on the panel** (the area right of the text column is black in the photo). The markers are written straight to the framebuffer as the first action of `sec_entry`, so no secondary CPU visibly executed even the first instructions of the entry code.

**What this rules out and leaves open:** mailbox cache visibility is no longer a good explanation (the markers do not depend on it). Still open: the EL2/EL3 layer ignores or rejects the entry address (for example only accepting addresses inside the original kernel image) while returning 0; the context id matters (Linux passes 0, the payload passes a slot address); the CPU starts but faults or runs somewhere its stores do not reach the framebuffer (for example with the MMU on); or the call is silently dropped for another reason. Differences from the Linux call: entry address (payload memory at `0x80200000` + offset vs the kernel's `secondary_entry`) and context id.

**Planned test (`psciprobe3`):** use three A55 CPUs for three variants, with context id 0 like Linux: CPU1 = entry in the payload image as before (isolates the context id); CPU2 = a copy of the entry stub placed at the start of the old (now dead) kernel text; CPU3 = a copy of the stub placed at the old kernel's exact `secondary_entry` physical address. Needs that address from the phone: `kernel_code.start + (VA(secondary_entry) - VA(_stext))` from `/proc/kallsyms` and `/proc/iomem`. Not built yet.

### 13.18 Old-kernel `secondary_entry` address and `psciprobe3` (2026-10-18)

**Measured on the phone (running kernel #229):** `_stext` = `ffff800080010000`, `secondary_entry` = `ffff800080dcf594` (from `/proc/kallsyms`), so `secondary_entry` is at offset `0xdbf594` from `_stext`. The `/proc/iomem` lookup for the physical start of "Kernel code" returned nothing (the line is indented; the awk field split was wrong), so the physical start used below is the `81800000` recorded in 13.11 (`Kernel code 81800000-825dffff`), not re-measured in this boot. Physical `secondary_entry` = `0x81800000 + 0xdbf594` = `0x825bf594` (inference, assuming that base).

**Payload `psciprobe3.Image`** (22976 bytes, sha256 `8b2560f237b499f909cf23f5b8024e567723eb37a9b4a6b8faedb5acf21c63a2`, sources in `psciprobe3-src.tar.gz`): same display and header as `psciprobe2.Image` (13.16, 13.17) with a position-independent secondary stub that is copied to different addresses and started with `CPU_ON` and **context id 0** (as Linux does). The stub finds its CPU index from `MPIDR_EL1` (Aff1), reads the mailbox address from a literal patched by the boot CPU, draws the green and blue markers, and writes the mailbox. Variants, one CPU each (all Cortex-A55): CPU1 = stub in the payload image (isolates the context id); CPU2 = stub copied to `0x81800000` (start of the old kernel text); CPU3 = stub copied to `0x825bf594` (old `secondary_entry`, only 4-byte aligned, so the stub uses 32-bit accesses). The old kernel is dead after the `kexec` jump, so overwriting its text is harmless. Each CPU block has 5 rows: entry address passed (shows `CAFEF00DCAFEF00D` while the stub is being copied), `CPU_ON` return, `MPIDR_EL1`, `CNTFRQ_EL0` (green), `CurrentEL`. Row A: flags after a further ~3 s (CPU0 = 1, CPU1-3 = digits 2-4). Row 9: end marker. Markers at x = 550 + 50 x CPU index, y = 100 (green) and 160 (blue).

**QEMU test (same method as 13.14):** copy targets moved into RAM (`KBASE=0x48000000`, `PENTRY=0x48100004`), `AFFSHIFT=0`; all three variants started, all markers drawn, row A `1111...`. Not run on the phone.

**Reading the result:** if only CPU2 and/or CPU3 show markers, the EL2/EL3 layer only accepts entry points in the old kernel text (CPU3 only: exact address needed). If CPU1 also arrives, the context id was the problem. If none arrive, neither the entry address region nor the context id explains it; next candidates are the CPU starting with a different execution state, or the call needing preparation that Linux does and the payload does not. A stage-2 write fault when copying into the kernel text region (rows B, C, D red, or a hang with `CAFEF00DCAFEF00D` on the entry row) would show that region is protected.

### 13.19 `psciprobe3b` result: CPUs 1-3 start via `CPU_ON` (2026-10-18)

**Correction:** the kernel's physical base on this boot was `80200000-80fdffff` (`/proc/iomem`), not the `81800000` assumed in 13.18, and the payload itself loads at `0x80200000`. `psciprobe3.Image` was binary-patched to `psciprobe3b.Image` (sha256 `f37b79cea8e1c6a17ff9ea4e757338a2a0c2c05778c581c9388e95b5b2eb16ac`): CPU2 stub copied to `0x80400000`, CPU3 stub to `0x80fbf594` (= `0x80200000 + 0xdbf594`, old `secondary_entry`). The kernel base differs between boots; re-check `/proc/iomem` before any copy-to-old-kernel variant.

**Measured (photo):** all three secondaries ran their stub (green + blue markers for CPU1, 2, 3; flags row A = `1111`; end marker `600D...`). `CPU_ON` returned 0 for each. `MPIDR_EL1` = `0x81000100`, `0x81000200`, `0x81000300`. `CNTFRQ_EL0` = 0 on all three. `CurrentEL` = 4 (EL1) on all three. `PSCI_VERSION` = `0x10001` (1.1); `FEATURES` for `CPU_ON`, `CPU_OFF`, `AFFINITY_INFO` = 0 (supported). `AFFINITY_INFO` row 7 = all OFF, including the running boot CPU (unreliable, as in 13.15).

**Conclusions:** the entry address is not the problem: the in-image address (CPU1), the dead kernel text (CPU2) and the old `secondary_entry` (CPU3) all started. The earlier no-start result (13.17) used a mailbox address as context id, so the context id is the likely cause (inferred, not isolated by a test). `CNTFRQ_EL0` is 0 on the secondaries too, so the firmware never programs it on any core.

### 13.20 `psciprobe4`: CPUs 4-7 + MIDR (2026-10-18), built, not yet run

`psciprobe4.Image` (22976 bytes, sha256 `e18bf4049fe45a42e7cb84bb273cc321283870b417fc2c5c97a57dde3575977a`, sources `psciprobe4-src.tar.gz`; clang `--target=aarch64-none-elf` + `ld.lld`, not gcc; no QEMU available when built, so only statically checked). Derived from psciprobe3: starts CPUs 4-7 one at a time, all at the in-image stub, context id 0. The stub also stores `MIDR_EL1`. Rows 0-6 as before; row 7 (label 8) = boot CPU `MIDR_EL1`. Per CPU n (4-7), 6 rows from row `9 + 6(n-4)`: entry address, `CPU_ON` return, `MPIDR_EL1`, `MIDR_EL1`, `CNTFRQ_EL0` (green), `CurrentEL`. Row A (row 34): flags, digit n = CPU n. Row 9 (row 35): end marker. Markers at x = 550 + 50n, y = 100 (green) / 160 (blue). Not started: CPUs 1-3 (already shown to work).

### 13.21 `psciprobe4` result: CPUs 4-7 start; core types; CNTFRQ_EL0 is unprogrammed (2026-10-18) — measured

**Measured (photo):** all four started (4 green + 4 blue markers; flags row A = `1000111100000000`, i.e. CPU0 and CPUs 4-7; CPUs 1-3 were not started in this run). `CPU_ON` returned 0 for each. `MPIDR_EL1` = `0x81000400`, `0x81000500`, `0x81000600`, `0x81000700`. `CurrentEL` = 4 (EL1) on all. `MIDR_EL1`: boot CPU `0x412FD050` (Cortex-A55); CPUs 4, 5, 6 = `0x411FD410` (Cortex-A78); CPU7 = `0x411FD440` (Cortex-X1). `CNTFRQ_EL0`: CPU4 `0xA1F62A53`, CPU5 `0x31829667`, CPU6 `0x748CB463`, CPU7 `0x82488010`.

**Conclusions:** the topology is 4x A55 + 3x A78 + 1x X1, now measured (confirms the inference in 13.16). The big cores start fine from a payload, so the Linux refusal in 13.16 (Spectre-v4 capability conflict) is Linux's feature check, not a power-on failure. `CNTFRQ_EL0` is 0 on the A55s and different junk on each big core: the register is never programmed by the firmware (architecturally UNKNOWN at reset). None of the values is 26 MHz, so whatever boots Windows must write `CNTFRQ_EL0` on every core itself, and EL1 cannot (13.13), so it needs to be done at a higher level or avoided (Windows reading the frequency from ACPI GTDT/DT instead). Still unverified: whether Windows needs a valid `CNTFRQ_EL0`.

### 13.22 Counter frequency check against a real clock (2026-10-18) — measured + inference

**Measured:** `date` on the phone read 20:16:34 and then 20:21:32 BST, 4 min 58 s apart; the user confirmed this matched real time ("correct"). **Inference:** Linux timekeeping here runs from the arch counter with the DT's 26 MHz, so the counter really runs at about 26 MHz. Not yet ruled out: NTP/chrony disciplining the wall clock would hide an error; `cat /sys/devices/system/clocksource/clocksource0/current_clocksource` and `chronyc tracking`/`timedatectl` would show it. With `CNTFRQ_EL0` = 0 or junk on every core (13.13, 13.21), a Windows-side or UEFI-side fix must write the value 26000000 (`0x18CBA80`) on each core.

### 13.23 Platform facts for UEFI/ACPI (roadmap step 1; `facts.sh` run on kernel #230, 2026-10-18) — measured unless marked

Source: the running Linux kernel, its DT (our hand-built firstlight DTS, so reserved-memory sizes are only as good as the vendor data it was built from) and `/proc/iomem`. Raw output saved as `facts.txt`.

- **Interrupt controller:** `arm,gic-v3` at `GICD 0x10200000` (64 KiB), `GICR 0x10240000-0x1043ffff` (2 MiB); 960 SPIs, 16 PPIs, no extended SPIs. Linux reports `GICD_CTLR.DS=0, SCR_EL3.FIQ=1`: security is enabled, so an EL3 monitor exists. Redistributor stride is not in the DT. 2 MiB for 8 CPUs is 0x40000 each, which would match GICv4 frames; this is an inference, so a MADT should use the GICR discovery-range structure, not a fixed stride.
- **Timer:** `arm,armv8-timer`, DT `clock-frequency` = `0x018cba80` (26 MHz); Linux uses the virtual timer. PPIs in DT order: 13, 14, 11, 10 (each level, flag 8), i.e. GTDT GSIVs 29, 30, 27, 26 for secure-phys, non-secure-phys, virtual, hyp (inference from the DT order, not checked against the GTDT spec). `CNTFRQ_EL0` itself is 0 or junk (13.13, 13.21), so the 26 MHz comes only from the DT.
- **PSCI:** `arm,psci-1.0`, method `hvc`, PSCI 1.1 detected, `MIGRATE_INFO_TYPE` not supported, SMCCC 1.1. (Correction to §13: PSCI conduit is HVC, not SMC.)
- **CPUs:** cpu@0-300 Cortex-A55, cpu@400-600 Cortex-A78, cpu@700 Cortex-X1, `reg` = n<<8.
- **Framebuffer:** `simple-framebuffer` at `0xfa000000`, 1080x2400, stride `0x10e0` (4320), `a8r8g8b8`, node size `0xa00000`; the enclosing reserved region `fb@fa000000` is `0x1400000` (`fa000000-fb3fffff`, no-map).
- **RAM banks (DT `memory@`):** `0x80000000` size `0x38a00000`; `0x880000000` size `0x1a000000`; `0x89a800000` size `0x165800000`; `0xc1400000` size `0x1ec00000`; `0xe1300000` size `0xdd00000`; `0xefe60000` size `0x1a0000`; `0xf0010000` size `0xfff0000`. Much of it is `no-map` reserved-memory (about 25 nodes: `ram_base@80000000`, `kaslr@80001000`, `ramoops@8f000000` (256 KiB), `ect_binary@90000000`, `sec_debug_next@91200000`, `secure_camera_heap@96000000`, `ufs-dma@a8000000`, many `rsv@...` blocks, and `abox-rmem@88d800000`). Any UEFI memory map must mark all of these reserved; the exact list is in `facts.txt` and `/proc/iomem`.
- **Not seen / not applicable:** PCIe is DesignWare (`dbi 0x113f0000`, `config 0x20ffe000`), not ECAM, so Windows PCI enumeration would need an ECAM-compatible description or a driver (not investigated). No `status` property on the framebuffer node (script noise, harmless).
- **Script noise:** the `compatible: No such file` lines in `facts.txt` are nodes with no `compatible`; not errors.

### 13.24 T2sPkg builds (roadmap step 1; 2026-10-18, session 2) — built, NOT run on the phone

`Platform/T2sPkg/T2sPkg.dsc` and `T2sPkg.fdf` are derived from the S9 `Star2LtePkg` files. Swapped in: `FbSerialPortLib`, `ArmGenericTimerCounterLibFixed` (26 MHz hard-coded), `T2sPlatformLib`, ArmPkg `PlatformBootManagerLib`, `ArmPsciResetSystemLib`, `FrameBufferBltLib`, MdeModulePkg `AcpiPlatformDxe` (table FFS GUID set through `PcdAcpiTableStorageFile` = AcpiTables.inf `FILE_GUID`). Dropped: UFS, USB debug, GPIO/UART/HSI40 handoff, winload patches, UiApp/Shell. PCDs: `PcdMonitorConduitHvc=TRUE`, GICD `0x10200000`, GICR `0x10240000`, RAM `0xA8100000` + `0x10900000`, FD/FV `0xA8100000` + `0x700000`, 8 cores / 3 clusters, timer GSIVs 29/30/27/26.

Build: edk2 master `c1415771ac59`, clang 18 + lld, `-t CLANGDWARF -b RELEASE`, about 50 s, 0 errors. Output `T2S_UEFI.fd` = 7340032 bytes (FVMAIN 0xcc508 of 4 MiB used; FVMAIN_COMPACT.Fv 0x37000 bytes).

Fixes needed to get there (all in the written-but-uncompiled files or the new DSC):
- `PcdDefaultTerminalType` must be 4 (TTYTERM): ArmPkg `PlatformBm.c` static-asserts it.
- `T2sRamManagerDxe`: `Library/ArmMmuLib.h` does not exist in this edk2 and was unused; include and library class removed.
- **`Fadt.aslc` was wrong**, not just a warning: the positional initializer was misaligned by two fields (clang: "excess elements", `Flags` truncated 3145728 -> 0). Rewritten with designated initializers. Decoded with `iasl -d` afterwards: rev 6.3, PM profile tablet, flags `0x00300000` (HW-reduced, low-power S0 idle), ARM flags `0x3` (PSCI compliant, use HVC).
- Decoded and checked with `iasl`: MADT (8 GICC with UIDs 0-7, MPIDR `n<<8`, efficiency 0/0/0/0/1/1/1/2, maintenance GSIV 25, GICD `0x10200000` v3, GICR range `0x10240000` + `0x200000`), GTDT (104 bytes, GSIVs 29/30/27/26, flags 6 = level, active-low, always-on), PPTT (276 bytes, package -> 3 clusters -> 8 leaves). The `.acpi` files in the build dir are padded past the header `Length`; `iasl` trips on the padding, `AcpiPlatformDxe` uses the header length.
- GenFv writes `b +0x400` at FD offset 0, and that is `_ModuleEntryPoint` of PeilessSec, so "jump to the FD base" is the right entry.
- Still true: PMU GSIV is 0 (unverified), PPTT cluster split is inferred, whether Windows accepts the GICR-range MADT is unknown, CNTFRQ risk unchanged.

### 13.25 Bootshim and `Tools/mkimage.sh` (2026-10-18) — built, emulator-tested only

`Platform/T2sPkg/Tools/bootshim/start.S` + `link.ld`, wrapped by `Tools/mkimage.sh <fd> [out.Image]` (needs clang, ld.lld, llvm-objcopy; `FD_BASE` env overrides `0xA8100000`). One file, FD embedded with `.incbin`, so the arm64 Image header `image_size` (0x701000 = 4 KiB shim + 7 MiB FD) covers everything `kexec -l` must load. Header as in the probes (flags `0xA`, text_offset 0).

Shim behaviour, MMU off, EL1, x0 = DTB: mask DAIF; zero the console cursor page at `0xFAA00000` (`T2S_FB_SCRATCH`); copy a position-independent stub (the whole shim code is 0x160 bytes, so the stub is under 0x100) to `0xFAA01000` (inside the reserved `fa000000-fb3fffff` FB region, so the stub cannot be overwritten when the loaded Image overlaps the FD destination); the stub does `dc civac` over the destination (so stale dirty Linux lines cannot be evicted over the FD), moves the FD to `0xA8100000` (overlap-safe in both directions, 16 bytes per step, all accesses aligned because the MMU is off), `dc civac` again, `ic iallu`, then `br 0xA8100000` with x0 = DTB and x1-x3 = 0.

Not verified: the choice of `0xFAA01000` for the stub (reserved by the DT, but never written from a payload before); the cache-maintenance sequence on the real A55 (only run under QEMU, which does not model stale-line behaviour); copy time with Device-memory accesses (7 MiB, expected to be slow, not measured).

New build option: `-D T2S_FB_STOP_WHEN_FULL=1` freezes the on-panel console when the first screen is full instead of wiping and wrapping (default 0). A long exception dump otherwise destroys the boot log (seen in the emulator).

### 13.26 QEMU smoke test (2026-10-18) — emulated, NOT the phone

qemu-system-aarch64 8.2.2, `-M virt,gic-version=3 -cpu cortex-a76 -m 3000M -kernel T2S_UEFI_stop.Image` (RAM base 0x40000000, so `0xA8100000` and `0xFA000000` are plain RAM; dump via monitor `pmemsave 0xFA000000 0xA01000 "file"`, render as BGRA 1080x2400 stride 4320). Boot enters at EL1 like the phone.

**Observed:** the shim copy worked; SEC prints `T2s: SEC platform init, MPIDR 0x80000000`, `SecMain: No TransferList found`, FV decompression, `Loading DxeCore at 0x00B81B7000`, `CoreInitializeMemoryServices` on `0xB0A01000` + `0x77B6000`, HOB list, memory allocations in the `0xA8100000` window. So `FbSerialPortLib` (SEC and DXE), PeilessSec, LZMA'd FVMAIN and the DXE core all work to that point. Later the run stops in `ArmGicDxe` (ELR `0xB8082BD4`) with a data abort, `FAR 0x10180`. That is GICR + 0x10000 + 0x180 with GICR base 0: QEMU's virt machine has no redistributor at `0x10240000`, so the redistributor scan finds nothing. This is an artifact of the emulator, not evidence about the phone, and it means everything after `ArmGicDxe` (CpuDxe MMU takeover of the FB mapping, timer, ACPI, GOP, BDS) is untested.

### 13.27 Artifacts and next steps

Files in `edk/`: `T2S_UEFI.fd` (sha256 `ee7377e7b596e9d8d2f9a3e8bbed0949f2a154c98931588aef8786f7dd551b85`), `T2S_UEFI.Image` (default console, sha256 `970d4d263a24aecfb21468946ea62c8e84546010b58b95ede23763d9f8ed7d79`), `T2S_UEFI_stop.Image` (`-D T2S_FB_STOP_WHEN_FULL=1`, sha256 `d50e502ad8fe45a430493f502bc2a1e044ca0ed7c54d1605b0cda27942093d8a`, recommended for the first phone run). First phone test: `kexec -l T2S_UEFI_stop.Image` then `kexec -e`, as for the probes; success = any text from SEC on the panel. If the screen stays unchanged, bisect with direct FB writes at the top of the shim (before the copy) and again at the stub's `br`.

### 13.28 First phone runs of the T2s UEFI: BDS reached, Windows Boot Manager loaded (2026-10-19) — from phone photos as described in the session transcript; the photos themselves are not in the archive

Sources for 13.28-13.31 are the session transcript (photo readings) and the files in `s21uefi.zip`. The photos, the launcher source (`T2sLaunch`) and the Windows image (`win.img`, `win_launch.img`) are NOT in the archive, so nothing below could be re-checked against them. Items are marked *seen* (read off a photo), *inferred* (reasoning from code or from those readings) or *untested*.

- *Seen:* a run went through BDS with a 694 MB RAM-backed image exposed as a block device (`LastBlock 0x15AFFF`, about 694 MiB). The FAT driver installed, `\EFI\BOOT\BOOTAA64.EFI` opened, and `bootmgfw.efi` loaded ("Loading driver at 0x0099B144000 ... bootmgfw.efi"). The bootmgr text "Press ESCAPE for boot options" with a white bar appeared.
- *Seen:* an earlier run had an exception; it did not repeat in this run (described as a one-off, cause not identified).
- *Seen, harmless so far:* `ConvertPages: failed to find range 10000000 - 10340FFF` and `102000 - 102FFF` (attribute calls on ranges not in the firmware memory map); `LibGetTime: RtcEpochSeconds ... not found` (clock falls back to the compile-time date, so Windows timestamps will be wrong).
- *Seen, NOT resolved:* `AcpiPlatform start failed: EFI_LOAD_ERROR`. Windows on ARM needs valid ACPI (DSDT, GTDT, MADT, FADT, PPTT). Earlier note 13.24: the `.acpi` files in the build dir are padded past the header `Length` and `iasl` trips on the padding while `AcpiPlatformDxe` uses the header length. Why the platform driver fails to start has not been investigated. Until it is fixed, Windows may have no ACPI at all.
- Test image: 694 MB FAT image (`win.img`) built from the Windows 11 ARM64 ISO `Windows11_Client_arm64_en-us_26300_9457.iso`, with `boot.wim` (about 630 MB). Passed to the payload as a kexec initrd. Recipe in 13.29.
- Payload images in the archive: `T2S_RD.Image` (sha256 `8c1131d8c950ffe8e8bd60eff8dd4dc64319ca193e5b5a925c0b4b0530a604e5`) and `T2S_RD4.Image` (`6eb7835b768f8e867e199d964223e1e5c5cf514efc3c4ac9fb6f7baac652ce69`). Both are 7344128 bytes, the same size as `edk/T2S_UEFI_stop.Image`, but differ from it (about 241k and 155k differing bytes) and from each other (about 156k). They are presumably the T2s firmware rebuilt with RAM-disk support and fixes (*inferred from names and sizes; the source diff is not in the archive*). `T2S_RD4.Image` is the one used in the current runs. `t2s_ws_src_v2.tgz` also contains `Apps/T2sDiag` and prebuilt ACPI `.aml` files that are not in the `edk/ws` tree.

### 13.29 Windows boot test recipe (current) — as run

Host: `~/s21/winwork`. `win.img` is the FAT image; the ISO is loop-mounted at `isomnt`.

```sh
cd /home/tom/s21/winwork && set -e
mountpoint -q isomnt || sudo mount -o loop,ro /home/tom/Downloads/Windows11_Client_arm64_en-us_26300_9457.iso isomnt
cp win.img win_launch.img
mcopy -i win_launch.img isomnt/efi/boot/bootaa64.efi ::/efi/boot/bootreal.efi   # original bootmgr, renamed
mcopy -o -i win_launch.img T2sLaunch.efi ::/efi/boot/bootaa64.efi               # launcher takes the default boot path
sudo umount isomnt
scp win_launch.img root@192.168.1.66:/root/
ssh -t root@192.168.1.66 'cd /root; kexec -u </dev/null 2>/dev/null; kexec -l T2S_RD4.Image --initrd=win_launch.img --mem-min=0x880000000 </dev/null; echo jumping; sleep 2; kexec -e </dev/null'
```

The initrd is placed at or above `0x880000000` (`--mem-min`), so the RAM disk does not collide with the firmware window at `0xA8100000`.

### 13.30 bootmgr stall at the first screen (2026-10-19) — seen + inferred, NOT fixed

*Seen:* after the `LibGetTime` line the screen shows bootmgr's "Press ESCAPE" text and the white bar and nothing changes for 3 minutes, and again for 5 minutes in a later run. No new text. Whether Escape or any keyboard input does anything was not reported.

*Inferred, then partly disproved:*

1. Slow `boot.wim` read through BlockIo. Rejected by reading the code: the RAM-disk region is mapped as normal cached memory, so 630 MB would not take minutes. (Code reading, not a timing measurement.)
2. Zero `CNTFRQ_EL0` (13.21: unprogrammed on this SoC, EL1 write is UNDEFINED, 13.13) read by bootmgr. Idea: the memory-attribute ranges (about 3.4 MB, roughly the bootmgr image size) suggested bootmgr copies itself to low memory and runs the copy, so a patch applied to the original image misses the copy that actually runs.
3. Test of idea 2: `T2sLaunch.efi`, installed as `\EFI\BOOT\BOOTAA64.EFI`, chain-loads the real boot manager as `bootreal.efi` after a 4-second countdown. It scans loaded code for `mrs xN, cntfrq_el0`, redirects each read to a stub returning 26 MHz (the same value the firmware timer library hard-codes), and (second version) also hooks the firmware's `ClearMemoryAttributes`/`SetMemoryAttributes` path so that any range made executable is scanned and patched.
4. *Seen (IMG_0142), corrected 2026-10-19 after reading the photo itself:* the earlier note here misread the numbers. The memory-attribute lines are `ClearMemoryAttributes`/`SetMemoryAttributes` with BaseAddress `0x80C16000`, Length `0x2A6000`, Attributes `0x20000`, followed by smaller ranges up to `0x80F60000` + `0x2000`, i.e. one image of `0x34C000` bytes (about 3.4 MB) at `0x80C16000`. `0x2A6000` is a length, not an address. Those lines are the section-permission calls for that image (EFI_MEMORY_RO `0x20000`, XP `0x4000`, RP `0x2000`). The photo does not show the launcher's own patch lines (read-site count, cave address), so it does NOT show that the CNTFRQ hook patched anything. See 13.32 for what the photo does show.

**Conclusion to carry forward:** CNTFRQ_EL0 patching is in place and did not change the symptom. Do not keep guessing at timers. The state is "bootmgr started, then silent and deterministic".

Remaining candidates, none tested:

- Relocation or vector handoff: bootmgr takes over exception vectors and a fault there prints nothing.
- Timer/interrupt path: GIC or timer state left by the firmware, or an EL2 (Samsung hypervisor) trap on a counter or timer register that bootmgr touches.
- No ACPI (13.28, `AcpiPlatform ... EFI_LOAD_ERROR`) so bootmgr or what it hands off to stalls waiting on a table.
- bootmgr waiting on input or a console it cannot see (Escape/keyboard not tested).
- A hang in a protocol the firmware does not provide (RNG, time, timer event, console input).

### 13.31 Next steps for the Windows boot (2026-10-19) — plan only

Distinguish "hung" from "spinning" before changing anything else:

1. Heartbeat: partly exists already (the `PROBE` print in `T2sTimerDxe`, see 13.32). Replace it with the one-line `HB` heartbeat in `t2s_timer_heartbeat.patch` (unbuilt) to see whether ticks continue after the first print.
2. Make the launcher install its own synchronous-exception vector (set VBAR_EL1 around the chain-load or on a hook) that prints ESR_EL1, FAR_EL1 and ELR_EL1 to the FB. That separates a silent fault from an infinite wait, and gives the address to map back to a module offset (the `Loading driver at ...` base is already printed).
3. Boot something trivial from the same RAM disk (`T2sDiag` from `t2s_ws_src_v2.tgz`, or a minimal EFI app that prints and reads `CNTVCT_EL0`) to separate "firmware broken for any real EFI app" from "bootmgr-specific".
4. Fix `AcpiPlatform` `EFI_LOAD_ERROR` and confirm with the UEFI shell or the diag app that an RSDP is in the configuration table; re-run.
5. Record whether Escape/keyboard reaches bootmgr (no input driver exists in this firmware, so probably not).
6. Only then consider BCD debug settings. There is no serial/USB debug transport on the phone, so boot-debug output would also need an on-panel path; do not assume it works.

Housekeeping: copy `T2sLaunch` source, the photos (including IMG_0142) and `win.img` build notes into `~/s21` and the archive; they exist only on the host now.

### 13.32 Reading IMG_0142: what the stall photo actually shows (2026-10-19) — seen + decoded + inferred

Photo: the last screen of a run, memory-attribute log lines followed by a `PROBE` block (typed here from the photo):

```
PROBE pc=99B3E609C lr=99B3E6080 sp=B89FECD0 spsr=60400005
 x0=99B44C808 x1=1 x2=0 x3=40000
 @99B3E6080: B947DA88 34000068 F9402EA8 AA0803F2
  B94006A8 36080048 D50342FF D53B4228
  9276F908 D51B4228 A8C27BFD F9400BF5
```

**What prints `PROBE`** (found in `t2s_ws_src_v2.tgz`, `Platform/T2sPkg/Drivers/T2sTimerDxe/T2sTimerDxe.c`): it is a debug heartbeat in the firmware's **timer interrupt handler**, printed on every 300th tick. It is not an exception dump. `pc` is the interrupted ELR, `lr/sp/spsr/x0-x3` are the interrupted context, and the three hex rows are the 12 words before the 16-byte-aligned ELR (starting at `lr` here by coincidence of alignment). Consequences:

- *Seen:* timer interrupts do arrive through GIC, `ArmGicDxe` and the handler (at least 300 of them in this run, mostly during BDS and bootmgr start).
- *Seen:* only ONE `PROBE` block is on screen after minutes. With the default EDK2 tick (PcdTimerPeriod default, 10 ms, not confirmed in the DSC) one would appear about every 3 s. So after the 300th tick no further 300th tick printed. Either ticks stopped being delivered, or the CPU is stuck with IRQs masked or inside a handler. The earlier belief "identical PROBE line = identical hang" is weaker than it sounded: the first 300th tick would be identical anyway.
- The identical `pc` across runs means the 300th tick lands at the same instruction every time, i.e. the same IRQ-unmask point.

**Decoded code at the interrupt point (AArch64, hand-decoded, not run through a disassembler):**
```
...6080 ldr  w8,[x20,#0x7d8]
...6084 cbz  w8,+0xc
...6088 ldr  x8,[x21,#0x58]
...608C mov  x18,x8
...6090 ldr  w8,[x21,#4]
...6094 tbz  w8,#1,+8
...6098 msr  daifclr,#2        ; unmask IRQ
...609C mrs  x8,daif           ; <- ELR (preferred return)
...60A0 and  x8,x8,#mask
...60A4 msr  daif,x8
...60A8 ldp  x29,x30,[sp],#0x20
...60AC ldr  x21,[sp,#0x10]
```
ELR is the instruction right after `msr daifclr,#2`, and SPSR `0x60400005` is EL1h with DAIF clear. This is exactly what an IRQ that was pending while IRQs were masked looks like the moment it is unmasked. The code looks like a bootmgr wrapper that restores the interrupt state after a call into firmware (*inferred from the instruction shapes*). Also `x18` is set from a structure (`mov x18,x8`), as Windows does for its per-CPU pointer (*inferred*).

**Which image was running:** ELR `0x99B3E609C` minus the load address `0x99B144000` from the "Loading driver at ... bootmgfw.efi" line is offset `0x2A209C`, inside the ORIGINAL bootmgfw.efi image, not the copy at `0x80C16000`. So at the 300th tick execution was still in the original image. This does not support the earlier theory (13.30 item 2) that the relocated copy was the one running and reading CNTFRQ as 0. The theory is not disproved either, since the stall may come later.

**Relocation is explained, not noise (inferred):** the earlier `ConvertPages: failed to find range 10000000 - 10340FFF` is a request for `0x341000` bytes at `0x10000000`, which looks like bootmgr's preferred image base and size. No RAM exists there, so bootmgr falls back to `0x80C16000` (copy of `0x34C000` bytes). The second failed range, `0x102000 - 0x102FFF`, is one page at `0x102000`, purpose unknown. Real RAM starts at `0x80000000` on this phone (13.23), so bootmgr cannot get its preferred address on this memory map. That is a candidate cause for odd behaviour in the relocation path.

**Other readings:** `sp=0xB89FECD0` is near the top of the firmware window (`a8100000..b89fffff`, 13.25), so this is the firmware's own stack, the normal case for code called from UEFI. `x1=1` and `x3=0x40000` have no meaning I can assign.

**Not known from this photo:** whether Escape works, how long after the last log line the photo was taken, and whether anything is still printing. A video or a second photo ~10 s later would show it.

**Next (unbuilt, untested):** `t2s_timer_heartbeat.patch` replaces the 300-tick `PROBE` with a one-line `HB n=.. src=.. cnt=.. pc=.. sp=.. spsr=..` every 100 ticks. Read it as: lines keep coming, pc moves => bootmgr runs, ticks fine, find where it loops from pc offsets; lines keep coming, pc constant => spin loop in bootmgr at that address; lines stop => IRQ delivery stopped or the CPU is stuck (check `src` of the last line and `spsr` DAIF bits). Applies to `Platform/T2sPkg/Drivers/T2sTimerDxe/T2sTimerDxe.c`; I had no edk2 tree in this session to compile it.

### 13.33 Heartbeat result (IMG_0143, `T2S_HB.Image`, 2026-10-19) — seen + computed: bootmgr is spinning in one loop, timer IRQs are fine

Photo (typed from it; the last digits of `spsr` wrap onto the next row):
```
HB n=800  src=27 cnt=5148245EF pc=99B3E609C sp=B89FECD0 spsr=60400005
HB n=900  src=27 cnt=5160F0107 pc=99B3E609C sp=B89FECD0 spsr=60400005
HB n=1000 src=27 cnt=5179BBB74 pc=99B3E609C sp=B89FECD0 spsr=60400005
```
(`n` is decimal, `%lu`.)

- **Timer/IRQ path works:** ticks keep arriving through GIC to the handler, source INTID 27 (virtual timer PPI), one HB line per 100 ticks. The counter advances `0x18CCB18` = 26,000,152 and then 25,999,981 counts between lines, i.e. 100 ticks per 26 M counts: 100 Hz relative to the 26 MHz the firmware assumes. This is self-consistent by construction (the tick period is derived from the same constant); it does not re-measure the real frequency, 13.22 did that.
- **bootmgr is not hung and not waiting on a dead interrupt:** every sampled tick lands at the same `pc` `0x99B3E609C` (RVA `0x2A209C` in the original bootmgfw image at `0x99B144000`) with the same `sp` `0xB89FECD0` and `spsr` `0x60400005`. It is a tight loop that masks IRQs, does something, and unmasks them at that instruction (13.32), over and over, with no stack growth. The 13.32 reading "ticks stopped after tick 300" is withdrawn: IMG_0142 simply shows the first `PROBE` (tick 300, about 3 s in) and the photo was probably taken before tick 600; I had no timestamp for it.
- **`lr` equals the start of the dumped block** (`...6080`): the code at `...6080` is the instruction after a call that returned, so the loop is "call X, check flag, unmask IRQs, restore DAIF, repeat" (*inferred from the earlier dump*), where `x0 = 0x99B44C808` (inside the same image, RVA `0x30C808`, probably a data structure).
- **Timer and CNTFRQ are therefore not the blocker.** The CNTFRQ patching story (13.30) is neither needed nor shown to matter at this point.
- **GetTime hypothesis checked and mostly dropped:** I suspected bootmgr was waiting for the RTC seconds to change while `GetTime` returns a frozen compile-time date. Reading `EmbeddedPkg/Library/VirtualRealTimeClockLib/VirtualRealTimeClockLib.c` (edk2 `c1415771ac`) shows `LibGetTime` adds `counter / frequency` to the epoch (`BUILD_EPOCH` when the variable is missing), so the returned time does advance each second with the 26 MHz counter. Not excluded entirely (frequency source, runtime-services path), but no longer the lead.

**Open question:** what is bootmgr waiting for in that loop. Candidates: a firmware poll that never returns the expected value (console input, `GetTime`, a protocol, a block read status), or a timeout loop using a time source that does not move the way bootmgr expects. The answer is in the bootmgr code: disassemble `bootreal.efi` (the unmodified `efi/boot/bootaa64.efi` from the ISO) around RVA `0x2A209C` and walk the caller chain. Sanity check for having the right file: the 16 bytes at RVA `0x2A2080` must read `88 DA 47 B9  68 00 00 34  A8 2E 40 F9  F2 03 08 AA` (words `B947DA88 34000068 F9402EA8 AA0803F2`).

### 13.34 Disassembly of bootmgr around the spin point (2026-10-19) — static, from the ISO's `efi/boot/bootaa64.efi`

File: `bootreal.efi` (3,120,648 bytes, sha256 `fae47d78487e781aa06466775cb461adeb7ff7f887fe2c15295bb2eb4f4954e1`), PE32+ AArch64, ImageBase `0x10000000`, SizeOfImage `0x341000` (so the failed `ConvertPages 10000000 - 10340FFF` in 13.28 is bootmgr asking for its preferred base, confirmed). The 16 bytes at RVA `0x2A2080` match the photo's dump exactly, so this is the binary that runs. Disassembled with `llvm-objdump-18` (VMA = ImageBase + RVA).

- The spin point `RVA 0x2A209C` is the tail of a function starting at RVA `0x2A1EA8` (`.pdata` entry), which is bootmgr's **architecture context switch**: it saves the current execution context into the buffer in `x1`, masks IRQs (`msr DAIFSet,#2`), and loads the target context from the structure in `x0`: `TPIDR_EL1`, `SCTLR_EL1`, `VBAR_EL1`, `TTBR0_EL1`, `TTBR1_EL1`, `MAIR_EL1`, `TCR_EL1`, with a `CurrentEL` check and `HCR_EL2` accesses on the escalate/de-escalate path. It ends by re-enabling IRQs only if bit 1 of a flag word in the target context is set (`msr DAIFClr,#2` at `0x2A2098`), then restores `x18` and returns.
- So bootmgr runs with its **own page tables, vectors and `SCTLR`** and switches to the firmware's context for each firmware call. That is why the firmware's IRQ handler (the HB print) only ever runs at this unmask instruction: everywhere else in the loop IRQs are masked.
- Only 4 static call sites call `0x2A1EA8`: RVAs `0x2A1C04` (inside the wrapper at `0x2A1B70`, which itself has **242** callers, i.e. the generic firmware-call wrapper), `0x2A28D0`, `0x2A2C98`, `0x2A2CB4`. Static analysis cannot say which of the 242 firmware calls the loop repeats.
- Not yet decoded: `bl 0x101F0898` (context save helper), and the `CurrentEL`/`HCR_EL2` branch semantics (target level vs current level). On this phone bootmgr runs at EL1 (13.13), so the EL2 branches should not execute; unverified.

**Plan:** `T2S_BT.Image` (sha256 `1d926216ea1b8c227b8403b36ec1b06a4b27ee33246e44ef24c9c33adfefa995`) = `T2S_HB.Image` plus a one-shot frame-pointer backtrace, printed when the same interrupted pc is seen on two consecutive HB samples after tick 400 (the first version keyed on ticks 100/200 would have fired during firmware boot and was replaced before any run); HB lines stop after the backtrace so the screen holds it. The backtrace is of the interrupted code (`BT x19= x20= x21= x22= fp=` and `r0..r13` return addresses, range-checked to 0x80000000..0xFFFFFFFFF). Subtract the image base (`0x99B144000` in the earlier runs; read it from the `Loading driver at` line of that run) to get RVAs, then map to functions with the `.pdata` table of `bootreal.efi`. Built, not run.

### 13.35 IMG_0144 (`T2S_BT.Image`): no HB and no BT lines after the last attribute line (2026-10-19) — seen; cause inferred

IMG_0144 shows the same attribute log as IMG_0142 and nothing after it: no `HB` line and no `BT` line. Two readings: (a) the photo was taken within about a second of the last log line; (b) my trigger in `T2S_BT.Image` fired early and silenced the HB lines. (b) is plausible: the trigger was "same interrupted pc on two consecutive HB samples after tick 400", which a firmware idle loop (ticks landing on one `wfi`) also satisfies. If it fired during BDS, the `BT` lines went onto an earlier screen that the console wipe/wrap has since discarded, and `BtDone` then suppressed all later HB lines. That is my design error; `T2S_BT.Image` is withdrawn. I do not know the time between the last log line and the photo, so (a) is not excluded.

Replacement, `T2S_BT2.Image` (sha256 `cede2581ae9e3dc41a94dc3c1ee663a2b0910465e22469b5ca9807a3dc701679`, built, not run): the trigger now checks the instruction words around the interrupted pc (`msr daifclr,#2` before it, `mrs x8,daif` at it, `and x8,x8,#...` after it: bootmgr's context-switch tail, load-address independent) and requires 20 consecutive ticks (200 ms) landing there with the same `sp` before printing `BT n= pc= lr= sp=`, `BT x19= x20= x21= x22= fp=` and the frame-pointer chain `r0..`. HB lines continue every 100 ticks until then. The pc read is limited to 0x80000000..0xFFFFFFFFF; a pc outside RAM or in an unmapped hole could fault inside the handler (not seen so far).

### 13.36 Backtrace result (IMG_0146, `T2S_BT2.Image`): bootmgr is inside its own page-table mapper (2026-10-19) — seen + disassembled; "hung vs slow" still open

The new trigger worked (typed from the photo): `BT n=770 pc=99B3E609C lr=99B3E6080 sp=B89FECD0`, `BT x19=3 x20=99B44C000 x21=99B44C800 x22=99B44C000 fp=B89FECD0`, return chain `r0=99B3E5C08 r1=99B334A60 r2=99B338478 r3=99B3E6358 r4=99B325410 r5=99B30A8FC r6=99B184728 r7=99B185970 r8=99B1837E0 r9=99B182970 r10=B81B1404 r11=99CBA2724 r12=B81B1404 r13=9A4A1AD70`. The loop was detected at tick 770 (about 7.7 s after the timer started).

Mapping to `bootreal.efi` (image base `0x99B144000`; RVA = address minus base; function starts from `.pdata`):

| frame | return RVA | function RVA | what it is (from disassembly) |
|---|---|---|---|
| fn at interrupt | - | `0x2A1EA8` | context switch (13.34) |
| r0 | `0x2A1C08` | `0x2A1B70` | wrapper "switch to context w0" (242 callers) |
| r1 | `0x1F0A60` | `0x1F0A18` | queries the attributes of one physical page: if not already in context 1, switches to it, runs `AT S1E1R` + `PAR_EL1` (`0x1F0898`), switches back, decodes the MAIR attribute index |
| r2 | `0x1F4478` | `0x1F42F0` | **page-table mapper**: per page, walks/creates the 4-level table (`x20` = root, `x19` = page index, `x21` = page count, `x26` = counter, PTE bits `0x423`/`0x421`), calls `0x1F0A18` for that page's PA, writes the PTE, `dsb sy; isb` |
| r3 | `0x2A2358` | `0x2A20B8` | context/MMU helper (`bl` into the mapper) |
| r4 | `0x1E1410` | `0x1E1300` | caller of the above |
| r5 | `0x1C68FC` | `0x1C6748` | |
| r6-r9 | `0x40728`, `0x41970`, `0x3F7E0`, `0x3E970` | `0x40008`, `0x412A0`, `0x3ED38`, `0x3E130` | early init chain (boot library/memory-manager init; names not recovered) |
| r10, r12 | `0xB81B1404` | outside bootmgr | in the firmware window `a8100000..b89fffff` (probably the DXE core calling the image entry, *inferred*) |

**Reading:** the spin is not a firmware service poll. bootmgr is building its own page tables (memory manager architecture init). The mapper loop `0x1F4338..0x1F44BC` runs `x21` iterations; each iteration calls `0x1F0A18`, which, unless already in context 1, performs two full context switches (`tlbi vmalle1; dsb sy; isb`, writes of `TTBR0/1`, `SCTLR`, `VBAR`, `MAIR`, `TCR`) around an `AT` instruction. That is very slow per page. Candidate explanations, none tested:
1. **Just slow:** the region has a large page count (the mapping could cover large parts of RAM or the RAM disk), so total time is long but finite. The 3-5 minute waits may simply have been too short.
2. **Endless:** a count/length that is wrong or huge because of the memory map the firmware hands over (bootmgr tried its preferred base `0x10000000`, which does not exist here, 13.34), or an `AT`/`PAR_EL1` result that makes the loop re-run.
3. **Each context switch much slower than normal** because the bootmgr context runs with caches or MMU attributes the firmware did not expect.

**Next run: `T2S_PG.Image`** (sha256 `af232786811244102b3d4d7c924cb10cbbffbad4a5fdab448a1654cac3f42c1a`, built, not run). After the backtrace it prints one line per second while bootmgr is in the mapper:
`PG n= va= root= cnt= pfn= pte=` = current page index (`x19` saved by `0x1F0A18`), page-table root, page count (`x21`), base PFN and last PTE, read from the saved frames (`FP2+0x20/0x28/0x30`, `FP3+0x18/0x10`; layout derived from the disassembly of `0x1F0A18` and `0x1F42F0`, not verified at run time). If `va` advances, the rate and `cnt` give the total time. When the loop is left it prints `X n= pc= sp=` once per second instead. Reading the values: `(final va - start) = cnt` is the end condition, `va` here is the running page index (starts at the first page and is incremented once per iteration), so progress = `va_now - va_first_seen`.

### 13.37 Page-table mapper progress (IMG_0147, `T2S_PG.Image`): the loop finishes in about 2.5 s (2026-10-19) — seen + computed

Typed from the photo: `BT n=764 ...` (same chain as 13.36), then
```
PG n=764  va=8E8EE9 root=800AC000 cnt=25C10 pfn=8E6C00 pte=30E
PG n=800  va=8EE401 root=800AC000 cnt=25C10 pfn=8E6C00 pte=30E
X  n=900  pc=B806D610 sp=B89FE9B0
PG n=1000 va=90C505 root=800AC000 cnt=25C10 pfn=8E6C00 pte=30E
```
Reading (assumption: `va` is the running page index starting at `pfn`, incremented once per iteration, from the disassembly of `0x1F42F0`; the field layout was read from the stack by offset, not otherwise verified):

- Region: `pfn` `0x8E6C00` = physical `0x8E6C00000`, `cnt` `0x25C10` = 154,640 pages = 633,405,440 bytes (604 MiB), above the `--mem-min=0x880000000` initrd base: this is bootmgr mapping a ~604 MiB region of the RAM-disk image, plausibly the 630 MB `boot.wim` it just read (*inferred from size and address, not confirmed*). Page-table root `0x800AC000`.
- Progress: index 8,937 at n=764 (5.8 percent), 30,721 at n=800 (19.9 percent), 153,861 at n=1000 (99.5 percent). Rate 60,500 pages/s (n 764-800) and 61,570 pages/s (n 800-1000): linear. Start about n=749, end about n=1000.6 (779 pages left at n=1000). Total about 2.5 s.
- So this loop is **not** the stall: it is slow per page but finishes by itself. The earlier "3-5 minutes" waits are not explained by it.
- The `X n=900 pc=B806D610 sp=B89FE9B0` sample landed in firmware code (firmware window), deeper in the stack than `B89FECD0`, in the middle of the otherwise linear progress. Not understood; likely a tick taken while the firmware context was active during the per-page switch.
- Last line on the photo is `PG n=1000`; no later `X`/`PG` line, and the photo's timing is unknown (n=1100 comes 1 s after n=1000). Either it was taken within that second, or after the mapper finished no further tick was handled by the firmware's handler (bootmgr switching to its own page tables and vectors with IRQs masked would produce exactly this; *hypothesis*).

**Next: `T2S_PG2.Image`** (sha256 `539ef56a1e001024a24e383e7627d0123d2d902208ebac571e8c0d303ab0cc29`, built, not run): same as `T2S_PG` plus re-armed spin detection. After the first backtrace, if the interrupted `(pc, sp)` is identical on 20 consecutive ticks and it is not the known mapper loop (`sp B89FECD0` at the switch tail), it prints a second backtrace `B2 n= pc= lr= sp=`, `B2 x19=...`, `B2 r0=...` (up to 4 episodes). `X` lines continue every second. If nothing is printed after the mapper ends, the firmware's IRQ handler is no longer running and the next step is different (see TODO).

### 13.38 Correction to 13.37, `T2sLaunch.efi` read, and how bootmgr keeps time (2026-10-19) — disassembled, not run

**Correction:** the user states IMG_0147 was taken **one minute after** the bootmgr screen appeared. So "photo too early" is out. After `PG n=1000` the firmware's tick handler printed nothing for at least a minute: bootmgr made no further firmware calls (the handler only ever ran at the firmware-context unmask or inside firmware calls) and runs in its own context with IRQs masked. Cause still unknown: long computation, spin, or silent fault.

**`T2sLaunch.efi`** (20480 bytes, sha256 `f896859cff0dc60af7a1b53e30203e37a029088f5154827bb50ca4c70bb9674b`; only the binary was uploaded, no source). Read from the disassembly:
- Prints `== T2sLaunch ==`, `starting bootmgr in 4s...`, loads `\EFI\BOOT\BOOTREAL.EFI` (LoadImage), prints image base/size, **enables the PMU cycle counter** (`PMCR_EL0 |= 1`, `PMCNTENSET_EL0 = 1<<31`) and prints `PMCCNTR over 100ms: a -> b (delta n)`, scans the loaded image for `mrs xN, cntfrq_el0` words, allocates a "cave" with `AllocatePages(AllocateAddress, EfiLoaderCode)` at the first free page above the image (tries up to 16384 consecutive pages), and replaces each site with `b cave_slot`; each 12-byte slot is `movz xN,#0xBA80 / movk xN,#0x18C,lsl #16 / b back` (= 26,000,000). Then it hooks `ClearMemoryAttributes` in the memory-attribute protocol so images made executable later are patched the same way, and calls StartImage. The strings mention "pmccntr sites" too; I saw no separate PMCCNTR patcher in the disassembly (only the CNTFRQ pattern), so I assume PMCCNTR reads are NOT patched.
- The cave is ordinary allocated memory outside bootmgr's image. Whether bootmgr's own page tables (its context 0) map it is unknown. bootmgr's mapper only maps descriptors of its own memory types (it filters on `type + 0x0FFFFFFC` against bits `0x405`), so a `b cave` executed in context 0 could fault silently. Not tested; `T2sLaunch` printed `cave at ...` lines are not on any photo I have.

**bootmgr time handling** (`bootreal.efi`, RVAs):
- bootmgr has only **2 `CNTFRQ_EL0` reads** (`0x1BC18C`, `0x1D1CB8`) but **410 `PMCCNTR_EL0` reads**. Its own context init (function `0x2A27A0`, which also does the first switch into context 0) enables the cycle counter itself: `PMCR_EL0` (E set), `PMCCFILTR_EL0 = 0x8000000`, `PMCNTENSET_EL0 = 1<<31`, `PMUSERENR_EL0 = 0`, CPACR FP enable.
- `0x1D1CB8` is its **stall routine**: ticks per microsecond = `CNTFRQ_EL0 / 1,000,000`; spins on `CNTVCT_EL0` until `start + ticks_per_us * us`. With CNTFRQ read as 0 it would return at once, with the launcher's 26 MHz it waits properly (26 ticks per us), *assuming `CNTVCT_EL0` really runs at 26 MHz (13.22)*.
- Around `0x1BC194` it **calibrates the PMCCNTR frequency** using that stall: `stall(1us)`, read, `stall(1000us)`, read, `stall(9000us)`, read; if the first interval is longer than the second it retries (up to 10 times); then `freq = ((d9000 - d1000) * 1000) >> 3`. If `PMCCNTR_EL0` does not advance, `d9000 = d1000 = 0` and the **calibrated frequency is 0**. (When a flag bit at that point is clear it instead uses `CNTFRQ_EL0` directly.) A division by a zero frequency on AArch64 yields 0 (no trap), which is the classic way a timeout loop never ends. *This is a hypothesis for the stall, not an observation.* Nothing yet shows where bootmgr waits after the mapper (13.37).

**Test built: `T2S_PM.Image`** (sha256 `a62e834d61654b57e0e7057996ed56371a197b0e28ff43f2d070b8994f141422`, not run): adds a `PM n= pmcr= en= cyc= filt= vct=` line (PMCR, PMCNTENSET, PMCCNTR, PMCCFILTR, CNTVCT, read by the firmware handler; these are per-CPU registers, not per bootmgr context) next to the HB lines, the BT block and each periodic PG/X line. Reading: between two PM lines `cyc` should advance by about 100x the `vct` delta if the cycle counter runs at CPU frequency (e.g. 2-3 GHz vs 26 MHz). `cyc` constant, or `en` without bit 31, or `pmcr` without bit 0 means the cycle counter is not counting, and bootmgr's calibrated frequency would be 0.

### 13.39 IMG_0148 (`T2S_PM.Image`): PMCCNTR counts, zero-frequency theory is dead; where bootmgr goes after the mapper (2026-10-19) — seen + computed + disassembled
**Seen (IMG_0148):** `PM n=764/800/900/1000`: `pmcr=41453011`, `en=80000000`, `filt=8000000` in every line; `cyc` = 0x13876EF09 / 0x14EA2F4E9 / 0x18BA22BCC / 0x1C9440051; `vct` = 0x390481714 / 0x390D2879D / 0x3924F637D / 0x393D036B8. `PG` lines identical to 13.37 (`va=8E90D8, 8EE607, 8FD065, 90BD40`, `cnt=25C10`). Nothing after `PG n=1000` in the photo (photo timing not recorded).
**Computed:** delta cyc / delta vct = 371.4M/9.07M, 1.023G/24.96M, 1.034G/25.22M = ratio about 41, i.e. about 1.066 GHz if CNTVCT is 26 MHz. Consistent across all three intervals. So PMCCNTR advances at CPU speed on the CPU that prints these lines, `pmcr.E` and `PMCNTENSET[31]` are set. bootmgr's PMCCNTR calibration (13.38) cannot give 0 on this core. **The "zero calibrated frequency" hypothesis is withdrawn.** Caveat: these registers are read by the firmware handler, not in bootmgr's context.
**Confirmed:** `bootaa64.efi` uploaded (3120648 bytes, sha256 `fae47d78...54e1`, ImageBase 0x10000000, SizeOfImage 0x341000) is the same bootmgr as 13.34 and matches the 0x341000-byte ConvertPages request.
**Disassembled (static):** the mapper's caller `0x2A20B8` walks a list of region descriptors calling the mapper `0x1F42F0` per region (RVA 0x2A2354), then maps special areas, writes a self-map entry into the root (`[root+0xF68]`), then calls `0x1F1208` (translation level count from TCR), switches to **context 1** via `0x2A26B0(1)` and calls `0x1F1208` again; mismatch takes an error path. So the step after the mapper is bootmgr switching to its own second context (its TTBR/TCR/VBAR). That is the first point where it leaves the firmware's tables and vectors. Not yet observed what happens there; the firmware tick handler goes silent at about the same time.
**Open (ranked):** (1) fault/hang right after the switch to context 1 (bootmgr's tables do not map something it touches: FB, stack, firmware window, launcher cave), invisible because its VBAR vectors are bootmgr's; (2) a long wait later in init that never ends for another reason. Not decided.
**Next:** (a) read bootmgr's context-1 fields (VBAR, TTBR0) from the context struct and patch its vector entries (via T2sLaunch, after relocation) to a stub printing ESR/ELR/FAR on the FB; (b) alternatively poll: a launcher-controlled spot that prints on every context switch (hook RVA 0x2A1EA8). Needs T2sLaunch source (not in archive).

### 13.40 In-place CNTFRQ patch: bootmgr reaches the recovery page; the "system exception" is bootmgr's reset request returning (2026-10-19) — seen + disassembled
**Change tested:** `\EFI\BOOT\BOOTAA64.EFI` = `bootreal_cntfrq.efi` (sha256 `2913e024...f1479`): the two `mrs xN,cntfrq_el0` (RVA 0x1BC18C, 0x1D1CB8) replaced by `ldr wN,[lit]` with the literal 26000000 in padding at RVA 0x1D1CB4. No T2sLaunch, no cave, no hooks. Image `win_cntfrq.img`, payload `T2S_PM.Image`.
**Seen:** Windows recovery page appears (status text not yet read); PM/X lines keep printing, so firmware ticks keep running (n=11400 about 114 s), `pc` in B806D258..F334 at constant sp B89FF4A0 (firmware wait loop). About 1 minute after the recovery page: EDK2 exception handler prints `Synchronous Exception at 0x...99B188914`, `ESR EC 0x3C IL 1 ISS 0xF000` (= `BRK #0xF000`), stack dump; the console then scrolls on with PM lines. **The stall was therefore caused by the launcher (cave not mapped in bootmgr's tables, or its hooks), not by CNTFRQ or PMU.** Not isolated which of the two launcher parts.
**Image checked (from your listings):** BCD stock (bootmgr {9dea862c} timeout 30 s, one entry "Windows Setup" {7619dcc9}: ramdisk `[boot]\sources\boot.wim`, sdi `\boot\boot.sdi`, `\windows\system32\boot\winload.efi`, `\windows`, winpe); `boot.sdi` (3170304) and `sources\boot.wim` (630231583) present; WIM is ARM64, Windows 11 build 10.0.26100.9444, 2 images, winload.efi in both. The files are consistent, so the recovery page cause is unknown.
**The exception:** PC 0x99B188914 = bootmgr RVA 0x44914 = a `brk #0xf000` placed after a call that bootmgr treats as noreturn (the compiler's unreachable trap). The calls before it (`0x57BA0`/`0x57C48`) end in RVA 0x58940, which calls `EFI_RUNTIME_SERVICES.ResetSystem` (`[table+0x68]`, w0 = reset type, x1..x3 = 0) and expects it not to return. The surrounding code compares `GetTime` deltas with 0x1E and 0x3C seconds. So: after about 60 s on the recovery page bootmgr asks the firmware to reset, our `ResetSystem` returns, bootmgr falls into the trap. T2sPkg uses `ArmPsciResetSystemLib` (HVC); this evidently does not reset the phone (not probed: TODO "PSCI SYSTEM_RESET not probed"). Linux resets via the PMU (`pmu_system_controller@15860000`, reboot node in DTS v29), not PSCI.
**Open:** (1) why the recovery page appears (read `Status: 0xc...` and `File:` from it; use T2S_RD4.Image so it is not overwritten); (2) make `ResetSystem` work (probe PSCI_FEATURES 0x84000009; else a T2s ResetSystemLib writing the PMU reboot register used by the Linux reboot node).

### 13.50 What the S9+ port (exynos9810-woa-main) does differently (2026-10-19) — read from its source
- **Same CNTFRQ_EL0 = 0 on S9, and winload runs fine there.** Mu's MuCntfrqKep does not patch winload's own `mrs cntfrq_el0` reads at all; it hooks winload's transfer-to-kernel (offsets 0x400..0xC60 from winload text, branch + `mov` pattern) with a shellcode that patches ntoskrnl's reads later. So the winload logo stall on S21 is not explained by CNTFRQ (consistent with 13.49).
- **Reset:** `Star2LteResetSystemLib`: PSCI first, then PMU SWRESET (S9: PMU +0x400 = 1; S21 equivalent from DTS reboot node: +0x3C00 bit 1). It maps the PMU range as a runtime MMIO region through the GCD (EFI_MEMORY_UC|RUNTIME) and converts the pointer on SetVirtualAddressMap. Needed on S21 once Windows (not bootmgr) calls ResetSystem after ExitBootServices. T2S_RESET.Image uses the plain boot-time version only.
- **BCD for the real OS entry:** `path \Windows\System32\winload.efi`, testsigning on, nointegritychecks off, numproc 4, vsmlaunchtype off, hypervisorlaunchtype off, detecthal on, bootstatuspolicy IgnoreAllFailures, isolated context OFF (0x16000060), boot-manager timeout 0 (0x25000004). Our WinPE ramdisk BCD has none of these (worth adding hypervisorlaunchtype off / isolatedcontext off / detecthal on to the {7619dcc9} loader entry).
- **GTDT:** left with the all-ones counter bases (register timer only, "Mu allow-Windows-boot" path); an MMIO counter-frame variant exists behind STAR2LTE_GTDT_MMIO_COUNTER (default 0).
- **Debug channel that survives hangs:** a "PRAM" ring in Samsung's ramoops region (S9: 0xFED14000, written by firmware and a kernel cave, read after reset from TWRP/pstore). **S21 has `ramoops@8f000000` (256 KiB, nomap) in facts.txt**: the firmware could log breadcrumbs there and Linux could read them after a reset, independent of the panel and of winload. Not built.
- **Lessons recorded in their source:** reserving/carving RAM (EfiReservedMemoryType) "regressed the boot: winload" (ext46/47); the EFI timer event dies at ExitBootServices; a boot-attempt counter sends the phone back to recovery after 3 failed boots.
- **Different from us:** S9 boots a real Windows 11 22H2/23H2 volume (builds 22621/22631) from UFS with its own UFS driver; we boot a WinPE ramdisk of build 26100 (24H2). Build and boot medium are the two biggest differences, not CNTFRQ.

### 13.51 FIX: in-memory CNTFRQ patch of the loaded kernel at ExitBootServices -> Windows Setup boots (2026-10-19) — seen (photo) + built
*Seen:* with `T2S_EBS.Image` (sha256 ac7acab101e4eeca0a751121f9ba39bb6563312413caf78c24915851c2fa2e30) kexec'd with the same WinPE image as before (recipe in 13.49), the phone no longer stops at the Windows logo. It reaches **Windows 11 Setup (build 26100.ge_release)** and shows the page *"Install driver to show hardware - A media driver your computer needs is missing"* (empty driver list). The EBS status squares were not read from a photo, so the patched-site count is unknown.
*What changed (only functional change vs the stalled image):* `T2sTimerDxe` now hooks `gBS->ExitBootServices`. Before forwarding the call it (1) draws status squares on the panel (row0: EBS reached / map ok / native PE found / sites patched; row1: one white square per patched site; row2: one per native image) and (2) walks the memory map (EfiLoaderCode..EfiBootServicesData), finds loaded PE images with Subsystem=NATIVE (ntoskrnl, hal, boot drivers), and rewrites every `mrs xN, cntfrq_el0` (mask 0xFFFFFFE0 == 0xD53BE000, Rt!=31) in their executable sections to `b cave`. Each site gets its own 12-byte cave in the zero tail of the .text page: `movz xN,#0x18c,lsl16; movk xN,#0xba80; b site+4` (26 MHz, no LR clobber). Caches flushed per word; RO cleared via MemoryAttribute protocol only if GetMemoryAttributes shows RO. Uses a static 128 KiB buffer for GetMemoryMap so the map key is not invalidated.
*Cause (inferred, now strongly supported):* the stall was **ntoskrnl/hal running with CNTFRQ_EL0 = 0**, not winload and not the ramdisk. winload had already finished; the log ending at the same `n` every run is the DXE tick stopping at ExitBootServices (verified: edk2 `CoreExitBootServices` calls `gTimer->SetTimerPeriod(gTimer,0)`; our `ExitBootServicesEvent` also disables the timer). This is exactly what the S9+ port does (13.50): it never patches winload, it patches ntoskrnl in DRAM at the final handoff. Earlier on-disk patches of winload (13.49) were therefore irrelevant. Still unproven which individual patched image mattered (kernel vs hal).
*Not needed so far:* the S9 BCD options (hypervisorlaunchtype/isolated context/detecthal/numproc/bootstatuspolicy/timeout 0), moving to 22621/22631, and ramoops breadcrumbs. The image still boots 26100 WinPE with the 13.49 BCD (nointegritychecks on) and the winload patched in 13.49 (presumably win_wlcf2.img; confirm).
*Build:* T2sPkg from `t2s_src_ebs.zip` (= t2s_src_reset.zip + EBS hook), edk2 master shallow clone `867a09a` (2026-10-19), clang 18 CLANGDWARF RELEASE, 0 errors. Environment notes: this sandbox could not apt-install acpica-tools/flex (Ubuntu mirrors unreachable), so flex 2.6.4 and iasl were built from source (GitHub release tarball + acpica git); the DSDT is now compiled from Dsdt.asl with a real iasl (the T2S_RESET stand-in caveat is gone). Submodules needed: BaseTools brotli, MdeModulePkg brotli, libtl, libfdt, mipisyst (+ empty SecurityPkg/DeviceSecurity/SpdmLib/libspdm/include). Use `git submodule update --init --depth 1 <paths>` (plain `-j8` flag errored). Source still lacks the PM/PG/X sampler patches.
*Includes:* `T2S_RESET.Image` logic (T2sResetSystemLib, PMU 0x15860000+0x3C00) is in the source and in this image, still untested for the actual reset path.
*Next blocker:* WinPE Setup sees no storage: "media driver missing" = no UFS/disk driver for the Exynos 2100 UFS host in WinPE (the S9 port ships drivers/Exynos9810Ufs as a reference, and its HSI2C/touch drivers). Also check input (touch/USB), ACPI (`AcpiPlatform start failed: EFI_LOAD_ERROR` still open) and whether the 4 CNTFRQ-using timers (hal) now give correct time.

## 14. Switching between Android and Linux from the phone (2026-10-20)

**Status (user-reported, command outputs not recorded here):** the phone can now switch Android -> Linux and Linux -> Android with no PC and no TWRP. Both directions overwrite the `boot` partition with a prepared image, verify it, then reboot. The PC (download mode + `go.sh`) remains the recovery path.

**This is the one deliberate exception to "never write raw to Android UFS partitions".** It applies only to the `boot` partition and only through these scripts.

### 14.1 Components

| Direction | Piece | Location |
|---|---|---|
| Linux -> Android | Root script | `/usr/local/bin/s21-to-android` (root:root, 755) |
| | Image (root-owned so `alarm` cannot swap it after the checksum) | `/usr/local/lib/s21/boot-stock.img` (the Magisk-patched Android boot image) |
| | Launcher | `/usr/share/applications/s21-to-android.desktop`, name "Boot Android", `Terminal=true`, `Exec=sudo -n /usr/local/bin/s21-to-android` |
| | Sudo rule | `/etc/sudoers.d/s21-to-android`: `alarm ALL=(root) NOPASSWD: /usr/local/bin/s21-to-android` |
| Android -> Linux | Magisk module `s21-to-linux` | `/data/adb/modules/s21-to-linux/{module.prop,action.sh}`; needs Magisk 27+ for the action button |
| | Image | `/data/adb/s21/boot-mainline39bt.img` |
| | Trigger | Magisk app -> Modules -> action (play) icon, **tap twice within 20 s** (first tap only arms, using a timestamp in `/data/adb/s21/armed`) |

`/home/alarm/boot-stock.img` is an unused older copy (the script reads the `/usr/local/lib/s21/` one); the user chose to leave it.

### 14.2 Guards (both scripts)

1. Must run as root; `SHA` must be a full 64-character SHA256 or the script refuses.
2. Image exists, and the partition node resolves (`/dev/disk/by-partlabel/boot` on Linux, `/dev/block/by-name/boot` on Android).
3. `sha256sum -c` of the image against the embedded `SHA`.
4. Image size must equal the partition size exactly (expected **67108864**); otherwise it refuses.
5. `dd conv=fsync`, `sync`, drop caches (Android side aborts before writing if `/proc/sys/vm/drop_caches` is not writable, because the verify would be meaningless), then `cmp` image vs partition.
6. It reboots **only** if the verify passes. On a failed verify it does not reboot and says to reflash from the PC (the Linux window stays open 10 minutes).

Differences: Linux side has no typed confirmation, only a 5 s countdown (close the window to cancel) and ignores HUP/INT/TERM once the write starts. The Android side has no stdin, so it uses the two-tap arm instead.

### 14.3 Facts that matter

- **`boot-stock.img` is the Magisk-patched Android boot image** (stated by the user), so root survives the Linux -> Android swap. It is **not** a pristine stock image, and no pristine one is saved. If wanted, extract `boot.img` from the Samsung firmware AP tar for the exact build.
- `boot-mainline39bt.img` is the build with the USB host-mode experiment (`dr_mode = "host"`), so `usb0` is absent; use Wi-Fi SSH (see section 9/12 and `step39.sh`).
- To put a newer Linux image on the button: copy it to `/data/adb/s21/` and change `SHA=` in `/data/adb/modules/s21-to-linux/action.sh`. For a new Android image: copy to `/usr/local/lib/s21/` as root and change `SHA=` in `/usr/local/bin/s21-to-android`. The image must be exactly the partition size. A stale hash makes the script refuse, which is intended.
- **A Linux image that does not boot strands the phone on the PC path**: from then on only download mode + `go.sh` (or the Magisk image from the PC) gets back to Android. Boot-test new builds the usual way before copying them into the module.

### 14.4 Lessons from setting it up

- The module files must be created on the **PC** and pushed with `adb push`; pasting the heredocs into the phone's root shell failed harmlessly (read-only `/`, nothing written).
- `sed` that inserts `SHA=` must use the computed hash (`HASH=$(sha256sum ...)`), not a placeholder, or the 64-character check fails.
- Passwordless sudo: sudo uses the **last** matching rule, so a `NOPASSWD` line in `/etc/sudoers.d/` can be overridden by a later `%wheel ALL=(ALL) ALL`; the rule may need to sit at the very end of `/etc/sudoers`. `sudo -n` in the launcher makes a wrong rule fail instead of prompting. The user reports it now works without a password (which of the fixes applied was not recorded).

### 14.5 Not verified / open

- **[?]** The Android-side check output (`ro.product.device`, `ro.product.model`, `by-name/boot` size) was never pasted into the session, so the `boot` label and 67108864 size are assumed (the script enforces the size). The Android root prompt showed `r0s`, which I would expect to be another model's codename (this device is `t2s` / `SM-G996B`); not explained. The swap is reported working, which suggests the images match, but nothing was checked directly.
- **[?]** Recovery from a power loss mid-write is assumed to be download mode + `go.sh`; not tested.
- **[?]** Whether the Magisk action button works on every Magisk version in use (needs 27+): the user reported the whole flow working, version not recorded.

## 15. Native display / DECON → DSIM → panel investigation (2026-10-23)

**Status: investigation established the support gap; native scanout is not implemented or tested.** Keep `simpledrm` as the working/recovery scanout path. Do not enable drivers or add compatible strings on the assumption that older Exynos support is interchangeable with Exynos 2100.

### 15.1 Confirmed working baseline and configuration

- The existing Linux desktop can use Mali-G78/Panfrost for rendering and present through `simpledrm`; this is already a useful working setup and must be preserved.
- Current `linux/.config`: `CONFIG_DRM_SIMPLEDRM=y`, `CONFIG_SOC_EXYNOS2100=y`; `CONFIG_DRM_EXYNOS`, `CONFIG_DRM_SAMSUNG_DSIM`, and `CONFIG_PHY_EXYNOS_MIPI_VIDEO` are unset.
- Searches in the active Linux driver and DT trees found no Exynos 2100 DECON/DSIM compatible support for the vendor compatibles `samsung,exynos9-decon` / `samsung,exynos9-dsim`, nor a matching `samsung,mipi-phy-m4m4-top` driver.
- The existing `phy-exynos-mipi-video` driver matches older S5PV210/Exynos5420/5433/7870 variants, not the S21+ display PHY. Its presence/config option is not evidence it can drive this PHY.

### 15.2 Vendor hardware description and panel facts

- Vendor `kernel/arch/arm64/boot/dts/exynos/exynos2100.dts` defines `decon_0@0x19F00000`, compatible `samsung,exynos9-decon`, with five separate register regions: `0x19f00000`, `0x19f10000`, `0x19f20000`, `0x19f30000`, and `0x19f70000`. Vendor DECON code has explicit Exynos 2100 resource handling; do not collapse these into one assumed contiguous mapping.
- The same DTS defines display PHY `dphy_m4m4_dsim0@0x15860000`, compatible `samsung,mipi-phy-m4m4-top`, `samsung,pmu-syscon`, `isolation`, `owner`, and `#phy-cells=<1>`. DSIM at `0x19EC0000` is compatible `samsung,exynos9-dsim`, has four register regions (`0x19ec0000`, `0x19ee0100`, `0x19ee0000`, `0x189e0000`), clock name `aclk`, and `phys`/`phy-names = "dsim_dphy"` referencing that display PHY. This is distinct from the camera CSI PHYs in the same DTS.
- Vendor DSIM obtains the generic PHY with `devm_phy_get(dev, "dsim_dphy")` and powers it on; it also consumes panel-derived HS-clock and PHY PMSK data. The DTS connection is established, but the PHY provider implementation and its exact integration with Linux still need review.
- The T2s overlay identifies panel `s6e3fab_unbound2_a3_s0`, 1080×2400, four DSI data lanes, DSC enabled with two slices, slice width 540 and slice height 120. Its `timing,h-porch` is `<2 2 2>`, `timing,v-porch` is `<15 8 1>`, default `timing,dsi-hs-clk` is `0x552` (1362 in the DT's numeric units), `timing,dsi-escape-clk` is `0x14`, and default `timing,pmsk` begins `<2 0x69 0 0xc4ec ...>` with additional dither fields. Dynamic MIPI profiles are referenced by `dynamic_mipi_tbl`; the code matches the default HS clock to a profile and reads that profile's PMSK values.
- The vendor panel framework, mode selection, panel initialization commands, DSC/PPS setup, and mode-switch behavior are vendor-specific. The DT timing values alone do not constitute a working panel driver.

### 15.3 Conclusion / next engineering step

This is a **driver-porting and integration task**, not a config-only fix. The missing path includes Exynos 2100 DECON, DSIM, the `mipi-phy-m4m4-top` display PHY, and the S6E3FAB panel setup including DSC. The amount of reusable code is not yet quantified, so no credible time estimate or claim of likely success is recorded.

**Next step (keep it focused; no more broad diagnostic batches):** inspect the vendor implementation and initialization path for the exact display PHY (`samsung,mipi-phy-m4m4-top`) and the DSIM calibration/PHY programming it depends on; compare those interfaces with the active Linux PHY/DSI APIs. From that, make a concrete go/no-go and minimal port plan before editing or building. Preserve all existing worktree changes and untracked files. Do not touch `go.sh`, do not write raw UFS partitions, and do not perform guessed MMIO writes.

### 11.43 Native DRM/KMS scanout and Firefox Panfrost confirmation (2026-10-23)

**Milestone confirmed by live kernel state and user observation [B]:**

- `/sys/kernel/debug/dri/2/state` shows `plane-0` attached to `crtc-0`, framebuffer `fb=40` allocated by `gnome-shell`, format `XR24 little-endian`, size `1080x2400`, pitch `4352`, and DMA address `0xfa000000`.
- `crtc-0` reports `enable=1`, `active=1`, mode `1080x2400` at 60 Hz, and connector `DSI-1` attached to that CRTC. This is direct evidence that the custom Exynos2100 scanout DRM device is actively scanning out GNOME Shell's framebuffer, not merely registering a DRM card.
- The user explicitly confirmed: **“distortion gone and touch works now.”** The user also reports the display is very smooth compared with simpledrm.
- Firefox `about:support` screenshot (2026-10-23) reports **WebRender**, `EGL_VENDOR: Mesa Project`, `EGL_VERSION: 1.5`, **`WebGL 1 Driver Renderer: Mesa -- Mali-G78 MC14 (Panfrost)`**, and **OpenGL ES 3.1 Mesa 26.2.4**. This is strong application-level evidence that Firefox's WebGL renderer is using Panfrost hardware rather than llvmpipe.
- This updates the earlier 11.40 conclusion: native scanout was then unverified, but the later live DRM state supersedes that historical assessment. Keep the earlier vendor-source analysis as history, not current status.

**Known-good scanout values to preserve:**

- Mode: `1080x2400@60`
- Pixel format: `XR24` / XRGB8888
- Pitch: `4352` bytes
- DMA framebuffer address: `0xfa000000`
- DRM connector: `DSI-1`; CRTC enabled and active
- Framebuffer owner: `gnome-shell`

**Stability rule:** preserve the current working kernel image and matching source/DTB. Do not change the 4352-byte pitch, DECON/DPP registers, timing, or IRQ mapping speculatively. Keep `simpledrm` available as the recovery path, and preserve Mali-G78 Panfrost and PCIe Wi-Fi. The earlier `/dev/mem` slot-1 test's reservation overlap warning in 11.41 remains valid for that old test setup; do not repeat those writes. No new `/dev/mem` test is needed to validate the now-working DRM scanout.

**Scope of the GPU claim:** Firefox's reported Panfrost renderer supports hardware-accelerated WebGL in Firefox. It does not alone prove that every application or GNOME Shell's own rendering is hardware accelerated. The working display scanout and Firefox GPU rendering are now separate, positively evidenced milestones.


### Audio continuation — Calliope init stall and output-device label (2026-10-24)

This is the newest hand-off from the audio continuation. It adds a firmware-side lead to the previous RDMA/PCM investigation; it does **not** establish working speaker playback.

**Output-device UI [B]:** the Linux desktop output list reports **“Built-in Audio Stereo.”** This confirms that the sound card/profile has been exposed to the userspace audio stack (ALSA/PipeWire). It does **not** prove that Calliope firmware is executing correctly, that RDMA periods are advancing, that both CS35L41 amplifiers are enabled, or that sound is audible. Treat the UI label as enumeration only.

**Firmware investigation so far [B / source-derived observations in the continuation]:**

- The firmware path uses signed `calliope_sram.bin` via imgloader and calls `abox_core_power(1)`. A previous `Calliope is ready to sing (version:\x00\x00\x00\x00)` line was initially interpreted as a successful handshake, but that interpretation is not reliable by itself: the code can take a timer-preset “wake from WFI” shortcut and call `abox_boot_done()` using a cached version of zero. A log line alone therefore must not be treated as proof of a fresh DSP boot.
- A later SRAM/DRAM inspection was reported to show non-zero data beyond the DRAM image, an `init` marker at `0x30000`, and core 0 repeatedly sampled at PC `0x8001a148`. These observations were interpreted as evidence that the core had executed firmware init code, but they do not prove that init completed or that the DSP IPC handshake succeeded.
- The disassembly interpretation in the latest continuation says the code near `0x8001a148` accesses the fixed virtual address `0xe08ff100`, reads the two words there, and compares them against ASCII `BUFF` (`0x46465542`) and `SLOG` (`0x474f4c53`) before initializing a log-buffer header if they do not match. The register sample was reported to show `r0 = 0xe08ff100` and `r1 = "BUFF"`.
- **Current hypothesis [I, unconfirmed]:** the core may be stalled on an access to `0xe08ff100` / `0xe08ff104` because the firmware's address translation or backing shared/log memory is not mapped or responsive as expected. This remains a hypothesis until the actual instruction sequence, fault/vector state, page tables and vendor memory layout are checked. Do not call this a confirmed bus hang or claim the address is SRAM based on the address alone.
- The fact that the DRAM firmware executes at `0x80000000` establishes that at least that firmware mapping works. It does not establish that `0xe08ff100` is correctly mapped. The target DTS may omit a vendor ABOX memory/log/bootargs property, but that is only a lead—not yet a proven DTS defect.

**Important playback evidence remains unchanged:** the recorded stream configured 48 kHz, S16_LE, stereo, reported `bclk=1536000`, configured RDMA0 (`Total=96000`, `PrdSz=6000`, four periods), enabled ASRC0 and called `abox_rdma_trigger(1)`. It was stopped around 568 ms later, followed by close/suspend/standby timeouts. No period-progress proof or audible-output test was recorded. The CS35L41 `Enable(1) failed: -110` messages were absent from that particular filtered capture, which is not proof that both amps enabled.

**Next step — read-only PC inspection only (do not edit or rebuild yet):**

```sh
cd ~/s21

# Compare the vendor ABOX node against the active target DTS; resolve the
# correct vendor DTS file/path first if the paths below differ in this checkout.
f=kernel/arch/arm64/boot/dts/exynos/exynos2100.dts
n=$(grep -n 'abox: abox@18c50000' "$f" | head -1 | cut -d: -f1)
[ -n "$n" ] && sed -n "${n},$((n+60))p" "$f"
echo '=== target ABOX node'
sed -n '1806,1843p' linux/arch/arm64/boot/dts/exynos/exynos2100-t2s-firstlight-v32.dts

# Locate aligned 32-bit constants in both firmware images, including E08F addresses.
python3 -c 'import struct; names=("fw/calliope_sram.bin","fw/calliope_dram.bin"); exec("for name in names:\n try: d=open(name,\"rb\").read()\n except OSError as e: print(name,e); continue\n hits=[(i,struct.unpack_from(\"<I\",d,i)[0]) for i in range(0,len(d)-3,4) if struct.unpack_from(\"<I\",d,i)[0] >> 16 == 0xe08f]\n print(name,\"size=\",len(d),\"e08f_hits=\",[(hex(i),hex(v)) for i,v in hits[:40]])")'

# Find vendor references to bootargs/log/shared-memory setup and the firmware loader.
grep -rnEi 'bootargs|log.?buffer|slog|buff|shared.?mem|calliope_sram|imgloader' \
  linux/sound/soc/samsung/abox kernel/sound/soc/samsung/abox \
  kernel/arch/arm64/boot/dts/exynos 2>/dev/null | head -160
```

Review the complete disassembly in both ARM and Thumb modes, not just the single PC value, and check the current target/vendor DTS memory regions and any firmware-specific bootargs/shared-log setup. If the ABOX node path or target DTS filename has changed, locate the current node first rather than blindly using the example line numbers above.

**Decision/safety rules:**

1. Do not add a guessed `reserved-memory` region or ABOX property. Establish the vendor mapping and expected size/address first.
2. Do not write PMU registers or perform `/dev/mem` probes. Preserve the currently bootable image and known-good display/Wi-Fi setup.
3. After source/DTS evidence is reviewed, capture a fresh-boot ABOX log from before the first `abox_enable`, plus the firmware-loader/power/enable/IPC lines. Distinguish a real boot-done message from the cached timer-preset shortcut.
4. Once firmware startup is understood, return to the PCM/RDMA source paths (`close timeout`, trigger callbacks and the precise `-EIO` return) and capture the actual `aplay` stderr/exit code. Only then decide whether the immediate failure is firmware startup, PCM pointer/period progress, teardown, or another layer.
5. **Success criteria:** firmware startup/IPC is evidenced; RDMA pointer/period progress occurs for the full requested duration; both amp enable paths succeed; and a real audible playback test passes. “Built-in Audio Stereo” alone meets none of those end-to-end criteria.

## 16. GNOME desktop integration: UPower battery and Bluetooth panel (2026-10-24)

Legend as before: **[B]** measured on the phone, **[I]** inferred, **[?]** unknown / untested. Both fixes below are userspace only; no kernel, DTS or image change was made.

### 16.1 Battery in GNOME — FIXED (UPower unit sandbox), measured

**Symptom [B].** GNOME showed no battery. `upower -d` failed with `Could not activate remote peer 'org.freedesktop.UPower': startup job failed`; `systemctl status upower` showed `status=217/USER` and `start-limit-hit`.

**The hardware was already fine [B].** `/sys/class/power_supply` has `max170xx_battery` and `max77705-charger`. The gauge returned `capacity 37`, `Discharging`, `voltage_now 3749531`, `present 1`; the charger reads `Discharging` / `online 0` (phone unplugged). The dmesg lines `max77705-{rgb,charger,haptic}: Failed to locate of_node`, `max17042 ... IRQ index 0 not found` and `Failed to get IRQ` are still present. The gauge works anyway (no gauge interrupt, so no threshold alerts; not investigated). The charger/RGB/haptic nodes still have no DT node; charging control is not covered by this fix. **Charging works regardless (user-reported 2026-10-24): about 17 W over USB PD, still working after a reboot.** The 17 W figure is the user's reading, not measured in these notes (no `voltage_now`/current capture while plugged in). Since `max77705-charger` has no DT node and logs `Failed to locate of_node`, the charging itself is probably done by the charger hardware/bootloader state and not by a Linux driver **[I]**; Linux therefore may not report charger status or input current correctly. **That worry was wrong for status: measured while plugged in (2026-10-24 14:16), `max77705-charger` `status` = Charging, `online` = 1; `max170xx_battery` `status` = Charging, `current_now` = 2949062 (uA, about 2.95 A), `voltage_now` = 4032656 (uV, about 4.03 V); UPower `state: charging`, `energy-rate: 9.9003 W`.** So the gauge reports charging correctly and GNOME can show it. Battery-side power from the sysfs numbers is about 11.9 W (2.95 A x 4.03 V), UPower says 9.9 W (it may compute it differently; not checked), and the user's 17 W is the input side, so these are not contradictory but I have not verified how they relate.

**Cause [I, strongly supported].** The `upower` user exists (`getent passwd upower` = uid 954) and the unit has no `User=`, so it is not a missing user. Running `/usr/lib/upowerd -v` by hand works, so the daemon is fine; the failure is the stock unit's sandbox. It sets `PrivateUsers=yes` and `RestrictNamespaces=yes`, and 217/USER is what systemd reports when it cannot set up that user namespace. The existing drop-in `/etc/systemd/system/upower.service.d/nohard.conf` relaxed other sandbox options but not these. The kernel was built from `tinyconfig` and probably lacks namespace support (`CONFIG_USER_NS` etc.): **[?] not checked** against `.config`.

**Fix applied [B].** Appended to `/etc/systemd/system/upower.service.d/nohard.conf`:
```
PrivateUsers=no
RestrictNamespaces=no
SystemCallFilter=
```
then `systemctl daemon-reload; systemctl reset-failed upower; systemctl restart upower`. Result: unit `active (running)`; `upower -d` lists `battery_max170xx_battery`: present, rechargeable, discharging, energy 4.76 Wh, energy-full 12.5692 Wh, energy-full-design 15.0516 Wh, voltage 3.745 V, charge-cycles 10, ~2.1 h to empty.

**Not isolated:** which of the three lines was needed (`PrivateUsers=no` is the main suspect; only the combination was tested). `RestrictNamespaces=` and `LimitMEMLOCK=0` were not examined separately.

**Not verified:** the battery indicator in GNOME Shell's top bar after the fix (the user's reported result was about Bluetooth); a reboot (the unit is `enabled`, so it should start at boot); the `upowerd -v` output showed `invalid bitmask entry` for the touchscreen/gpio-keys input devices, harmless so far. To check the namespace theory: `grep -E 'USER_NS|NAMESPACES' ~/s21/linux/.config`.

### 16.2 Bluetooth panel in GNOME Settings — "No Bluetooth Found" FIXED by running `gsd-rfkill`

**Symptom [B].** GNOME Settings showed no Bluetooth panel / "No Bluetooth Found", although `blueman` and `bluetoothctl` worked.

**What was ruled out [B].** `bluetooth.service` active; `org.bluez` on the system bus; `busctl --system tree org.bluez` shows `hci0` with paired devices; `Adapter1 Powered = true`; `rfkill list` shows `hci0` and `phy1` unblocked; `/dev/rfkill` is `crw-rw-r--+ root:rfkill` and readable by `alarm`. So BlueZ and the kernel side were fine.

**Cause [B].** `systemctl --user list-units 'org.gnome.SettingsDaemon*'` listed **0 units**: no gnome-settings-daemon service ever starts in this session. `org.gnome.SettingsDaemon.Rfkill.service` is `static` / inactive and refuses manual start ("may be requested by dependency only"). These units are normally pulled in by `gnome-session.target`, and there is no gnome-session here (same root as the missing `org.gnome.SessionManager`, see the 2026-10-23 update). GNOME Settings takes Bluetooth/airplane state from gsd-rfkill, so the panel was hidden. **[I]** that this is the mechanism; the working result below supports it.

**Gotchas hit [B].**
- `su - alarm` from a root SSH shell has no session bus: `busctl --user` and `systemctl --user` fail with "$DBUS_SESSION_BUS_ADDRESS and $XDG_RUNTIME_DIR not defined". Use `sudo -u alarm env XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus ...` (add `WAYLAND_DISPLAY=wayland-0` for GUI programs).
- `gnome-control-center` exits with "only supported under GNOME and Unity" unless `XDG_CURRENT_DESKTOP=GNOME` is set; the Settings panel must be opened in the GNOME session, not labwc.
- Running `/usr/lib/gsd-rfkill` without the session env prints `Cannot autolaunch D-Bus without X11 $DISPLAY`.

**Working test [B].** The daemon binary is `/usr/lib/gsd-rfkill` (not under `/usr/lib/gnome-settings-daemon/`). Started by hand with the session environment, the Bluetooth panel appeared. A foreground debug run (`G_MESSAGES_DEBUG=all`) shows it opens the rfkill device, adds the Bluetooth (id 1) and WLAN (id 2) switches and follows the soft-block change when `bluetoothctl power off/on` is used. The warning `Unable to register client: ... The name is not activatable` (no `org.gnome.SessionManager`) is harmless; the daemon runs without it. The user reported "works" after that run.

**Panel on/off state.** After the first manual start the panel showed Bluetooth but its toggle said off while BlueZ reported `Powered: true`. That was before the debug run; the user's last report is "works". **[?]** I did not see a confirmation of the final panel state (toggle on) in the output, and I withdrew an earlier statement that the D-Bus name was missing, because that check ran while the daemon was not running.

**Persistence: NOT confirmed.** A hand-started `gsd-rfkill` dies with the terminal and does not survive logout or reboot. Two things were created, neither verified to work:
1. `/home/alarm/.config/autostart/gsd-rfkill.desktop` (created by the user; **[?]** whether GNOME Shell honours autostart without gnome-session is unknown). Remove it if the service below is used, to avoid two copies: `rm -f ~/.config/autostart/gsd-rfkill.desktop`.
2. Proposed user unit `~alarm/.config/systemd/user/gsd-rfkill.service` (`ExecStart=/usr/lib/gsd-rfkill`, `Restart=on-failure`, `RestartSec=3`, `WantedBy=default.target`), enabled with `systemctl --user enable --now gsd-rfkill.service`. **Whether the user ran this was not shown.** After a reboot check `pgrep -a gsd-rfkill` and `systemctl --user status gsd-rfkill`.

**Do not** start or restructure `gnome-session` just for this (the earlier rule stands). Other gsd daemons (power, media-keys, etc.) are also not running for the same reason; if other GNOME features are missing, the same pattern (a small user unit per daemon) is the lightweight route, untested. A stub `org.gnome.SessionManager` service was considered and not needed for rfkill.

### 16.3 Open items
- Reboot test of both fixes (UPower unit; `gsd-rfkill` user service); confirm GNOME top-bar battery and the Bluetooth panel toggle.
- Confirm the namespace-support theory in `.config`; if confirmed, either add `CONFIG_USER_NS` etc. in a fragment (and add the fragment to the step script's merge list) or keep the drop-in.
- Charger/RGB/haptic/gauge-IRQ DT nodes for the MAX77705 (needs vendor source, separate project). Battery percentage is readable now. Charging itself works (about 17 W PD, user-reported, survives reboot); Verified 2026-10-24: sysfs and UPower both show charging when plugged in (numbers in 16.1). Still untested: the PD negotiated voltage/current (input side). Suggested read-only check while plugged in: `cat /sys/class/power_supply/max77705-charger/{status,online}; cat /sys/class/power_supply/max170xx_battery/{status,current_now,voltage_now}; upower -d | grep -E 'state|energy-rate'`.

## 17. Minecraft on the Mali-G78 (2026-10-24)

**Evidence [B, user-pasted game log].** Minecraft's own log reports: `[EARLYDISPLAY/]: GL info: Mali-G78 MC14 (Panfrost) GL version 3.3 (Core Profile) Mesa 26.2.4`, then `TextureAtlas: Created: 1024x512x0 minecraft:textures/atlas/blocks.png-atlas` on the render thread. So the game created an OpenGL 3.3 core context on Panfrost, not llvmpipe, and got to texture loading. The `EARLYDISPLAY` tag suggests a Forge/NeoForge-style loader **[I]**; the launcher, Minecraft version and Java version were not recorded.

**Date caveat.** The log lines are timestamped **18 Oct 2026 00:01**, i.e. before the native DRM/KMS scanout of 2026-10-23 (11.43). That run was therefore on the earlier display path (simpledrm scanout, probably the labwc session, 11.35), not the current native-scanout GNOME session. The user states Minecraft works in GNOME on the native DRM render path; **a log from that session has not been captured**, so treat that part as user-reported.

**GL 3.3 [I].** Panfrost here defaults to GL 3.1 and reaches 3.3 only with `PAN_MESA_DEBUG=gl3` (11.34), so that flag was presumably set; not confirmed. Which 3.3 features are missing/experimental is still unknown.

**Not recorded:** frame rate, input method, CPU clocks used (boot defaults are A55 1066 / A78 1040 / X1 1040 MHz, section 10), temperatures during play, whether `drm-driver: panfrost` shows in the game's `/proc/<pid>/fdinfo` in the current session.

## 18. Mainline kernel v87: kexec reliability backported from `boot-mainline40kx.img` (2026-11-27)

**Trigger [B].** User-pasted shutdown/kexec dmesg from the v86 kernel showed the exact failure class already seen before: `systemd` D-Bus/udev debug spam, `exynos5-hsi2c 105d0000.i2c: tx timeout`, `slsi_ts 2-0048 ... I2C retry 3, ret:-110`, then `kexec_core: Starting new kernel` followed by `CPU1..CPU7: PSCI CPU_OFF returned; parking instead of BUG()` and `Bye!`. v86 had removed `maxcpus=1` to avoid v85's one-CPU console flood; that re-exposed the stock-EL2 PSCI `CPU_OFF` return path on every secondary CPU during `machine_shutdown()`.

**Reference [B].** `boot-mainline40kx.img` kexecs reliably; user reports its only problem is that it is slow to boot. Its extracted DTB has `maxcpus=1` in `bootargs` and two no-map carve-outs that the newer DTS no longer had:

```
rsv@880000000 { reg = <0x8 0x80000000 0x0 0xd800000>; no-map; };
rsv@890000000 { reg = <0x8 0x90000000 0x0 0xa000000>; no-map; };
```

The second range is the same region the WinPE/UEFI payload is loaded into with `kexec --mem-min=0x880000000`, so reclaiming it for Linux risks payload/initrd corruption.

**Fix built [B, build only; NOT flashed/boot-tested yet].** Created `step46.sh` (v87 recipe; leaves `step45.sh`/v86 untouched), `exynos2100-t2s-firstlight-v87.dts`, and `t2s-kexec-safe.dtb`. v87 combines:

1. `maxcpus=1` from 40kx, so kexec does not offline CPUs 1-7 at all.
2. The two 40kx no-map carve-outs above. They are adjacent to the existing `abox_rmem` at `0x88d800000..0x890000000`, so together they reserve `0x880000000..0x89a000000` exactly as in 40kx.
3. Quiet bootargs to avoid v85's single-CPU flood: `console=tty0 loglevel=4`, no `ignore_loglevel`, no `systemd.log_level=debug`, no `systemd.log_target=kmsg`, no `systemd.show_status=1`. Keeps `clk_ignore_unused pd_ignore_unused abox_tplg.defer=1`, ALSA masks, `firmware_class.path`, and `log_buf_len=4M`.
4. v84's no-DRM/simplefb handoff remains, so this should not inherit 40kx's slow DRM/display startup. The v86 `cpu_die()` park patch is still in the Image as a dormant safety net (`PSCI CPU_OFF returned; parking instead of BUG()` string present), but with `maxcpus=1` it should not be reached by normal kexec.

**Build result [B].** `ENGINE` default (Docker) build via `./step46.sh` succeeded; host build failed only because root-owned kernel build files could not be overwritten (`arch/arm64/kernel/pi/.relocate.o.cmd: Permission denied`). Artifacts:

- `/home/tom/s21/boot-mainline87kexec.img` — sha256 `42ef9a1fd24b2827c85082c6c51893a5878a38889d832d850bc0353f1fdaf4fe`
- `/home/tom/s21/Image` — sha256 `3fde3486f46a6901b50c3783a8bffd6af66377118f6b11647c6820652aa22552`
- `/home/tom/s21/t2s-kexec-safe.dtb` — sha256 `f713709e171331f92bb5ac5b61e297fc388a6a55752fac9b41453c45cbdc0718`

`dtc -I dtb -O dts` on the final DTB confirms `maxcpus=1` and both carve-outs; `step46.sh` hard-fails if either is missing.

**Validation [B, user-reported 2026-11-27].** User is already running `boot-mainline87kexec.img` and reports it works perfectly. No `PSCI CPU_OFF returned` / systemd flood regression was reported. Treat the kexec-safe settings (`maxcpus=1` + two no-map carve-outs + quiet console) as validated on-device; keep `boot-mainline40kx.img` as fallback. If touch I2C timeouts become noisy, disable `t2s-haptics`/`t2s-gyro`/`t2s-bthid` fragments rather than changing the kexec settings.

## 19. Windows boot PROBE: counter read, not a dead hang (2026-11-27)

User-pasted probe:

```
PROBE pc=B805A004 lr=B805A160 sp=B89FF740 spsr=20400205
 x0=1646DF88D x1=F4240 x2=B805A0C4 x3=8EC86BB28
 @B8059FF0: 00000000 00000000 00000000 00000000
 D53BE040 D65F03C0 A9BE7BFD F9000BF3
 910003FD AA0103F3 9400000D F9403268
```

**Decode [I, from instruction encodings].** As in 13.32, this is the T2sTimerDxe context dump, not an exception dump: `pc` is the interrupted ELR; the words are the 12 words ending 4 bytes past the 16-byte-aligned ELR. Disassembly:

```
B805A000: mrs x0, cntvct_el0     ; D53BE040
B805A004: ret                   ; D65F03C0  <- ELR
B805A008: stp x29,x30,[sp,#-0x20]!
B805A00C: str x19,[sp,#0x10]
B805A010: mov x29,sp
B805A014: mov x19,x1
B805A018: bl  B805A04C
B805A01C: ldr x8,[x19,#0x60]
```

This is the same 4-stub counter/frequency region used by the winload CNTFRQ workaround: in `winwork/wimx/winload.efi` the sequence `isb; mrs x0,cntvct_el0; ret` sits at file offset `0x46a20`, followed by the CNTFRQ stub at `0x46a30`. In the patched copies (`wl1/winload_patched.efi`, `wl2/winload_patched.efi`) the CNTFRQ stub is `ldr w0,#0x608` with literal `0x018CBA80` = 26 MHz at file offset `0x608`; the unpatched copy still has `mrs x0,cntfrq_el0`. The user's dump has zeros where our copy has the leading `isb`, so the running build is not byte-identical to the workspace copy.

**Readings [I].**
- `spsr=0x20400205`: EL1h, A/I/F unmasked (D masked). The timer IRQ was taken right after an unmask, exactly like 13.32/13.33.
- `x0=0x1646DF88D` = 5,979,895,949 virtual-counter ticks; at 26 MHz that is about 230 s, i.e. the counter is advancing. This is not a frozen-time hang.
- `x1=0xF4240` = exactly 1,000,000. That is the interesting value: likely a 1e6-unit timeout/loop bound passed into the caller at `lr`.
- `lr=B805A160` is the call site of the counter stub; that is the code to inspect. `x2=B805A0C4` points into the same stub/function area; `x3=0x8EC86BB28` looks like a data/context pointer. `sp=B89FF740` is near the top of the firmware stack, normal.

**Conclusion [I].** Timer IRQs and the counter are alive; the CPU is sampling at the same instruction because it is in a tight poll loop, not because it is dead. The loop is waiting on something with a 1e6-unit bound and calling the virtual-counter stub each iteration. It is not yet possible to name the waited-for protocol/device: the `Loading driver at ...` line for that run was not pasted, so `pc` cannot be mapped to a PE RVA/function. Do not guess the RVA from the workspace copy because the stub layout differs.

**Needed to go further [?]:**
1. The `Loading driver at 0x... winload.efi` line from the same run, plus which patched winload binary was used.
2. A second probe/photo ~10 s later: if it repeats with a larger `x0` and the same `pc`, it is a poll loop; if it stops, IRQs were masked or the handler died.
3. If the probe can be rebuilt, dump 8 words at `lr` (`@B805A140`) and 8 words at `sp`, plus ESR/FAR if this is an exception path. That will identify the called function/protocol.
4. Check that the actual running winload has the CNTFRQ patch (`0x018CBA80` literal), not `mrs x0,cntfrq_el0`; a zero/unpatched frequency would mis-scale the 1e6 loop.

### 19.1 Follow-up data: heartbeat confirmed, USB port state (2026-11-27)

User-pasted the surrounding BDS log and three PROBEs. The first one is during `BdsWait`:

```
PROBE pc=B804700C lr=B81A8A20 sp=B89FF8A0 spsr=400205
 x0=B81A0B98 x1=0 x2=6C5E2932C0C431BB x3=44515FC33C8D294C
 @B8046FF0: ... D5184100 D65F03C0 D503207F D65F03C0 ...
```

Decoded: `B8047000: msr sp_el0,x0`, `B8047004: ret`, `B8047008: wfi`, `B804700C: ret` (ELR). That is the firmware idle loop during the 3-second boot-delay countdown; expected and harmless.

Then, immediately after `[Bds]Exit the waiting!`, two probes at the winload counter stub:

```
x0=3A93EA5F0  ->  x0=3ADE4D570    delta = 0x04A62F80 = 78,000,000 ticks
```

At 26 MHz that is exactly **3.0 s**, matching the 300-tick heartbeat. `pc`, `lr`, `sp`, `x1=0xF4240`, `x2`, `x3` are identical. This confirms: counter and timer IRQs are alive; the CPU is sampling the same tight poll loop every 3 s. It is not hung.

USBDIAG from the same run:

```
GSNPSID=33313130 GCTL=30C11004 GUSB2PHYCFG=00101500 GSTS=7E800001
xHCI CAP=01100020 HCSPARAMS1=02000240 USBCMD=00000000 USBSTS=00000001
PORTSC1=000002A0 PORTSC2=000002A0
PHY UTMI(+50)=00000030 HSP(+58)=31233333 PMU72c=00000001
UTMI!=0C, HSP=702b3537. Polling 60s, PLUG KEYBOARD/HUB NOW:
t=0.0s PORTSC1=000002A0 PORTSC2=000002A0
```

**Reading [I].** `USBCMD=0` and `USBSTS=1` mean the xHCI controller is halted/not started, so PORTSC is likely stale/reset-state rather than a live connection report. `PORTSC=0x2A0` has `CCS=0`, `PED=0`, `PR=1`, `PLS=0xA` (Compliance) on both ports: no device is connected/accepted. `UTMI=0x30` is the forced BVALID/VBUSVALID state from `init.c`; `HSP_TUNE=0x31233333` is the default, while the diagnostic expects `0x702b3537`. Section 12 already tried changing HSP_TUNE to `0x702b3537` and it did **not** fix Linux enumeration, so treat it as a lead, not a fix. Also note the BDS line `BootDiscoveryPolicyHandler - Failed to locate gEfiBootManagerPolicy ProtocolGuid. Driver connect will be skipped.` — UEFI may not have bound any USB host driver at all, independent of PHY state.

**Next:** get the `t=... PORTSC1/2` lines after plugging the device, and say exactly what was plugged (bare keyboard vs hub, cable/adapter). If PORTSC gains `CCS/PED`, the remaining issue is driver binding (the skipped driver connect); if it stays `0x2A0`, it is still PHY/VBUS/device-side.

**Clarification [B, user 2026-11-27]:** only a plain USB cable from the phone to a PC was attached. That is a **device/gadget** connection: the PC is the host and the phone is the USB device. The phone's own xHCI root ports therefore have nothing attached, so `PORTSC=0x2A0` with no `CCS/PED` is expected and the "PLUG KEYBOARD/HUB" poll can never succeed with that cable. Disable/shorten that 60 s poll unless a real OTG adapter + keyboard/hub is attached. This is the same host-vs-device gap as section 12; a plain PC cable does not exercise the phone's USB host path.

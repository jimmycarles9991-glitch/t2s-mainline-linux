# Troubleshooting

Common problems on the S21+ mainline port and what to do about them.

Current images: release **v126**, tree builds **v127** (`tools/build.sh`).
If something is broken, first check you are not running an old image from an
earlier post.

## Where to get logs

| Channel | How | What it is good for |
| --- | --- | --- |
| USB serial monitor | connect to the ACM serial port (`ttyGS0` on the phone, `/dev/ttyACM*` on the PC) | initramfs/boot problems, the same monitor as below |
| TCP monitor | `exec 3<>/dev/tcp/10.21.0.2/2323` then send commands | initramfs, before sshd exists |
| SSH | `ssh root@10.21.0.2` (root/root or alarm/alarm) | everything after the rootfs booted |
| pstore | `/sys/fs/pstore/console-ramoops-0` | a crash/reset from the previous boot (survives a warm reboot) |
| journal | `journalctl -b -1` | previous boot, if the filesystem survived |
| Android | `adb logcat`, `adb shell su -c dmesg` | problems while flashing / returning to Android |

Monitor commands (serial or TCP 2323): `l` boot setup + full kernel log,
`k` dmesg tail, `c PATH` print a file, `n` network interfaces, `h` help.
The monitor is unauthenticated but only reachable over the USB cable.

## Flashing and boot

**`fastboot` does not see the phone.**
Boot it into Download mode: power off, then hold Volume Down + Power and
confirm with Volume Up (on some units hold Volume Down + Volume Up while
plugging the USB cable). Use a data-capable cable and a USB-C-to-A port; try
another cable before anything else.

**The phone still boots Android after flashing.**
The image went to a different boot slot or partition. Check
`fastboot getvar current-slot` / `fastboot getvar all`, or flash from Android
with `dd` to `/dev/block/by-name/boot` (that is what `tools/flash.sh` does).
Never write `bootloader`, `sboot`, `pit`, `modem` or `efs`.

**Black screen / boot loop after flashing.**
The kernel probably panicked. Reboot once more and read
`/sys/fs/pstore/console-ramoops-0` from the next successful boot (or the
serial console). To get back to Android, reflash your stock `boot` image:
`fastboot flash boot stock-boot.img` (or `dd` the backup you made).

**The phone resets after a few minutes.**
Grab pstore before booting Android again. A reset with no log usually means
the PMIC/WTSR watchdog or a thermal shutdown, not a userspace crash.
`cat /sys/class/thermal/thermal_zone*/temp` shows the temperatures while it is
still alive.

**Power-off does not stay off / wakes with a charger.**
Fixed in the current images by `t2s_poweroff` (clears WTSR/SMPL and the
charger-insert wake source). Update the image if you see it.

## USB networking and first-boot rootfs

The initramfs puts the gadget NIC at `10.21.0.2/24`; the PC side uses
`10.21.0.1/24`.

**No `0525:` network interface appears on the PC.**
`lsusb` should show the gadget. Check the cable, check the host has
`cdc_ncm`/`rndis_host` loaded (`dmesg` on the PC), and check the phone is
actually in the Linux initramfs (serial monitor answers). The interface is
only there while Linux is running, not in Android.

**Interface exists but no ping.**
Something (NetworkManager, a VPN, another NIC on the same subnet) is stealing
`10.21.0.0/24`. `tools/pushroot.sh` unmanages the interface and re-adds the
address; do it by hand if needed:

```sh
sudo nmcli device set usb0 managed no
sudo ip addr flush dev usb0
sudo ip addr add 10.21.0.1/24 dev usb0
sudo ip link set usb0 up
ping 10.21.0.2
```

**`pushroot.sh` says the tarball is missing.**
Download `ArchLinuxARM-aarch64-latest.tar.gz` or pass the path:
`./tools/pushroot.sh /path/to/tarball`.

**`pushroot.sh` fails while streaming.**
The receiver on `tcp/2324` is a one-shot `nc`; a failed stream cannot be
resumed or retried on the same boot. Reboot the phone and run the script
again. Do not probe port 2324 by hand &mdash; a connection consumes the
receiver.

**The tarball was pushed but sshd never comes up.**
The script now dumps the last lines of `/rootfs.log` automatically (or use the
monitor: `c /rootfs.log`). Typical causes:

- *incomplete extraction*: the stream was cut; reboot and push again,
- *no space left on device*: the initramfs receiver uses a 3 GiB tmpfs; a
  broken or uncompressed tarball can overflow it,
- *wrong tarball*: it must be an Arch Linux ARM aarch64 rootfs
  (`/etc/os-release` + `/usr/lib/systemd/systemd` are checked before
  switch_root).

**It skips the tarball flow and boots the old rootfs image.**
That is by design: if `/android/linux/rootfs.img` exists it boots it. To force
the tarball flow create `/android/linux/FORCE_PUSH` (from Android:
`/data/linux/FORCE_PUSH`) and reboot, or use `tools/pushroot.sh` only on a
fresh install.

**I want to reinstall the rootfs from scratch.**
Boot Android, remove `/data/linux/rootfs.img` (or create `FORCE_PUSH`), boot
Linux and push again.

## Desktop, display and GPU

**Screen renders weirdly, is very slow, or looks like software rendering.**
Check the renderer first, from SSH (the screen doesn't matter):

```sh
eglinfo | head -30            # or: glxinfo -B
nvtop                        # the bundled GPU monitor
cat /sys/class/devfreq/*/cur_freq
journalctl -b | grep -iE 'panfrost|llvmpipe|mesa'
```

- `llvmpipe` means Mesa fell back to software rendering: the G78 Mesa
  environment from `tools/pushroot.sh` is missing (`/opt/mesa-g78`,
  `~/.config/environment.d/mesa-g78.conf`).
- A low `cur_freq` means the GPU is stuck at a low OPP:
  `t2s-profile` switches the pin (221/585/858 MHz).
- A broken image with no session at all: see the display notes below.

**White/green flash when the screen sleeps, shuts down or reboots.**
Fixed (v123d). Update.

**Screen goes black while scrolling / strobing.**
Fixed (flip completion events). Update.

**48 Hz is not offered.**
Intentional: 48 Hz faded the panel white/green/black and stays parked until
the DECON timing for that rate is understood. 60/120 Hz is the supported pair.

**DisplayPort monitor problems.**
Link-training EQ can get stuck after many replugs &mdash; power-cycle the
monitor and replug. Do not toggle Primary Display in Settings; leave
Built-in as primary. Unplugging the dock while a DP commit is pending can wedge
the connector (`flip_done timed out`) &mdash; reboot recovers.

## Audio, Wi-Fi, Bluetooth, USB

**No sound.**
Speakers are the AP-direct ABOX path; check the service:

```sh
systemctl status t2s-audio.service
dmesg | grep -i abox
aplay -l
```

**Microphone records silence.**
Known: the capture path is implemented but parked (no signal SLIF &rarr;
UAIF6). Not a regression.

**Bluetooth audio stutters.**
The HOST_WAKE_BT line must be wired; check `dmesg | grep -i host_wake` and
whether the gpa2-3 IRQ fires. Wi-Fi/BT coexistence testing is still open.

**Wi-Fi does not connect.**
`dmesg | grep brcmfmac`; make sure the BCM4375 firmware/NVRAM is in
`/usr/lib/firmware` (extracted from your own device, see `firmware/README.md`).

**USB host does not enumerate a device.**
Check `cat /sys/class/usb_role/*/role` and flip it if needed
(`echo host | sudo tee ...`). A hub is more reliable than a bare device.

**USB audio fails.**
Known: some hub + C-Media DAC combos fail alt-setting selection. Try a direct
dongle.

## Modules and kernel mismatches

**`insmod: invalid module format` / a module does not load.**
The `.ko` files are built for one exact kernel build. Rebuild them from
`kernel/drivers/` against the running kernel (or use the matching release
image); mixing modules from different builds will not load.

## Power, thermal, resets

**Random reset / PMIC reset.**
Read pstore after the reboot:

```sh
cat /sys/fs/pstore/console-ramoops-0 | tail -100
journalctl -b -1 | tail -100
```

Thermal limits are exposed now (`/sys/class/thermal/thermal_zone*/`), so
check whether it was a thermal trip vs a watchdog/hang before guessing.

**Battery stats look wrong.**
The max17042 gauge needs a full charge/discharge cycle to calibrate;
`charge_full` vs `charge_full_design` is the health estimate.

## Modem

**No signal / not registered.**
Known and expected: the CP boots ONLINE but network registration is still
blocked on CP-side RF setup (see `docs/MODEM.md`). Not a configuration bug on
your side.

**The modem driver hangs or the phone resets while unloading it.**
Never power the CP down by clearing `CP_CONFIGURATION` while it runs &mdash; it
hangs/resets the AP. Leave the CP running or reboot the phone.

## Sensors and NFC

**No accelerometer/light/GPS samples.**
Known: the BCM47755 hub needs its BBD patch downloaded, and the download
currently stalls. See `docs/PROJECT_STATUS.md`.

**NFC detects tags but cannot read them.**
Expected: tag detection works, a full read needs a userspace NFC stack
(neard) that is not shipped.

**NFC does not detect anything.**
Check `dmesg | grep -i nci` and the RF PLL (`NTF 0x121` every second means the
clock is not locked).

## Getting back to Android

Nothing in Android is touched by this port except the `boot` partition. Reboot
and select Android if you have a boot-switch setup, or reflash your stock boot
image (`fastboot flash boot stock-boot.img`, or `dd` from Android). Keep the
stock image backed up somewhere safe. Never write S-Boot/PIT/efs to "clean up".

## Reporting a bug

Open an issue at
[github.com/jimmycarles9991-glitch/t2s-mainline-linux](https://github.com/jimmycarles9991-glitch/t2s-mainline-linux)
with:

- device model (`SM-G996B`) and the image/DTS version (`v127`, `dmesg | head -3`),
- what you did, what you expected, what happened,
- `dmesg`, `journalctl -b -1` and/or the pstore log,
- for GPU/display issues: `eglinfo`, `nvtop` and `cat /sys/class/devfreq/*/cur_freq`,
- for module problems: the exact `insmod`/`modprobe` error and `uname -a`.

"Extremely broken" without logs is not something anyone can act on &mdash;
one pstore log is usually worth an hour of guessing.

# Build and flash

The reproducible path from this repo to a flashed phone. `tools/build.sh`
(v127) is the single cumulative build script; its header comment is the full
per-version changelog.

## 1. Get the base tree

The mainline tree is not vendored. `tools/build.sh` clones it into `linux/`
if missing (stable tree from git.kernel.org) and then:

1. applies every patch in `kernel/patches/*.patch` (dry-run tolerant: already
   applied patches are skipped),
2. copies `kernel/drivers/*/*.c` into place in the tree
   (ACPM/PMIC drivers to `drivers/firmware/`, S2DOS05 to `drivers/regulator/`,
   USB PHY to `drivers/phy/`, backlight to `drivers/video/backlight/`,
   UFS host to `drivers/ufs/host/`),
3. merges `kernel/config/t2s.fragment` plus the per-version fragments in
   `kernel/config/` with `scripts/kconfig/merge_config.sh`,
4. builds `Image` and compiles `kernel/dts/exynos2100-t2s-firstlight-v127.dts`
   to a DTB,
5. packs kernel + DTB into a stock boot image with `bootloader/pack.py`
   (the s21stub method) → `artifacts/boot-mainline127lights.img`.

All remaining in-tree bring-up edits are captured in
`kernel/patches/0100-t2s-intree.patch` (ABOX audio, sensorhub, sec_input
touch, CS40L2X, S2MPU, scanout, PCIe/brcmfmac, Panfrost G78 fixes), generated
against the pinned base commit with 0001-0005 applied and verified to apply
cleanly in order. For a reproducible build, clone the base tree at that
commit first:

```sh
git clone https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git linux
git -C linux checkout e767a4ea70a3992c37ed604157d32f0dfbf9b1e3
```

If `linux/` is absent, `tools/build.sh` clones current stable instead, which
may drift from the pinned base (the intree patch then applies with fuzz at
best).

## 2. Build

```sh
./tools/build.sh                      # docker (default) or ENGINE=host
STOCK=/path/to/boot-stock.img ./tools/build.sh
```

`STOCK` defaults to `~/shtuff/s21-safe/boot-stock.img` and must be a stock
boot image that does not already contain the s21stub (the script checks).
The build needs aarch64 cross tools (in the docker path it installs them;
`ENGINE=host` needs `aarch64-linux-gnu-gcc` and `dtc` on the host).

Outputs land in `artifacts/` (`Image`, `t2s-kexec-safe.dtb`, the packed boot
image, generated `init`/`busybox`/`rootfs.sh` for the initramfs).

## 3. Flash

```sh
./tools/flash.sh                      # flashes the newest artifacts/boot-mainline*.img
IMG=artifacts/boot-mainline87kexec.img ./tools/flash.sh   # kexec-safe fallback (1 CPU, no DRM)
SKIP_FLASH=1 ./tools/flash.sh         # phone already running Linux: NIC + NAT + ssh only
```

`tools/flash.sh` pushes the image over adb from Android, `dd`s it to the
`boot` partition (sha256-verified, sync, reboot), then brings up the phone's
USB NIC, NATs internet over it, and installs packages over ssh. **Only ever
write the `boot` partition** — never S-Boot, PIT, modem, or efs.

Known-good fallbacks kept in `artifacts/`: `boot-mainline87kexec.img`
(kexec-safe, boots one CPU with no DRM) and `boot-mainline97hzfix.img`
(last known-good 60/120 Hz scanout build before the audio bisect series).

## 4. First-boot rootfs

On a fresh flash the initramfs waits for the Arch Linux ARM tarball:

```sh
./tools/pushroot.sh   # streams the tarball to the phone over USB staging
                      # (default ~/Downloads/ArchLinuxARM-aarch64-latest.tar.gz;
                      #  pass a path or set TAR= to use another file)
```

The script waits for the phone's USB NIC, streams the tarball once to
`10.21.0.2:2324` (the receiver is a one-shot `nc`, so a failed stream is never
blindly retried), waits for sshd, then installs the optional payloads
(Mesa G78, nvtop, kernel modules, NFC daemon, TEE runtime). On failure it
dumps `/rootfs.log` over the initramfs monitor on port 2323.

After that the rootfs boots by itself. If anything goes wrong, see
[`TROUBLESHOOTING.md`](TROUBLESHOOTING.md).

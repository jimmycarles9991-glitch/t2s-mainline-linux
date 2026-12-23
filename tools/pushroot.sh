#!/bin/bash
# pushroot.sh - stream the Arch Linux ARM tarball to the phone's initramfs.
#
# Usage:
#   ./tools/pushroot.sh [tarball]
#   ./tools/pushroot.sh -h
#
# The phone must be booted into the Linux initramfs, which waits for the
# tarball on tcp/2324 (this is the first-boot flow; once /android/linux/
# rootfs.img exists the phone boots it directly and this script is not needed).
#
# What it does:
#   1. waits for the phone's USB gadget NIC (VID 0525) and sets 10.21.0.1/24,
#   2. streams the tarball ONCE to 10.21.0.2:2324. The receiver is a one-shot
#      nc, so the port is never probed and a stream that dies mid-way is never
#      blindly retried (that would corrupt the tar stream),
#   3. waits for sshd, then installs the optional payloads from tools/
#      (Mesa G78, nvtop, kernel modules, NFC daemon, TEE runtime),
#   4. on failure, dumps /rootfs.log over the initramfs monitor (tcp/2323).
#
# Env overrides:
#   TAR=<file>       tarball (same as the positional argument)
#   IF=<iface>       force the USB network interface (default: autodetect 0525)
#   ROOTPASS=<pw>    root password on the phone (default: root)
#   NO_PAYLOAD=1     skip the optional payload installs
#   STAGE_TIMEOUT=<s>  seconds to wait for the USB NIC (default: 240)
#   SSHD_TIMEOUT=<s>   seconds to wait for sshd after the push (default: 300)

set -u

D=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
H=root@10.21.0.2
PHONE_IP=10.21.0.2
HOST_IP=10.21.0.1
TAR=${1:-${TAR:-$HOME/Downloads/ArchLinuxARM-aarch64-latest.tar.gz}}
ROOTPASS=${ROOTPASS:-root}
NIC_TIMEOUT=${STAGE_TIMEOUT:-240}
SSHD_TIMEOUT=${SSHD_TIMEOUT:-300}
SSH_OPTS="-o StrictHostKeyChecking=accept-new -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10"

say() { echo "[push] $*"; }
warn() { echo "[push] WARN: $*" >&2; }
die() { echo "[push] ERROR: $*" >&2; exit 1; }

usage() { sed -n '2,27p' "$0" | sed 's/^# \{0,1\}//'; }

case "${1:-}" in -h|--help|help) usage; exit 0;; esac

[ -f "$TAR" ] || die "missing tarball: $TAR
       download ArchLinuxARM-aarch64-latest.tar.gz or pass a path:
       ./tools/pushroot.sh /path/to/ArchLinuxARM-aarch64-latest.tar.gz"

SUDO=""
if [ "$(id -u)" -ne 0 ]; then
  command -v sudo >/dev/null || die "need root or sudo to configure the USB interface"
  SUDO=sudo
fi

# Open a TCP connection without leaving fd 3 behind in the caller.
tcp_open() { (exec 3<>"/dev/tcp/$PHONE_IP/$1") 2>/dev/null; }

# Read a file from the initramfs monitor (tcp/2323). Safe to probe: the
# monitor forks one session per connection, unlike the one-shot nc on 2324.
mon_cat() {
  timeout 8 bash -c '
    exec 3<>/dev/tcp/'"$PHONE_IP"'/2323 || exit 1
    printf "c %s\n" "$1" >&3
    cat <&3' _ "$1" 2>/dev/null
}

# --- 1. USB network interface -------------------------------------------------
if [ -z "${IF:-}" ]; then
  say "waiting for the phone's USB NIC (VID 0525, up to ${NIC_TIMEOUT}s)"
  for _ in $(seq 1 "$NIC_TIMEOUT"); do
    for d in /sys/class/net/*; do
      n=$(basename "$d")
      [ -e "$d/device" ] || continue
      if udevadm info -q property -p "$d" 2>/dev/null | grep -q '^ID_VENDOR_ID=0525'; then
        IF=$n
        break 2
      fi
    done
    sleep 1
  done
fi
[ -n "${IF:-}" ] || die "no 0525 USB network interface appeared - is the phone in the Linux initramfs and the cable connected? (dmesg on the host, or force one with IF=usb0)"

say "configuring $IF -> $HOST_IP/24"
command -v nmcli >/dev/null && $SUDO nmcli device set "$IF" managed no >/dev/null 2>&1
$SUDO ip addr flush dev "$IF"
$SUDO ip addr add "$HOST_IP/24" dev "$IF"
$SUDO ip link set "$IF" up

ok=""
for _ in $(seq 1 30); do ping -c1 -W1 "$PHONE_IP" >/dev/null 2>&1 && { ok=1; break; }; sleep 1; done
if [ -z "$ok" ]; then
  tcp_open 2323 || die "$PHONE_IP does not answer (no ping, monitor port closed) - check the cable and the initramfs boot"
  warn "no ping reply, but the monitor port answers - continuing"
fi

# --- 2. stream the tarball ----------------------------------------------------
say "streaming $(du -h "$TAR" | cut -f1) to $PHONE_IP:2324"
rc=1
for _ in $(seq 1 120); do
  # 99 = could not connect yet (receiver not listening); anything else is final.
  bash -c 'exec 3<>/dev/tcp/'"$PHONE_IP"'/2324 || exit 99; cat "$1" >&3' _ "$TAR" 2>/dev/null
  rc=$?
  [ "$rc" -eq 99 ] || break
  sleep 1
done
if [ "$rc" -eq 99 ]; then
  die "could not connect to $PHONE_IP:2324 - the receiver is not listening (the phone may already have a rootfs, or rootfs.sh already ran/failed; check the monitor: c /rootfs.log)"
elif [ "$rc" -ne 0 ]; then
  die "stream failed mid-way (rc=$rc) - the tarball is incomplete on the phone.
       Reboot the phone before retrying (the nc receiver is one-shot), then rerun this script."
fi
say "stream finished; waiting for the phone to extract and switch_root"

# --- 3. wait for sshd --------------------------------------------------------
up=""
for _ in $(seq 1 "$SSHD_TIMEOUT"); do tcp_open 22 && { up=1; break; }; sleep 1; done
if [ -z "$up" ]; then
  echo
  say "sshd did not come up - last lines of /rootfs.log:"
  mon_cat /rootfs.log | tail -30
  echo
  die "rootfs never booted. If the log shows an incomplete extraction, reboot the phone and rerun."
fi
say "sshd is up:  ssh $H   (password: root/root or alarm/alarm)"
sleep 2

# --- 4. optional payloads ----------------------------------------------------
if [ "${NO_PAYLOAD:-0}" = 1 ]; then
  say "NO_PAYLOAD=1 - skipping payload installs"
  exit 0
fi
if ! command -v sshpass >/dev/null; then
  warn "sshpass not installed - skipping payload installs (mesa-g78, nvtop, modules)."
  warn "install it (pacman -S sshpass / apt install sshpass) and rerun, or use an ssh key."
  exit 0
fi

rssh() { sshpass -p "$ROOTPASS" ssh $SSH_OPTS "$H" "$@"; }
rscp() { sshpass -p "$ROOTPASS" scp $SSH_OPTS "$@" "$H:/tmp/"; }
try() { "$@" || warn "step failed: $*"; }

# Mesa G78 model + session env
if [ -f "$D/../mesa/mesa-g78.tgz" ]; then
  say "installing mesa-g78 payload..."
  try rscp "$D/../mesa/mesa-g78.tgz"
  try rssh 'tar xzf /tmp/mesa-g78.tgz -C /opt && echo mesa-g78 installed at /opt/mesa-g78'
fi

# nvtop GPU monitor
if [ -f "$D/nvtop" ]; then
  say "installing nvtop (Mali GPU monitor)..."
  try rscp "$D/nvtop" "$D/nvtop.desktop"
  try rssh 'install -m755 /tmp/nvtop /usr/local/bin/nvtop; mkdir -p /usr/local/share/applications; install -m644 /tmp/nvtop.desktop /usr/local/share/applications/nvtop.desktop; echo nvtop installed'
fi

# cpufreq module
if [ -f "$D/t2s_acpm_cpufreq.ko" ]; then
  say "installing t2s cpufreq module..."
  try rscp "$D/t2s_acpm_cpufreq.ko"
  try rssh 'install -m644 /tmp/t2s_acpm_cpufreq.ko /usr/local/lib/; systemctl restart t2s-cpufreq.service 2>/dev/null; echo cpufreq module installed'
fi

# audio modules + profile tool
if [ -f "$D/snd-soc-exynos2100-abox2.ko" ]; then
  say "installing t2s audio modules..."
  try rscp "$D/snd-soc-exynos2100-abox2.ko" "$D/exynos2100_abox_rproc.ko" \
             "$D/t2s-audio-machine.ko" "$D/exynos2100-vts-slif.ko" \
             "$D/clk-t2s-acpm-gpu.ko" "$D/qbt2000_common.ko" "$D/qbt2000_spidev.ko"
  try rscp "$D/t2s-profile"
  try rssh 'for f in snd-soc-exynos2100-abox2 exynos2100_abox_rproc t2s-audio-machine exynos2100-vts-slif clk-t2s-acpm-gpu qbt2000_common qbt2000_spidev; do install -m644 /tmp/$f.ko /usr/local/lib/ 2>/dev/null; done; install -m755 /tmp/t2s-profile /usr/local/bin/t2s-profile; systemctl restart t2s-audio.service 2>/dev/null; echo audio modules installed'
fi

# NFC poll daemon
if [ -f "$D/nfc-polld.py" ]; then
  say "installing t2s NFC poll daemon..."
  try rscp "$D/nfc-polld.py"
  try rssh 'install -m755 /tmp/nfc-polld.py /usr/local/bin/t2s-nfc-poll.py; systemctl restart t2s-nfc.service 2>/dev/null; echo nfc poll daemon installed'
fi

# TEE runtime + tzdaemon
if [ -f "$D/tee-runtime.tgz" ]; then
  say "installing TEE runtime + tzdaemon..."
  try rscp "$D/tee-runtime.tgz" "$D/t2s-propserv.py" "$D/tzdev.ko"
  try rssh 'mkdir -p /opt /usr/local/lib /usr/local/bin; tar xzf /tmp/tee-runtime.tgz -C /opt; install -m644 /tmp/tzdev.ko /usr/local/lib/tzdev.ko; install -m755 /tmp/t2s-propserv.py /usr/local/bin/t2s-propserv.py; systemctl restart t2s-propserv.service t2s-tzdaemon.service 2>/dev/null; echo TEE runtime installed'
fi

say "done"

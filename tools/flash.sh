#!/bin/bash
# flash.sh: flash a boot image from Android (adb+su+dd), reboot into Linux, bring up the USB NIC on this PC
# (10.21.0.1/24), wait for sshd (root boots from rootfs.img by itself - no pushroot), NAT internet over USB,
# install pacman packages.
#   ./tools/flash.sh                 flash the newest artifacts/boot-mainline*.img + reboot + wait + NAT + pacman
#   SKIP_FLASH=1 ./tools/flash.sh    phone already running Linux: only NIC + NAT + ssh + pacman
#   IMG=... BOOTDEV=... UPLINK=...   override the defaults
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
cd "$ROOT" || exit 1
if [ -z "${IMG:-}" ]; then
  IMG=$(ls -t artifacts/boot-mainline*.img 2>/dev/null | head -1)
  [ -n "$IMG" ] || { echo "no boot image in artifacts/ - build one first (./tools/build.sh) or set IMG=..."; exit 1; }
fi
BOOTDEV=${BOOTDEV:-/dev/block/by-name/boot}
UPLINK=${UPLINK:-$(ip route show default | awk '{print $5; exit}')}
[ -n "$UPLINK" ] || { echo "no default route - set UPLINK=<interface>"; exit 1; }
H=root@10.21.0.2; S=/tmp/s21.sock
OPTS="-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
SSH="ssh $OPTS -o ControlPath=$S"
[ -f "$IMG" ] || { echo "need $IMG in $PWD"; exit 1; }

if [ -z "$SKIP_FLASH" ]; then
  echo "== flash $IMG -> $BOOTDEV"
  adb wait-for-device || exit 1
  adb push "$IMG" /data/local/tmp/"$IMG" || exit 1
  L=$(sha256sum "$IMG" | cut -d' ' -f1)
  R=$(adb shell su -c "sha256sum /data/local/tmp/$IMG" | tr -d '\r' | cut -d' ' -f1)
  [ "$L" = "$R" ] || { echo "sha mismatch ($L vs $R), NOT flashing"; exit 1; }
  adb shell su -c "dd if=/data/local/tmp/$IMG of=$BOOTDEV bs=4M && sync" || { echo "dd failed"; exit 1; }
  echo "== reboot"; adb reboot
fi

echo "== waiting for the phone's USB NIC (VID 0525)"
IF=""
for i in $(seq 1 240); do
  for d in /sys/class/net/*; do
    [ -e "$d/device" ] || continue
    udevadm info -q property -p "$d" 2>/dev/null | grep -q '^ID_VENDOR_ID=0525' && IF=$(basename "$d") && break 2
  done
  sleep 1
done
[ -n "$IF" ] || { echo "no 0525 net interface appeared"; exit 1; }
echo "== iface $IF -> 10.21.0.1/24"
command -v nmcli >/dev/null && sudo nmcli device set "$IF" managed no 2>/dev/null
sudo ip addr flush dev "$IF"; sudo ip addr add 10.21.0.1/24 dev "$IF"; sudo ip link set "$IF" up
for i in $(seq 1 90); do ping -c1 -W1 10.21.0.2 >/dev/null 2>&1 && break; done
echo "== waiting for sshd (up to 5 min)"
UP=""
for i in $(seq 1 300); do
  (exec 3<>/dev/tcp/10.21.0.2/22) 2>/dev/null && { UP=1; break; }
  sleep 1
done
[ -n "$UP" ] || { echo "ssh did not come up; check serial, or boot fell back to the tarball flow (then run ./pushroot.sh)"; exit 1; }

echo "== NAT 10.21.0.0/24 -> $UPLINK"
sudo sysctl -qw net.ipv4.ip_forward=1
if command -v iptables >/dev/null; then
  sudo iptables -t nat -C POSTROUTING -s 10.21.0.0/24 -o "$UPLINK" -j MASQUERADE 2>/dev/null || sudo iptables -t nat -A POSTROUTING -s 10.21.0.0/24 -o "$UPLINK" -j MASQUERADE
  sudo iptables -C FORWARD -s 10.21.0.0/24 -j ACCEPT 2>/dev/null || sudo iptables -I FORWARD -s 10.21.0.0/24 -j ACCEPT
  sudo iptables -C FORWARD -d 10.21.0.0/24 -j ACCEPT 2>/dev/null || sudo iptables -I FORWARD -d 10.21.0.0/24 -j ACCEPT
else
  sudo nft "add table ip s21nat; add chain ip s21nat post { type nat hook postrouting priority 100; }; add rule ip s21nat post ip saddr 10.21.0.0/24 oifname \"$UPLINK\" masquerade"
fi

echo "== ssh (password: root/root or alarm/alarm, asked once)"
$SSH -O exit $H 2>/dev/null; rm -f $S
ssh $OPTS -fNM -o ControlPath=$S -o ControlPersist=2h -o StrictHostKeyChecking=accept-new $H || exit 1
$SSH $H "date -s @$(date +%s) >/dev/null; findmnt -no SOURCE,FSTYPE /; ping -c1 -W3 1.1.1.1 >/dev/null && echo internet-ok || echo NO-INTERNET"
$SSH $H 'ls /etc/pacman.d/gnupg/pubring.gpg >/dev/null 2>&1 || { pacman-key --init && pacman-key --populate archlinuxarm; }
pacman -Sy --noconfirm --needed python gcc make fastfetch' || { echo "pacman failed (internet?)"; exit 1; }
echo "== done"

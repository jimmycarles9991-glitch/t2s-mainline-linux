#!/bin/bash
# Waits for the phone's USB NIC (VID 0525), sets 10.21.0.1/24, streams the Arch tarball to tcp/2324 (retrying only while the
# phone is not listening yet - never probes the port, because the receiver is a one-shot nc), then waits for sshd.
TAR=${TAR:-/home/tom/Downloads/ArchLinuxARM-aarch64-latest.tar.gz}
[ -f "$TAR" ] || { echo "[push] missing $TAR"; exit 1; }
IF=""
for i in $(seq 1 240); do
  for d in /sys/class/net/*; do
    n=$(basename "$d"); [ -e "$d/device" ] || continue
    udevadm info -q property -p "$d" 2>/dev/null | grep -q '^ID_VENDOR_ID=0525' && IF=$n && break 2
  done
  sleep 1
done
[ -n "$IF" ] || { echo "[push] no 0525 net interface appeared"; exit 1; }
echo "[push] iface $IF"
command -v nmcli >/dev/null && sudo nmcli device set "$IF" managed no 2>/dev/null
sudo ip addr flush dev "$IF"; sudo ip addr add 10.21.0.1/24 dev "$IF"; sudo ip link set "$IF" up
for i in $(seq 1 60); do ping -c1 -W1 10.21.0.2 >/dev/null 2>&1 && break; done
echo "[push] phone answers ping; streaming $(du -h "$TAR" | cut -f1) to 10.21.0.2:2324"
while :; do
  bash -c 'exec 3<>/dev/tcp/10.21.0.2/2324 || exit 99; cat "$1" >&3' _ "$TAR" 2>/dev/null
  rc=$?; [ $rc -ne 99 ] && break; sleep 1
done
echo "[push] stream finished (rc=$rc); phone is extracting, then switch_root"
for i in $(seq 1 300); do
  (exec 3<>/dev/tcp/10.21.0.2/22) 2>/dev/null && {
    echo "[push] sshd is up:  ssh root@10.21.0.2   (try root/root or alarm/alarm)"
    if [ -f "$(dirname "$0")/../mesa/mesa-g78.tgz" ]; then
      echo "[push] installing mesa-g78 payload..."
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/../mesa/mesa-g78.tgz" root@10.21.0.2:/tmp/ 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'tar xzf /tmp/mesa-g78.tgz -C /opt && echo mesa-g78 installed at /opt/mesa-g78' 2>/dev/null
    fi
    if [ -f "$(dirname "$0")/nvtop" ]; then
      echo "[push] installing nvtop (Mali GPU monitor)..."
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/nvtop" "$(dirname "$0")/nvtop.desktop" root@10.21.0.2:/tmp/ 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'install -m755 /tmp/nvtop /usr/local/bin/nvtop; mkdir -p /usr/local/share/applications; install -m644 /tmp/nvtop.desktop /usr/local/share/applications/nvtop.desktop; echo nvtop installed' 2>/dev/null
    fi
    if [ -f "$(dirname "$0")/t2s_acpm_cpufreq.ko" ]; then
      echo "[push] installing t2s cpufreq module..."
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/t2s_acpm_cpufreq.ko" root@10.21.0.2:/usr/local/lib/ 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'systemctl restart t2s-cpufreq.service 2>/dev/null; echo cpufreq module installed' 2>/dev/null
    fi
    if [ -f "$(dirname "$0")/snd-soc-exynos2100-abox2.ko" ]; then
      echo "[push] installing t2s audio modules..."
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/snd-soc-exynos2100-abox2.ko" "$(dirname "$0")/exynos2100_abox_rproc.ko" "$(dirname "$0")/t2s-audio-machine.ko" "$(dirname "$0")/exynos2100-vts-slif.ko" "$(dirname "$0")/clk-t2s-acpm-gpu.ko" "$(dirname "$0")/qbt2000_common.ko" "$(dirname "$0")/qbt2000_spidev.ko" root@10.21.0.2:/usr/local/lib/ 2>/dev/null
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/t2s-profile" root@10.21.0.2:/usr/local/bin/t2s-profile 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'chmod +x /usr/local/bin/t2s-profile' 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'systemctl restart t2s-audio.service 2>/dev/null; echo audio modules installed' 2>/dev/null
    fi
    if [ -f "$(dirname "$0")/nfc-polld.py" ]; then
      echo "[push] installing t2s-nfc-poll daemon..."
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/nfc-polld.py" root@10.21.0.2:/usr/local/bin/t2s-nfc-poll.py 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'chmod +x /usr/local/bin/t2s-nfc-poll.py; systemctl restart t2s-nfc.service 2>/dev/null; echo nfc poll daemon installed' 2>/dev/null
    fi
    if [ -f "$(dirname "$0")/tee-runtime.tgz" ]; then
      echo "[push] installing tee runtime + tzdaemon..."
      sshpass -p root scp -o StrictHostKeyChecking=accept-new "$(dirname "$0")/tee-runtime.tgz" "$(dirname "$0")/t2s-propserv.py" "$(dirname "$0")/tzdev.ko" root@10.21.0.2:/tmp/ 2>/dev/null
      sshpass -p root ssh -o StrictHostKeyChecking=accept-new root@10.21.0.2 'mkdir -p /opt /usr/local/lib /usr/local/bin; tar xzf /tmp/tee-runtime.tgz -C /opt; install -m644 /tmp/tzdev.ko /usr/local/lib/tzdev.ko 2>/dev/null; install -m755 /tmp/t2s-propserv.py /usr/local/bin/t2s-propserv.py; systemctl restart t2s-propserv.service t2s-tzdaemon.service 2>/dev/null; echo tee runtime installed' 2>/dev/null
    fi
    exit 0; }
  sleep 1
done
echo "[push] ssh did not come up in 5 min; check serial and: exec 3<>/dev/tcp/10.21.0.2/2323; echo 'c /rootfs.log' >&3; timeout 3 cat <&3"

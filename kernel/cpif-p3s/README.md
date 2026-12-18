# p3s-cpif

Samsung's modem interface driver ("cpif", from the vendor 5.4 kernel for the Exynos 2100) as an
out-of-tree module for the mainline-based kernel of this project. It drives the phone's own
Shannon S5123 modem over shared memory and the AP-CP mailbox and provides what the vendor
kernel provides to userspace: `/dev/umts_boot0`, `/dev/umts_ipc0`, `/dev/umts_ipc1`,
`/dev/umts_rfs0`, `rmnet0`..`rmnet7` and `/sys/devices/platform/cpif/`.

GPL-2.0, original copyright headers kept. Files starting with `p3s_` are new:

| File | What |
|---|---|
| `p3s_main.c` | module entry, parameters, creates the `cpif` platform device (no device tree node needed) |
| `p3s_board.c` | every value the vendor driver read from the stock device tree, and the clock tables from the bootloader's ECT blob |
| `p3s_cal_cp.c` | modem power control: PMU registers and secure-monitor calls, replacing the vendor `cal-if` |

Kept from the vendor driver: modem control (`s5000ap`), boot/IPC/network io devices, the
shared-memory link (legacy and SBD), downlink packet processor (v2), mailbox. Dropped: PCIe
links, DIT, uplink packet processor, dumps, thermal and performance hooks, voice hooks.

Parameters: `verbose=1` logs every step (default: warnings only), `autoprobe=0` loads without
touching anything, `mem_map_on_cp` (0 board table, 1 read the map the bootloader left, 2 force).

Loading the module changes nothing on the modem; power is only touched by the boot ioctls
(`p3s-modem run`). The module cannot be unloaded once it has probed.

Three things this port had to get right, all found on hardware:

1. Power-on must use the EVT1 sequence (`SYSTEM_OUT` bit 9, wait for `VGPIO_TX_MONITOR` bit 29,
   `CP_OUT` bit 22, and only then `CP_CONFIGURATION`). The shorter EVT0 sequence stops the
   phone's power-management firmware from answering until a reboot.
2. The packet processor's address window (secure call, mode 11) must be set even though the
   preceding `RE_INIT` call reports `CP_NOT_WORKING`.
3. The modem needs real clock tables (domains `MIF`, `CP_CPU`, `CP`). With empty tables it
   boots, then resets itself about four seconds after the handshake.

Build: `make -C <kernel source> O=<kernel build dir> ARCH=arm64
CROSS_COMPILE=aarch64-linux-gnu- M=$PWD modules`.

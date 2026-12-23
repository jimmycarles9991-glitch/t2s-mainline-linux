# Project Status: Mainline Linux on Samsung Galaxy S21+ (Exynos 2100)

**Device:** Samsung Galaxy S21+ (SM-G996B), Exynos 2100, board `t2s`
**Current milestone:** v17: ACPM mailbox + PMIC RTC read/write working
**Last updated:** 2026-10-05

---

## 1. Current Status: What Works

### 1.1 ACPM Mailbox Communication
- Mailbox driver using the `samsung,exynos850-mbox` compatible, with proper DT nodes, is working.
- PMIC reads via ACPM channel 2 are confirmed functional.
  - Tested with `pmicrd.py`: register `0x0d` returns PMICID `0x19`.

### 1.2 RTC Driver (fully functional in v17)
Custom driver `t2s_acpm_rtc.c` talks to the S2MPS23 PMIC through ACPM.

- **Read:** time is read correctly and matches UTC.
- **Write:** `set_time`, added in v17, is verified on hardware.
  - Test 1: set time to `12:00:00`, RTC read back `12:00:00`.
  - Test 2: restored system time via `hwclock -w -u`, RTC updated to match the system clock (`11:12:15`).
  - Result: both `hwclock --set` and `hwclock -w` write to the PMIC registers via ACPM.

### 1.3 Device Tree (v17)
Working DTS includes:
- SRAM node at `0x2039000`
- Mailbox node at `0x15900000`
- ACPM power-management node, compatible `samsung,exynos2100-acpm-ipc`
- RTC child node

### 1.4 Kernel Configuration
Fragment enables:
- `CONFIG_MAILBOX`
- `CONFIG_EXYNOS_MBOX`
- `CONFIG_EXYNOS_ACPM_PROTOCOL`

`RTC_SYSTOHC` is intentionally disabled to prevent automatic RTC writes during initial testing.

---

## 2. Key Technical Decisions

| Decision | Detail |
|---|---|
| Mailbox compatible | `exynos850-mbox`: matches `INTGR0` at offset `0x8`, shift `16` |
| ACPM init data | `initdata_base = 0x8000` for Exynos 2100 |
| Mailbox `pclk` | `clk_osc` used as stand-in for the clock requirement |
| Clock device registration | NULL-safe; no `gs101-acpm-clk` |
| Channel range | AP channels only; modem channels 15-19 avoided |

**RTC write sequence:**
1. Write 7 counters (sec, min, hour, weekday/day, month, year) via `bulk_write`.
2. Pulse `WUDR` (bit 1 of reg `0x02`) to latch the update.

---

## 3. Tested & Verified

- [x] PMIC register read (`0x0d = 0x19`) via Python script
- [x] RTC time reading matches system UTC
- [x] Mailbox doorbell mechanism works without panicking
- [x] Queue pointers advance correctly (tx/rx 1 -> 2)
- [x] RTC write path: `hwclock --set` and `hwclock -w` confirmed on hardware

---

## 4. Pending / Untested

- [ ] **Proper power-off sequence.** The current `syscon-poweroff` (PS_HOLD toggle at `0x30c`) causes a **reboot loop** instead of shutting down, even with USB unplugged. The PMIC and APM likely need a specific shutdown sequence before PS_HOLD is dropped (likely involving `acpm_enter_wfi` and PMIC register writes).
- [ ] Full regulator/MFD driver for S2MPS23
- [ ] Battery monitoring/charging driver

---

## 5. Next Steps (Priority Order)

1. **Implement proper power-off.** Investigate the downstream Samsung `exynos-reboot.c` / `pmic-off` sequence. Likely requires:
   - Writing specific values to PMIC registers (`OFF_CTRL1`-`OFF_CTRL4`).
   - Calling `acpm_enter_wfi` to halt the APM.
   - Then dropping PS_HOLD.
2. **Regulator/MFD driver** for S2MPS23, only after basic power management (shutdown) is stable.
3. Battery monitoring/charging driver.

---

## 6. Files Created / Modified

| File | Purpose |
|---|---|
| `t2s_acpm_rtc.c` | RTC driver (v17, verified `set_time`) |
| `exynos2100-t2s-firstlight-v17.dts` | Working device tree |
| `t2s-v17.fragment` | Kernel config fragment |
| `step17.sh` | Build script |
| `pmicrd.py` | PMIC register read test tool |

---

## 6l. Addendum 2026-12-06: 48 Hz abandoned, REVERT TO v97 (known-good)

v98 on hardware: picking 48 Hz faded the panel white->green->black; only a
reboot recovered it. After reboot, 120 Hz then glitched and the screen went
off — suspect the extra AOR/VFP_FQ writes v98 added to *every* switch
(v97's minimal F0/0x60/F7 sequence is the proven one). v99 (48 dropped,
step58) build was aborted mid-way and never produced/flashed.
**Revert: flash `boot-mainline97hzfix.img`** (sha256 `a3a959d3…31b18`,
verified intact on disk) = 120 Hz confirmed working (TE 120.5 Hz, testufo
>115 Hz), v95 brightness LUT, keys, suspend. 48 Hz stays parked until DECON
timing per-rate is understood. monitors.xml was deleted once during rescue;
mutter rewrites it on switch, harmless on v97.

**Superseded by v100** (below): same tree with 48 advertisement dropped,
60↔120 refresh back to the exact v97 minimal sequence, plus cpufreq.
v97 image remains the known-good fallback.

## 6t. Addendum 2026-12-07: audio status — everything fixed except DSP graph-start fault

State after v105/v106 (all verified on device): tplg loads at boot from the
real rootfs (initramfs-stage -2 filp_open failures are benign), enum texts
valid (0 None-route failures), all 45+1 stock ABOX DAI nodes present,
Calliope SRAM+DRAM firmware loaded byte-identical (DRAM verified via
/dev/mem), all ext-bin params loaded and identical to stock, IPC areas and
VSS magic match stock. **Remaining blocker:** DSP executes an illegal
instruction at DRAM VA 0x8005e3cc (firmware padding `FF FF FF FF` there)
~30 ms after "Calliope is ready to sing", identically in every graph
state (even empty graph historically) — i.e. a bad function/entry pointer
in AP-delivered config, not graph completeness. Next step when resumed:
diff-review `abox.c` boot_done/config-send path vs vendor
(`kernel/sound/soc/samsung/abox/abox.c`, 233 diff lines, mostly porting)
for a t2s patch corrupting config structs. Playback opens fail EINVAL
because DSP component startup faults. **Bypass available today:** BT
controller works (hci0, BCM4375 patched); PipeWire A2DP to a BT
headset/speaker avoids ABOX entirely (untested — needs pairing).
Mic (onboard) is DSP-dependent like playback.
**v112 result:** hypervisor rejects ALL AUD SET_S2MPU opens with 0x702
(PCIE works). Vendor flow restores per-PD S2MPU state on power-up
(SMC PREPARE_PD_ONOFF → pd id → HVC BACKUP_RESTORE_S2MPU) — v113 adds
exactly that for AUD (need_smc addr 0x18d10204 from stock pd-aud node,
same pattern as our working G3D restore) in exynos-s2mpu.c before the
region opens. Built `boot-mainline113audrestore.img` (step72.sh; sha256
`853d3047…7429`).
**v111-v114 S2MPU results:** hypervisor rejects every AUD SET_S2MPU open
with 0x702 (PCIE opens fine); AUD SMC save/wakeup both return pd id 0
(AUD domain is not EL3-PD-managed like G3D; HVC restore pd=0 is a no-op).
DSP fault unchanged. Ghidra Xtensa LE/BE also decodes **zero**
instructions from both dram and sram images — CA32 is a proprietary ISA
with no public decoder; RE of the DSP dispatch is not feasible with
available tooling. Onboard speaker/mic parked here; BT audio-out works.
**v113 result:** AUD SMC wakeup returned a1=0 (domain already up from LK,
nothing to restore), HVC restore pd=0 was a no-op; all AUD SET_S2MPU opens
still 0x702, DSP still faults. v114 does the full vendor cycle (SMC
GET_IN_PD_DOWN + HVC BACKUP, then WAKEUP + HVC RESTORE) for AUD.
Built `boot-mainline114audcycle.img` (step73.sh; sha256 `f3909c04…b12ec5`).
**v111 S2MPU AUD windows (theory: stage2 denial):** DSP faults at first
DRAM (stage2) fetch after Go-processing, graph-independent — consistent
with EL2 S2MPU denying AUD subsystem access to its DRAM/SFR windows
(our minimal exynos-s2mpu.c only ever opened PCIE_GEN2; stock installs
AUD permissions from the s2mpu_table blob via vendor driver). v111 adds
t2s,aud-regions (SFRs, SRAM, timer, mailbox_apm, sysmmu_aud, rmem, slog)
opened RW for subsystem AUD idx4 via HVC SET_S2MPU in 32K chunks.
Built `boot-mainline111aud.img` (step70.sh; sha256 `786b3594…1ce`).
**v118 result:** no hard freeze (transient hang was diagnostic I/O);
DSP alive past Go (NOP-skip) but C2C-deadlocked exactly like v116 —
GIC SMC init doesn't unblock C2C on 2100. v119 = diagnostic: undef
handler entry (SRAM 0xbe30) patched to capture LR/SPSR/CPSR into
r0/r1/r2 + spin, resolver restored. Built
`boot-mainline119probe.img` (step78.sh; sha256 `c21673ad…17632`).
**v118 FREEZES the SoC** (during playback/log-read diagnostics) — combo
abandoned. Resting images: v109 (stable, DSP faults at Go but system fine)
or v116 (DSP alive past Go via NOP-skip, C2C-deadlocked, silent).
**v118 = GIC SMC init + resolver NOP-skip combined:** v116 (NOP only)
leaves core0 blocked (core1 C2C queue overflow, no log progress in 2 min);
v117 (GIC only) faults on FPU-init CPACR trap. Built
`boot-mainline118gicnop.img` (step77.sh; sha256 `0da44d9f…4bafa`).
**v117 result:** GIC SMC init verified (gicd/gicc ctrl readback = 0x3,
primask 0xf8) but DSP still faults 0x8005e3cc with resolver restored —
CPACR write still traps on 2100 despite secure GIC init. Next: v116
NOP-emulation + long wait (is DSP just slow under trap-skip, eventually
responsive?) and/or HVBAR hunt for a working hyp-untrap.
**v116 result: DSP SURVIVES Go-processing** (no undefined exception) with
resolver NOP-skip, but IPC starves (trap-emulation of every VFP insn) and
playback still EINVAL. DSP log confirms fault was in FPU-init-on-undef:
resolver at SRAM 0x5c0 writes CPACR (trap loop). v117 adds the z3s secure
ABOX-GIC SMC init (exynos-s2mpu.c: SMC_CMD_REG=-101 SFR writes PRIMASK/
GICD_CTRL/GICC_CTRL before DSP release) and removes the NOP patch so the
real FPU-init path runs in secure state. Built
`boot-mainline117gic.img` (step76.sh; sha256 `36f019cc…a87b`).
**v116 undef-resolver skip:** Ghidra ARM disasm (CA32=Cortex-A32, works!)
shows DSP undef handler (SRAM 0xbe30) → resolver 0x5c0 which enables FPU
via CPACR write (0x614) — that write itself traps (EL2), looping to the
padding jump. v115's hyp-untrap stub never fired (markers intact, HVBAR
!= 0 on 2100 or trap is TIDCP-class, not TVM/SCTLR). v116 patches resolver
entry to `mov r0,r1; bx lr` (skip trapped insns; FPU ops NOP'd) as a
decisive experiment. Built `boot-mainline116undefskip.img` (step75.sh;
sha256 `e0dc6cbb…cc7d`).
**v115 hyp-untrap (from z3s-mainline-linux):** their S20 Ultra port
(Bentlybro/z3s-mainline-linux, same Calliope+CS35L41) boots the DSP by
(1) SysMMU bypass via fw page-table injection (990-specific; 2100 SMMU
works via driver mappings), (2) secure ABOX-GIC init via EL3 SMC,
(3) AUD TZPC restore SMC, and crucially (4) **hyp_untrap**: patch SRAM
vector 0x14 to a stub clearing HCR.TVM + ERET, because EL1 SCTLR writes
trap to EL2 (HCR.TVM set by LK/hypervisor) and the fw Hyp handler is a
fatal spin. Our 2100 fw: vector 0x14 -> literal 0xbcfc = `b .` spin —
same pattern. Ghidra ARM:LE:32:v7 decodes the fw (CA32 = Cortex-A32;
850 functions in dram.bin). v115 installs the untrap stub at SRAM
0x10000 (free cave) in abox_core_download_firmware, markers at
0x10104/0x10108. Built `boot-mainline115hyp.img` (step74.sh; sha256
`af482279…f2b621`).
**Disassembly attempt (2026-12-07, concluded):** Ghidra 11.4.2 + JDK21
downloaded to /tmp/opencode/ghidra-work and run headless — Xtensa LE/BE
both decode **zero** instructions from calliope_dram.bin (CA32 is Samsung's
proprietary DSP ISA; no public decoder exists in Ghidra/Capstone).
Capstone 6.0.0a11 Xtensa likewise fails. Further RE would require writing
a SLEIGH spec from scratch (no ISA docs) — not feasible here. Onboard
speaker/mic remain blocked on the deterministic DSP dispatch fault;
BT audio-out confirmed working by user. Revisit only with a CA32 decoder
or stock-boot DSP log comparison.
**Disassembly attempt (2026-12-07):** capstone 6.0.0a11 Xtensa installed
(pip --user) but cannot decode this custom CA32 variant beyond trivial
ranges; no Ghidra app on host (only ~/.ghidra config remains, JDK17 only).
Fault VA 0x8005e3cc sits in a 48-byte BSS island (0x5e3c0: words
0,0,-1,-1,0,-1,-1,0,0,0,0,2 — likely thread/queue control blocks with
-1 sentinels) surrounded by zeros; no LE32 xrefs to it or to the
"VSS_init_proc_task created"/"Main init completed" strings anywhere in
the four fw images (PIC-relative literals). DRAM image verified intact
at sampled offsets incl. 0x5e000 region (zeros).
**Update 2026-12-07 (DSP log pulled, /sys/kernel/debug/abox/log-00):**
Core0: clean init → "Main init completed! Go processing!" → VSS tasks →
`ipc_send_debug_info(1, 0x4389e4fe, 0x80033b84)` → immediate
`ipc_send_debug_info(5, 0xffffffff, 0x8005e3cc)` (illegal instruction in
fw padding at DRAM+0x5e3cc; image verified intact at multiple offsets).
Core1 then C2C-overflows (consequence). No prior DSP errors in log.
Audio experiment builds: v107/v108 hang at boot (valid compr pool),
v109 boots (pcmc clocks only, pool skipped), v110 hangs (static pool) —
any valid compr pool hangs this kernel at boot, compr probe code looks
innocent; compr experiment abandoned (not needed for basic playback).
**Update 2026-12-07 (host-side audit, all matching stock):** ext-bin
offsets (incl. the three garbled in live.dts dump), IPC areas, VSS magic,
S2MPU subsystem order (AUD=4, stage2 grant returns 0), sysmmu_aud,
abox_gic, core0/core1 fw nodes, IPC headers (identical files). DSP DRAM
fw verified loaded (head bytes match). Fault fields: exception type 5,
param2=0xffffffff, param3=0x8005e3cc (DRAM VA; fw bytes there are FF
padding — bad jump target from AP-delivered config, or DSP fw thread
init). Next diagnostic: pull DSP slog/dump buffer strings on-device
(abok_slog @0x89a800000 / abox_dump card2 PCM) on a v109 boot, then fix
offline. BT audio-out user-confirmed working meanwhile.
**v109 boots** (pcmc clocks innocent; DSP still faults there). Dynamic
pool allocation was the v107/v108 hang. v110 (`boot-mainline110compr2.img`,
step69.sh, sha256 `431ef088…0b20`): static compr pool at 0xd0000000
(verified-free low-bank RAM) instead of dynamic alloc-ranges.
**v110 also hangs** (static pool): any *valid* compr pool hangs boot;
compr probe code itself is innocent-looking (rmem_vmap+iommu_map).
Compr experiment abandoned — stay on v109 (boots, pcmc clocks in,
compr pool invalid/skipped, DSP still faults 0x8005e3cc). Next diagnostic:
strings from the DSP slog buffer (abox_slog @0x89a800000 via /dev/mem).
**v107 AND v108 both hang at boot** (logo, unreachable) while v106 boots:
common deltas are valid pool allocation + pcmc clocks. v109 A/B
(`boot-mainline109pcmcA.img`, step68.sh, sha256 `b5fc9df6…b6`) = v106 DTS
+ pcmc clocks only, pool left skipped-state. If v109 boots, the pool
allocation hangs (use static-reg pool instead); if it hangs, pcmc clocks
are the culprit. **v107 hung at boot** (stuck on LK test-framebuffer logo, unreachable):
the compr pool's `alloc-ranges` kept stock's 3-cell form, but our
reserved-memory node has #address/#size-cells=2, so it misparsed into a
bogus allocation. v108 fixes alloc-ranges to 4 cells
(`<0x0 0xc0000000 0x0 0x20000000>`); built
`boot-mainline108pcmc2.img` (step67.sh; sha256 `29e94fea…a69ad31`, DTB
`df9be20f…804`). Recovery from v107: hold power, flash v106.
**v107 experiment:** added cp_pcmc/aud_pcmc fixed-clock stand-ins (49.152 MHz)
to the abox node (driver previously logged "pcmc clocks absent, pcmc
disabled") + compr pool 2-cell size fix. Built
`boot-mainline107pcmc.img` (step66.sh; sha256 `cd447e49…dde0`, Image
`8befc9bb…209fc`, DTB `bfc717e1…137f`). Awaiting on-device test: look for
"pcmc initialized" and absence of the 0x8005e3cc fault.
**Update: BT audio-out user-confirmed working (done before, via PipeWire
A2DP bypassing ABOX). Remaining audio work = onboard speaker + mic only,
gated on the abox.c config-send diff review above.**

## 6s. Addendum 2026-12-07: v106 adds compressed RDMA1 + pool

v105 fixed all mux None-routes (0 failures) but DSP still faults
0x8005e3cc at graph start and RDMA0 opens EINVAL. Remaining stock-graph
gap was RDMA1 compr (skipped in v104): added node + `abox-rdma-compr`
reserved pool (size 0x50000, alloc-ranges c0000000/20000000) in v106 DTS.
Calliope fw itself loads from `/mnt/android-data/vendor-files/firmware/`
(not /usr/lib/firmware) — present and running. VSS magic matches stock.
Built `boot-mainline106compr.img` (step65.sh; sha256 `a5941c34…4425`, Image
`77dcffef…ff9b`, DTB `0aa4b08f…20e8`).

## 6r. Addendum 2026-12-07: v105 enum texts kstrdup (root cause of DSP fault)

v104 still faulted DSP 0x8005e3cc at graph start. Root cause found in
`abox_tplg_control_copy_enum_texts()`: it stored `dtexts[i] = string[i].string`
— pointers into the tplg firmware blob, freed by soc-topology after load.
Every mux enum therefore dangled (garbage texts, all "None" routes failing,
DSP graph walking unconnected muxes -> undefined exception). The function's
own error path `kfree()`s each entry, proving heap copies were intended.
Fix: `kstrdup()` each string. This should make mux default routes connect
and the DSP graph walk cleanly. The v102 dapm guard + v103 tolerance stay
as harmless backstops. Built `boot-mainline105enums.img` (step64.sh;
sha256 `9ce2ad94…8942`, Image `784a7f8b…4b0`, same DTB as v104).

## 6q. Addendum 2026-12-07: v104 all stock ABOX DAI nodes (DSP graph)

On v103 the tplg load now survives (tolerated None-routes), but playback
still fails: DSP faults `0x8005e3cc at "Go processing"` ~4 s after boot
tplg completes, then mailbox timeouts wedge opens (EINVAL). Root gap: our
DTS instantiated only RDMA0/WDMA0/UAIF2 of stock's ~50 ABOX children.
v104 DTS (from v96) adds 45 stock nodes verbatim (RDMA2–11 normal,
WDMA1–7, UAIF0/1/3–6, DDMA0–5, DUAL0–7, UDMA rd/wr/debug/dual, DSIF);
compr RDMA1 skipped (needs memory-region pool). UAIF/DSIF clocks point
at the UAIF2 stand-ins; phandle/pinctrl/memory-region props stripped.
Boot-time tplg also confirmed to load from the real rootfs (the -2
filp_open failures are initramfs-stage only; deferred retry succeeds).
Built `boot-mainline104dsp.img` (step63.sh; sha256 `11606b88…08b6`, Image
`1a9c9605…77d2`, DTB `47341b30…6891`).

## 6p. Addendum 2026-12-07: v103 tolerate bad MUX None-route in tplg widget_ready

On v102 the guard held (no panic) but the load aborted: RDMA0_A's garbage
enum texts make `dapm_connect_mux` return -EINVAL, and
`abox_tplg_widget_ready()` propagates `snd_soc_dapm_add_routes()`'s result
for the synthetic MUX "None" route, failing widget creation and the whole
load (-22). Fix: widget_ready logs and tolerates that one route failure.
Built `boot-mainline103tplg2.img` (step62.sh; sha256 `51dbddd4…5bb`, Image
`5df02360…1374f`).

## 6o. Addendum 2026-12-07: v102 tplg panic guard (dapm_connect_mux)

Live `tplg_load` trigger on v101 panicked (user froze, recovered by reboot).
Pstore (`console-ramoops-0`) shows the exact fault: `__pi_strcmp` in
`dapm_connect_mux` (via `match_string`) on a garbage enum-text pointer
(rax pattern contained "None\0Wav..." fragments) during
`abox_tplg_widget_ready -> snd_soc_dapm_add_routes`, right after the
TONEGEN_1KHZ control. One vendor mux widget's enum texts are misparsed by
soc-topology. Also discovered: boot-time tplg probe fails with
`T2S firmware initns filp_open failed: /usr/lib/firmware/abox_tplg.bin: -2`
only because it runs from initramfs stage — the file exists in the real
rootfs, hence the deferred sysfs trigger is the intended load path.
Fix in v102: `dapm_connect_mux()` copies each enum text with
`strncpy_from_kernel_nofault()` (≤256 items, 64-byte buf) and returns
-EINVAL on bad pointers so the route is skipped instead of panicking.
Built `boot-mainline102tplg.img` (step61.sh; sha256 `b3a3d3cb…faabf`, Image
`1929208d…5109`, same DTB). Test: flash, `echo 1 > .../tplg_load`, watch
dmesg for further tplg landmines, then playback/mic tests.

## 6n. Addendum 2026-12-07: v101 SAFE = v97-equivalent (cpufreq removed) — ✅ USER-CONFIRMED BOOTS FINE

**User report 2026-12-07: "booted fine back to how it was v97".** Safe state
restored; this is the current daily image.

v100 hung at boot; user reverted to v97 (boots fine). v101 is the safe
rebuild: cpufreq driver/DT node/config fully removed (verified: no
`t2s-acpm-cpufreq` strings in Image, `CONFIG_CPU_FREQ` unset), scanout
keeps v99 source state (48 Hz not advertised; 60↔120 minimal v97
sequence), DTS = v96 (DTB hash identical to v97's `ea16acd0…325`).
Built `boot-mainline101safe.img` (step60.sh; sha256 `3aace019…cb5`, Image
`6e090e23…aa8c`). Functionally = v97 known-good (120 Hz toggle, brightness
LUT, keys, suspend). cpufreq stays parked until the v100 hang is
diagnosed from pstore (user declined the pstore check for now).

## 6m. Addendum 2026-12-06: v100 cpufreq (build only, NOT booted)

No cpufreq existed before (CPUs at static boot OPPs; only the debugfs
t2s-gov thermal toy). New `t2s_acpm_cpufreq.c` (obj-y, child of acpm_ipc):
3 policies via ACPM DVFS ch5 (A55 id2 cpus0-3, A78 id3 cpus4-6, X1 id4 cpu7),
vendor freq tables from live DT exynos-acme domains baked in
(A55 177k–2.392G ×22, A78/X1 177k–2.99G ×28), schedutil default
(`t2s-v100.fragment`). Written against this tree's 7.3-rc cpufreq API
(`.get(cpu)`, `cpufreq_policy_data` verify, void generic_init — note
generic_init setall()s the policy mask, driver restores the cluster mask
after). t2s-gov debugfs left off (would fight cpufreq for set_rate).
Built `boot-mainline100cpufreq.img` (step59.sh; sha256 `a22fd67e…968c`,
Image `aa900aa0…8840`, DTB `ef5f9119…f596`). Test after flash:
`/sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq` should move
with load; `scaling_driver` = t2s-acpm-cpufreq.

**v100 HANGS ON BOOT (user report 2026-12-06):** stuck at ~6 s "loading",
then unreachable (no route to host; USB gadget enumerated but no network).
Cause not yet isolated — suspects: cpufreq registration/governor start
deadlocking on ACPM DVFS, or a userspace unit blocked (brcmfmac pcie -2
seen on console). Recovery: hold power to reboot, flash v97
(`boot-mainline97hzfix.img`, known-good). After v97 boots, read
`/sys/fs/pstore/console-ramoops-0` — the v100 tail may survive there and
show the hang point. cpufreq retry needs deferred registration +
breadcrumb logging; do not reflash v100 until diagnosed.

## 6k. Addendum 2026-12-06: v98 adds 48 Hz mode (build only, NOT booted)

Vendor unbound2 fps tables (HS mode): 48HS differs from 60HS in exactly two
registers — AOR (`F2 00`: 0x03 vs 0x00) and VFP_FQ_LOW (`F2 0B`: {0E,50} vs
{09,90}); fps reg 0x60, VFP_FQ_HIGH (`F2 06`={00,10}), TE frame sel (0xB9=09),
SRC_AMP (F6=81) and OSC/AID/LTPS are HS-mode constants LK already set.
Scanout driver: third advertised mode (60-mode clock ×4/5+100 so computed
vrefresh rounds to 48), bucketing now 120/60/48, refresh work sends
F0 unlock, 0x60, AOR, VFP_LOW, VFP_HIGH, F7 0F, F0 lock (generic ≤4-byte
DSIM long-write helper). Gamma per-fps rows still not replayed (60/120
worked without). Suspend/wake via power key also user-confirmed working.
Built `boot-mainline98hz48.img` (step57.sh; sha256 `c460365a…ab`, Image
`e1e5814a…f9ed`, same DTB as v96/v97).

## 6j. Addendum 2026-12-06: v97 DSIM region sharing (v96 refresh silently off) — ✅ 120 Hz CONFIRMED WORKING

**User report + verified on device:** testufo peaks >115 Hz; dmesg
`panel refresh -> 120 Hz (want 120) ret 0`; TE counter measured **120.5 Hz**
(DECON HW_TE_CNT +241/2 s) with KMS mode `1080x2400: 120`. GNOME Settings
refresh toggle (60/120) works end-to-end: mutter modeset → scanout driver
queues refresh work → vendor DCS sequence (F0 unlock, 0x60, F7, F0 lock) →
panel TE rate follows. Wallpaper glitch from v96 is gone (it was mutter
modesetting against a secretly-60 Hz panel).

On v96: GNOME commits the 120 mode (clock 446166 in dri state) but panel TE
stays 60 Hz and testufo reads 60. dmesg root cause:
`exynos2100-scanout: error -16: can't request region [mem 0x19ec0000-...]`
— the backlight driver had already claimed the DSIM region via its DT node,
so scanout's `devm_ioremap_resource` failed and `x->dsim == NULL` disabled
refresh switching silently. Fix: both drivers plain-`ioremap()` the shared
DSIM window (backlight also gains a devm unregister action; scanout iounmaps
in remove after cancelling refresh work). Wallpaper glitch at "120" on v96
was mutter modesetting against a still-60 Hz panel; retest on v97.
Built `boot-mainline97hzfix.img` (step56.sh; sha256 `a3a959d3…31b18`, Image
`666f45bc…c52044`).

## 6i. Addendum 2026-12-06: v96 60/120 Hz toggle (build only, NOT booted)

Panel currently runs 60 Hz (DECON HW_TE_CNT +120/2 s measured on hardware).
`exynos2100_scanout.c`: connector now advertises 1080x2400@60 (preferred) +
1080x2400@120 (same timings, 2x clock; this kernel's drm_display_mode has no
vrefresh field, `drm_mode_vrefresh()` computes it) so GNOME Settings →
Displays → Refresh Rate offers both. On modeset, pipe `enable()`/`update()`
queue a work item sending the vendor `s6e3fab_set_vrefresh` DCS sequence
(long F0 5A5A, short-param 0x60 = 0x20 for 120 / 0x00 for 60, short F7 0F,
long F0 A5A5) via a new DSIM reg (index 2) on the scanout DT node (v96 DTS).
GNOME uses card2/scanout (verified via gnome-shell fds), so modes show up.
Unverified risks: frame transfer fitting in the 120 Hz TE window at LK's
DSIM link rate; DSIM command race with the backlight driver (rare).
Built `boot-mainline96hz.img` (step55.sh; sha256 `393978b5…c2c`, Image
`4f1990d7…9f6`, DTB `ea16acd0…325`).

## 6h. Addendum 2026-12-06: v95 DBV is 11-bit; vendor DBV LUT — ✅ USER-CONFIRMED WORKING

**User report (2026-12-06, on v95): "YES FUCKING FINALLY OK SLIDER PERFFFFF".**
Slider now behaves: monotonic dark→bright, floor dim-but-readable, max bright.
This closes the brightness saga (v88 no backlight → v90 LE 1-byte low-end →
v91 nits LUT → v92 raw knob → v93 linear+floor → v94 BE → v95 11-bit LUT).

**THE FIX (for the next agent):** panel brightness on this phone =
`WRDISBV (0x51)` as a DCS long write `[0x51, DBV[15:8], DBV[7:0]]`
**big-endian, 11-bit DBV** (panel masks everything above `0x7ff`).
Slider 0..255 maps through the vendor DBV table
(`kernel/.../panel/s6e3fab/s6e3fab_unbound2_a3_s0_panel.h`:
`unbound2_a3_s0_brt_table` rows 0..255, DBV 0x008..0x7ff), baked as
`t2s_dbv_lut[256]` in `t2s_s6e3fab_bl.c`. Gotchas that wasted hours:
(1) a 1-byte write leaves the other byte at LK's init value;
(2) little-endian packing byte-swaps every value → non-monotonic slider;
(3) any linear map to 0x7fff wraps at 0x800 → `0x2000` reads as fully off;
(4) the vendor `lum_tbl` is *nits*, not DBV — do not use it as a DBV LUT;
(5) vendor comment claiming WRDISBV is LE is wrong for this DDIC.
Gamma stays at LK's set (stock switches gamma per row; DBV curve alone
was enough for a good slider). `raw_dbv` debugfs knob kept for calibration.

Raw sweep in true DBV (BE): 0x008..0x7ff monotonically brighter every step
(user-confirmed), then **0x2000 = off**, 0x7fff = bright, slider128
(0x40bf) = dimmer. Fits one model: the DDIC masks DBV to 11 bits
(`effective = dbv & 0x7ff`) - which also retro-explains every earlier
confusing sweep. Vendor's table tops out at 0x7ff for this reason.
`t2s_s6e3fab_bl.c` now uses the vendor DBV table directly
(`unbound2_a3_s0_brt_table` rows 0..255, 0x008..0x7ff, monotonic) as the
slider LUT. Row 0 (0x08) is dim but visible (not fully off), satisfying
the never-black requirement. Linear-to-0x7fff mapping dropped.
Built `boot-mainline95lut.img` (step54.sh; sha256 `c430c087…b18f`, Image
`4c740ddd…b3bd`).

## 6g. Addendum 2026-12-06: v94 WRDISBV is big-endian (root cause found)

ABAB raw test (values back-to-back, order-independent): perceived order
0x0100 < 0x0ff0 < 0x03fc. Probe 0x0080 = fully black, 0x01ff = bright.
Only consistent format: **WRDISBV parameters are big-endian** - 1st = DBV[15:8]
(15-bit, masked), 2nd = DBV[7:0]. v90–v93 sent [0x51, lo, hi], so the panel
byte-swapped every value: that is the non-monotonic slider. LK init
[0x51,0xff,0x7f] is max under either order, hiding it; the vendor comment
claiming LE is wrong for this DDIC. Fix: send [0x51, hi, lo] (both the
slider path and raw_dbv). Linear+floor mapping unchanged.
Built `boot-mainline94be.img` (step53.sh; sha256 `28c7de98…0b92`, Image
`c7b136ef…7925`).

## 6f. Addendum 2026-12-06: v93 slider = linear + floor

Raw sweep (0x7fff bright, 0x4000 dim, 0x1000 dimmer, 0x400 dark) shows the
panel responds smoothly across the range; earlier slider observations were
inconsistent and the OneUI nits LUT did not reflect this DDIC. User asked to
just fix it. `t2s_s6e3fab_bl.c`: LUT dropped,
`dbv = 0x100 + (0x7fff - 0x100) * br / 255` - same linear feel as v90 (user
validated) with slider 0 = 0x100 (dim but readable, never black) and 255 =
0x7fff. `raw_dbv` debugfs knob kept. Verified nothing overwrites sysfs
writes (gsd-power absent, brightness stayed at the written value).
Built `boot-mainline93slider.img` (step52.sh; sha256 `f4953f11…a3c3`, Image
`7c76cab3…817e`, same DTB).

## 6e. Addendum 2026-12-06: v92 raw DBV calibration

User report on v91: at 0% (slider 2 = DBV 0xc5 by the LUT) the panel still
looks bright - the DDIC's real response at low DBV does not follow the
luminance table (possible clamp). No way to measure the screen from the host:
the sensorhub ALS is present in DT but has no IIO channels
(`waiting_for_supplier`). `t2s_s6e3fab_bl.c` gains
`/sys/kernel/debug/t2s-bl/raw_dbv` (rw, 0..0x7fff) which writes WRDISBV
directly (bypassing the LUT) and logs each value; `last_br` is invalidated so
the slider re-sends afterwards. Built `boot-mainline92cal.img` (step51.sh;
sha256 `ac879910…0308`, Image `8b06cca6…c5f9`). Calibrate by sweeping raw
values while watching the screen, then bake the final curve into the LUT.

## 6d. Addendum 2026-12-06: v91 OneUI slider curve

User confirmed v90 fixed the low end, then asked for OneUI's slider 1:1 with a
visible floor (screen must never go fully off). `t2s_s6e3fab_bl.c` now maps
0..255 through a 256-entry LUT generated from the panel's own luminance table
(vendor `unbound2_a3_s0_lum_tbl`, normal range 2..500 nits):
`dbv = round(0x7fff * lum[i] / 500)`. Slider 0 = 0x0083 (2-nit floor),
128 = 0x2d0e, 255 = 0x7fff. OneUI's gamma engine is still not ported - this
matches its slider curve, not its per-level gamma.
Built `boot-mainline91oneui.img` (step50.sh; sha256 `c8ff8dd8…e485`, Image
`7406da44…79b6`, same DTB as v89/v90).

## 6c. Addendum 2026-12-06: v90 backlight low end + power key = suspend

- On the phone (v89 flashed, verified over ssh): `nproc` 8, `/dev/dri/card0..2`
  + `renderD128`, GDM can start. Power key reaches logind.
- Power key now SUSPENDS: `/etc/systemd/logind.conf.d/10-powerkey.conf`
  `[Login] HandlePowerKey=suspend`, logind restarted. Userspace-only change,
  no rebuild. `mem_sleep` default is `deep` (PSCI SYSTEM_SUSPEND). Wake path
  untested; if it does not wake, hold power ~10 s to force reboot.
- Brightness: OneUI's low end comes from a per-brightness gamma/dimming engine
  (vendor `panel/s6e3fab` + `dimming.c`), too large to port. But WRDISBV (0x51)
  is 15-bit and LK leaves it at 0x7fff; the old driver wrote only the low byte,
  so the panel sat at 0x7fXX and barely dimmed. `t2s_s6e3fab_bl.c` now sends a
  DCS long write `[0x51, lo, hi]` with `dbv = br * 0x80` (1 -> 0x0080 ~ OneUI
  floor region, 255 -> 0x7f80). Never brighter than before under either
  register interpretation.
- Built `boot-mainline90dim.img` (step49.sh; sha256 `147c2ba5…3d94`, Image
  `c610d52a…165e`, same DTB `225ad714…9960` as v89).

## 6b. Addendum 2026-12-06: v89 = v88 + DRM/GPU + 8 CPUs (build only, NOT booted)

User report: v88 booted, power button works (one press = poweroff, i.e. logind is
running), but no graphical login and `nproc` = 1. Verified over ssh
(root@192.168.1.66): `/proc/cmdline` has `maxcpus=1`, no `/dev/dri`, no
`/sys/class/drm`, gdm.service active but logs "does not have a primary GPU".
Cause: v88 inherits v84's no-DRM fragment and v87's `maxcpus=1`.

Built `boot-mainline89drm.img` (step48.sh; sha256 `dbc12c75…3728`, Image
`bd8fde40…a507`, DTB `225ad714…9960`) from
`exynos2100-t2s-firstlight-v89.dts`:
- `maxcpus=1` removed (park patch 0005 stays as the CPU_OFF safety net).
- `t2s-v84-nodrm.fragment` no longer merged: DRM, Panfrost and the exynos2100
  scanout driver are back (checks: DRM/PANFROST/SCANOUT =y, scanout string in
  Image). GDM/Wayland sessions (`gnome-mali`, `plasma-mali`) get `/dev/dri`.
- v88 keys + DSIM-DCS backlight unchanged; the scanout driver never touches DSIM.
- `boot-mainline88bl.img` remains the no-DRM / kexec-safe fallback.

## 7. Addendum 2026-12-06: v88 keys + brightness (build only, NOT yet booted)

Built `boot-mainline88bl.img` (step47.sh, HOST_BUILD=1; sha256
`0dfa3167…48876`, Image `79c4783c…3056`) from `exynos2100-t2s-firstlight-v88.dts`
= v87 + the following. NOT flashed or booted by the agent; needs on-device test.

- **Power key (new):** `t2s_s2mps23_keys.c` (`t2s,s2mps23-keys`, child of
  acpm_ipc). The button is S2MPS23 PWRON behind ACPM (ch2, type 1, STATUS1
  0x0e bit0) — same read as the working XNU port
  (`s21xnu-linux-mesa/xnu/patches/0125-s21-keys.sh`). 50 ms poll, 2-sample
  debounce, reports `KEY_POWER` as input device `t2s-s2mps23-pwrkey`.
  Errors keep the last state and retry (no permanent disable).
- **Volume keys:** were already in the DTS as `gpio-keys-polled`
  (gpa0-3 = up, gpa0-4 = down, active-low, `KEYBOARD_GPIO_POLLED=y`);
  v88 adds the stock `debounce-interval = <15>`. Unverified on hardware —
  test with `evtest`. No `wakeup-source` (the polled driver rejects it).
- **Brightness (new):** `t2s_s6e3fab_bl.c` (`t2s,s6e3fab-backlight`, DSIM
  0x19ec0000). This AMOLED has no PWM backlight; brightness is DCS 0x51 to
  the DDIC (vendor `panel-samsung-s6e3fab.c:s6e3fab_set_light`). The driver
  programs only DSIM command registers (PKT_GO_EN/PKTHDR/FIFO status),
  refuses video mode, all waits bounded. Control via
  `/sys/class/backlight/s6e3fab-bl/brightness` (0..255, default 255 = LK
  state; nothing is written at probe). XNU has no brightness either (its
  display-off just paints black), so there was nothing to port there.
- Config: `t2s-v88.fragment` adds `CONFIG_BACKLIGHT_CLASS_DEVICE=y`.
- On-device test order: flash, `evtest` volume + power, then
  `echo 128 > /sys/class/backlight/s6e3fab-bl/brightness`.
  Caveat: `KEY_POWER` goes to logind like any power button; if suspend
  misbehaves, set `HandlePowerKey=poweroff` (or `ignore`) in logind.conf.

## 8. Notes

- Downstream SM-G996B kernel source (drivers, `exynos-reboot.c`, ACPM/PMIC code) is the reference for the power-off work.
- Keep `RTC_SYSTOHC` off until RTC write behaviour is fully characterised.

## 9. Perf pass (2026-12-14 late): synchronous DVFS + GPU raise + Firefox prefs

- **CPU DVFS corruption fixed**: v2/v3 step-worker pipelined FREQ_REQs
  every 2ms into ACPM ch5 while firmware was still ramping voltage/PLL.
  v4 is synchronous (vendor exynos-acme shape): one set_rate under mutex,
  >=5ms settle before return/next request, transition_latency=5ms,
  cmd[3]=0 (patch 0008; mainline used ktime), boost OPPs above stock caps
  (2210/2808/2912) excluded. Ondemand soak (100s of transitions, load
  ~6) stable, temps 54-64C. Default governor ondemand applies at driver
  registration; t2s-cpufreq.service now only caps ceilings
  (little 1560, mid 2288, big 2608 MHz) — caps keep sustained Shorts
  scrolling smooth (little cluster otherwise pins at 2210 and soaks).
- **GPU one-shot raise**: ACPM id11 set_rate 585 MHz at cpufreq module
  init (firmware owns ECT ASV voltage; get_rate readback stays stale
  130 MHz on E2100 as with CPU). Was at 130 MHz idle step from LK.
  Full GPU DVFS (devfreq + OPP table) is future work.
- **Firefox** (rootfs-shipped autoconfig mozilla.cfg):
  media.av1.enabled=false (VP9 fallback; no HW decode on mainline
  E2100 — software AV1 was the Shorts bottleneck),
  gfx.webrender.layer-compositor=true.
- User-verified: Shorts scroll "almost smooth" after caps (was
  progressively laggier from little-cluster heat soak at uncapped max).

## 10. Flicker fix + profile TUI (2026-12-14 late)

- **Mission Center black strobe fixed (again, properly)**: the earlier
  queue fix was single-deep (pend_next) — a 3rd rapid flip fired the
  queued flip's event before display, same buffer-age corruption class.
  Scanout now has a list queue (cap 16, events fire only at actual
  display, in order). Patch: `kernel/patches/0200-scanout-pendlist.patch`
  (applies after 0100). User-verified: flicker gone in Mission Center.
- **GPU debugfs knob**: `/sys/kernel/debug/t2s-cpufreq/gpu_rate`
  (read=get_rate id11 [stale on E2100], write=Hz synchronous ACPM set).
- **`t2s-profile` TUI** (`tools/t2s-profile`, pushroot installs to
  /usr/local/bin): Saver (userspace low fixed, GPU 221MHz, 0.5A charge
  cap) / Balanced (ondemand capped, GPU 585, PD) / Performance
  (performance governor at stock caps, GPU 858, PD max) / Auto
  (load-based balanced<->performance). Charging via
  max77705-charger input_current_limit (saver 0.5A ≈ 4-5W, default
  2.025A ≈ 17-18W PD).

## 11. Proper DVFS (2026-12-14 late): schedutil + GPU devfreq-via-ACPM-clk

- CPU: schedutil is now kernel default governor (CONFIG_CPU_FREQ_DEFAULT_GOV_SCHEDUTIL).
  Synchronous ACPM transitions (v4) soak clean under schedutil (the old
  corruption was the 2ms step-worker pipelining, see section 9).
  t2s-cpufreq.service keeps only the scaling_max_freq ceilings
  (1560/2288/2608) against heat soak; no fixed setspeed any more.
- GPU: new clk-t2s-acpm-gpu provider (ACPM id11 set_rate, cached
  recalc — get_rate is stale on E2100) + operating-points-v2 table
  (130..858MHz stock steps) on the panfrost node -> panfrost devfreq
  registers. simple_ondemand transitions mid-scroll caused flicker
  (transition latency stalls), so the service pins the **userspace**
  governor at 585 MHz; profiles switch it explicitly (221/585/858).
- **t2s-profile TUI** (`tools/t2s-profile`, pushroot installs to
  /usr/local/bin, run with sudo): Saver (userspace low fixed freqs,
  GPU 221MHz, charge cap 0.5A) / Balanced (schedutil capped, GPU 585,
  PD) / Performance (performance governor at stock caps, GPU 858, PD)
  / Auto (load-based balanced<->performance). Charging via
  max77705 input_current_limit (0.5A saver ≈4-5W, default 2.025A
  ≈17-18W PD contract max).

## 12. Schedutil regression: back to ondemand default (2026-12-14 late)

- User-verified: Mission Center/Shorts black flicker returns under
  schedutil even with GPU pinned (userspace governor, 585 MHz, zero
  GPU transitions in trans_stat during flicker -> GPU exonerated).
  Switching CPU governor schedutil->ondemand live at 18:15 removed
  the flicker immediately.
- Prime suspect was transition+log flood, not the governor math:
  schedutil produced ~125 ACPM DVFS transfers/s (~18.7k kernel log
  lines in 4 min; each transfer dev_info-logged in exynos-acpm.c),
  vs ~3/s under ondemand. Printk/thread stalls plausibly starve
  scanout latch completion -> queue pressure -> premature events.
- Fixes: (a) t2s-cpufreq.service now forces ondemand at boot
  (effective on current kernels, no flash needed); (b) kernel
  fragment default back to CONFIG_CPU_FREQ_DEFAULT_GOV_ONDEMAND
  (schedutil stays compiled in for manual testing);
  (c) exynos-acpm.c per-transfer dev_info -> dev_dbg (both trees'
  0100 patch +line patched; timeout dev_err kept) - takes effect
  on next kernel build. Schedutil may be retestable after (c).
- t2s-profile Balanced governor back to ondemand.
- NOTE pre-existing divergence flagged, not fixed here:
  s21/kernel/patches/0100-t2s-intree.patch (189337 lines) differs
  from repo copy (204585 lines). Phone images build from s21 tree;
  resync needs its own verification pass.

## 13. Schedutil restored: log flood was the flicker trigger (2026-12-14 late)

- After the exynos-acpm per-transfer log silence (section 12) and
  flashing kernel #503, A/B test: ondemand flicker-free, then live
  switch to schedutil - user-verified NO flicker under Shorts +
  Mission Center, with GPU userspace @585MHz throughout and
  `dmesg | grep -c "buffer xfer"` == 0 under schedutil load.
  Conclusion: the ~125 lines/s printk flood from the ACPM driver
  (not schedutil transition rate, not GPU) was stalling the
  compositor/scanout path into premature flip events.
- Schedutil is therefore the shipped default again: service forces
  schedutil at boot (effective on kernel #503 immediately),
  fragment default back to CONFIG_CPU_FREQ_DEFAULT_GOV_SCHEDUTIL
  (next kernel build), t2s-profile Balanced -> schedutil.
  scaling_max_freq ceilings (1560/2288/2608 policy maxes) retained
  against heat soak. No flash needed for the service-level default.

## 14. Fingerprint stage-1 (2026-12-15): driver ported, SPI parked on CMU_PERIC0

- Ported stock kernel fingerprint driver (qbt2000_common + qbtspi,
  drivers/fingerprint/) to mainline APIs (gpiod, regulator, no
  sysfs/boost/debug-timer, non-secure path always). LDO24 regulator
  added to t2s_s2mps23_ldo25 driver (ctrl 0x5c, VDD_BTP_1P8).
  DT: qbt2000 platform node (IPC=gpa1-3, WUHB=gpa1-1, btp-supply=LDO24,
  pinctrl power groups), USI2 wrapper + SPI2 + qbtspi child (all three
  currently status=disabled, see below).
- Verified: driver probes clean, /dev/qbt2000_fd+_ipc created,
  POWER_CONTROL toggles LDO24 (ACPM), GET_MODELINFO (DT string),
  ENABLE_WUHB/IPC ioctls OK. No finger events: sensor MCU needs SPI
  init (firmware load) which only HAL/TZ do on stock.
- **SPI2 enable hangs boot** (even USI2 wrapper alone): exynos-usi
  probe reads USI block registers on a gated ipclk. LK leaves USI2
  clocks gated (TZ owns this SPI on stock; CONFIG_FINGERPRINT_SECURE=y
  disables qbtspi entirely in stock kernel). Bisect-confirmed:
  all-disabled boots clean, wrapper-only hangs.
- CMU_PERIC0 ungating blocked on identification: vendor clocks are
  CAL-firmware mediated (no offsets in source). E8895 map does not
  transfer (mux read at +0x10b0 and gate-page dump hang the SoC;
  only +0x20bc read sane: 0x200000). Sysreg offset 0x14 for USI2 is
  confirmed correct by stock DT pattern (sequential per-USI).
- Next: identify CMU_PERIC0 base/gates for USI02 from stock DTB
  clock-controller windows, or accept SPI parked. Phone modules:
  qbt2000_common/qbt2000_spidev loaded via t2s-audio.service insmods
  (pushroot installs), LDO24 builtin in kernel image.
  - Bisect update: wrapper-only build also hangs (exynos-usi probe
    reads USI_CON on gated ipclk). Direct USI_CON read (0x105900c4)
    hangs the SoC: USI2 clock is definitively gated at mainline boot.
    Gate-page reads at assumed CMU_PERIC0 base 0x10400000 all return
    0x200000 (uninformative); mux-page reads hang. E2100 PERIC0
    register map is CAL-firmware-owned, not in any available source
    (E990 LKML series maps do not transfer). SPI parked until the
    USI02 gate/mux/div identification is solved from TRM/dumps.
  - Bisect update 2: wrapper-only build also hangs -> definitive:
    USI2 ipclk gated at mainline boot (direct USI_CON read hangs).
    Candidate base 0x10400000 (E8895/E990 pattern) gate-page reads
    all return 0x200000 uniformly (bus-default, not real gates);
    mux/div page reads hang. E2100 PERIC0 mux/div are CAL-firmware
    internal (HWACG table has only UMUX_BUS + per-USI QCH gates).
    Ungating needs a Samsung CAL SMC client or TRM register map
    (neither available in tree). Stage-1a driver retained; SPI2
    stays disabled in DT.
  - Bisect update 3: CMU_PERIC0 @0x10400000 confirmed via cmucal-sfr.c
    (E2100 map). USI02 path reads: mux 0x100c=1, div 0x180c=0,
    RSTNSYNC gate 0x20c4, QCH 0x302c=0x3f0002 (expired). Writes to
    QCH/RSTNSYNC gates succeed (readback holds 0x3f0003/0x300000)
    but USI_CON still hangs. CMU_TOP IP0 mux sel=2 (PLL_SHARED2_D2,
    likely dead parent) vs OSC parent available. **Write to
    sysreg_peri+0x14 (USI2 SW_CONF) hangs the SoC** (gated sub-block;
    +0x24 hsi2c8 works). SW_CONF regs are write-only (reads hang).
    Further progress needs CAL-clock programming (cmucal-vclk tables
    are in-tree at drivers/soc/samsung/cal-if/exynos2100/) or TRM.
  - Bisect update 4 (final): with QCH_CMU_PERIC0 (0x3010), RSTNSYNC
    BUSP (0x20b4) and USI02 (0x20c4) all forced manual-on and held,
    writel to sysreg_peri+0x14 still hangs instantly. The USI2
    SW_CONF slice is gated by a CAL-owned element with no AP-visible
    register found after ~20 probe cycles (each wrong guess = SoC
    hang). Full E2100 PERIC0 map is in-tree at
    drivers/soc/samsung/cal-if/exynos2100/cmucal-sfr.c (mux 0x100c,
    div 0x180c, RSTNSYNC 0x20c4, QCH 0x302c) for a future CAL-client
    implementation. Fingerprint SPI parked; stage-1a (events/power
    driver, LDO24) retained and harmless.
  - Bisect update 5 (2026-12-15, session resume): full CMU_PERIC0
    clock chain forced from a probe module, all readback-verified:
    QCH manual-on (CMU 0x3010, USI02_USI 0x302c, USI02_I2C 0x3028,
    SYSREG 0x3064, expire=0x3FF), RSTNSYNC gates manual (BUSP
    0x20b4, USI02_USI 0x20c4, SYSREG 0x20e4, TOP0 IPCLK_9 0x2044,
    PCLK_9 0x2074), CMU_BUS0 LHS_AXI_P_PERIC0 QCH 0x3030 forced,
    USI02 mux sel=0 (OSC_PERIC0 direct, bypassing CMU_TOP IP0),
    div=/1. sysreg_peri+0x14 (USI2 SW_CONF) writel STILL hangs
    the SoC at fabric level (isolated kthread on CPU0 also locks
    the system). TZASC fail-info SMC query from EL1 works
    (CHECK_CH_NUM ret=0, GET ret=0x1EED; baseline intr_stat has
    no STAT bit) - no SMC exists to program TZASC regions or
    enable secure clocks (only fail-info queries; SMC_CMD_SMU
    is FMP-only). Conclusion: USI2/sysreg slice is TZASC-guarded
    (TZ owns the fingerprint SPI on stock, CONFIG_FINGERPRINT_
    SECURE=y disables qbtspi in the AP kernel entirely), and
    matching runs in a TZ trustlet regardless. Fingerprint
    parked PERMANENTLY at stage-1a (power/event ioctls work);
    no further AP-side attempts justified.

### NFC session 2026-12-15 (working: tag detection end-to-end)

PN547 (SN110U) on hsi2c@105b0000 via mainline nxp-nci-i2c now fully
works: CORE_RESET/INIT, stock RF config blocks, RF_DISCOVER_MAP,
START_POLL -> targets found (verified ISO14443A, 7-byte UID).
Patch series (apply after 0100, glob order):
- 0300 nxp-nci i2c: VEN delay 300ms (PN547 cold boot >200ms) +
  header-read retries in fw/nci read paths. Also fixes the probe
  "-121" red herring: that was a synthetic COLD-mode IRQ return
  (-EREMOTEIO) in the IRQ thread poisoning hard_fault forever;
  COLD now returns -ENXIO (ignored) and set_mode(NCI/FW) clears
  hard_fault.
- 0301 nxp-nci core post_setup: register FW_CFG rsp handler in
  prop_ops (was core_ops, never dispatched); append stock
  libnfc-nxp_RF.conf BLK_21 (A00A SYSTEM_CLOCK_CFG + A088);
  A044/A062 via raw frames (nci_set_config truncates u16 id).
  NOTE: runtime SET_CONFIG of A003/A004/A020/A026 (clock/DPLL)
  is REJECTED (status 0x5) on SN110U and FW_CFG 0xF28
  clk_type=1 is rejected (-EPROTO) - clock config is
  factory/EEPROM only (Samsung HAL writes A020/A026 only
  during fw-download-time apply). Removed from post_setup.
- 0302 nci core: PN547 sends TWO CORE_RESET_NTFs; second one
  completed the INIT request early and shifted every following
  completion by one (intermittent DEV_UP -ETIMEDOUT). Guard:
  NCI_RESET_NTF_WAIT flag set in nci_reset_req, handler
  completes only on first NTF.
- 0303 s2mpu: ratelimited clk_req transition logging.
DT fixes (m43 DTS):
- nfc-clk-req-gpios third cell was IRQ_TYPE_EDGE_BOTH; the cell
  is GPIO flags, bit0 set ACTIVE_LOW -> clk_req inverted
  (clock off exactly when chip requests it). Now
  GPIO_ACTIVE_HIGH.
- gpa4-1 had NO pinmux group (GPIO UNCLAIMED): added stock
  nfc_clk_req group (function 2 = EINT, pud pull-down) under
  pinctrl_cmgpeint (14ec0000; gpa4 does NOT live in peric0
  pinctrl) and referenced it from pn544 node. Without this
  the RF PLL never locked (NTF 0x121 every discovery cycle).
- CMU_VTS reg size 0x3000 -> 0x4000 (pending mic-session sync).
Clock facts: OSC_NFC = PMU CLKOUT1 (PMU+0xA0C, SEL=TCXO=0,
ENABLE bit0 active-low=0=on), gated by clk_req in
exynos-s2mpu (stock pn547_wake_irq_handler logic). RESET_NTF
config_status=0x1 appears normal for this FW. Verification:
DEV_UP/DOWN cycles clean (0 request timeouts), START_POLL ->
GET_TARGET returns ISO14443A target, 0 PLL-unlock NTFs.
  - Repo audit 2026-12-15: clean-clone application of all patches
    (0001-0008, 0100, 0200, 0300-0303) + kernel/drivers copies
    reproduces the s21 build tree content exactly (0100 line-count
    divergence vs s21's copy is context/formatting only). Two
    build.sh bugs fixed: unescaped $(CONFIG_T2S_QBT2000) in the
    inner heredoc mangled the fingerprint Makefile line on clean
    builds (obj- += ...), and missing Kconfig help text.
    Note: 0100's drivers/cpufreq/t2s_acpm_cpufreq.c is stale -
    build.sh cp overwrites it from kernel/drivers/cpufreq/ every
    build (final content identical).
  - Bisect update 6 (2026-12-15): proper clk-driver path built and
    tested. Root causes of earlier SPI2 boot hangs found: (1) no
    CONFIG_EXYNOS_ARM64_COMMON_CLK in config (driver never compiled),
    (2) no cmu_peric0 DT node, (3) stock 2200-layout gate offsets in
    peric0_clk_regs hang the probe on 2100 hw (offset 0x2000 TZPC
    gate read stalls the fabric - pinpointed via probe-module
    one-at-a-time reads with on-disk markers). Fix (patch 0304):
    enable samsung common clk, add cmu_peric0 node, USI02 mux/div/
    gates with 2100 cmucal offsets (oscclk parents, no CMU_TOP),
    SYSREG pclk CLK_IS_CRITICAL, 2100-only clk_regs list. Peric0
    clocks now register cleanly at boot. BUT enabling spi2 still
    hangs at exynos-usi probe: regmap SW_CONF write to
    sysreg_peri+0x14 stalls the fabric even with every clock in
    the chain prepared via the clk framework (NFC slice +0x1c
    writes fine). Conclusion: the USI2 SW_CONF slice is
    secure-guarded (per-register security, consistent with TZ
    owning fingerprint SPI); no AP-side path exists. spi2 DT
    stays disabled; clk groundwork retained. Fingerprint remains
    parked at stage-1a.
  - Bisect update 7 (2026-12-15): spi2-enabled builds hang at boot
    in every configuration (clk-driver manual gates, auto gates,
    probe-module forced QCH/RSTNSYNC/BUS0/SYSREG/IPCLK9/PCLK9,
    wrapper-only and wrapper+spi). Discriminating probe test:
    sysreg_peri+0x1c (NFC slice) write returns fine in the same
    boot where +0x14 (USI2 slice) stalls the fabric permanently.
    SMC_CMD_REG EL3 SFR access works for whitelisted ranges
    (0x19C20000 ret=0) but rejects sysreg addresses (-2). The
    USI2 SW_CONF slice is secure-guarded at register level; TZ
    owns fingerprint SPI (stock CONFIG_FINGERPRINT_SECURE=y).
    No AP-side path remains that does not require the Samsung
    TEE stack (Kinibi/tzdev trustlet loading + HAL userspace).
    spi2 stays disabled in DT; peric0 clocks remain registered.
  - Bisect update 8 (2026-12-15): TEE route opened. Ported stock
    tzdev (TEEGris client, ~14k lines) to mainline 7.3-rc5
    (class_create, sha2-only crypto header, freezer API removal,
    cpus_read_lock, ktime_get_real_ts64, pin_user_pages_remote
    signature, vm_flags_set/clear, unexported-symbol replacements,
    MODULE_IMPORT_NS removal). Verified on hardware: module loads,
    EL3 SMC handshake completes (version/sysconf/iwio/iwsock all
    init clean), /dev/tzdev + tziwshmem + tziwsock appear, IWI
    event/panic IRQs (SPI 868/869 via new teegris DT node) work.
    Key fixes: CONFIG_TZDEV_SK_MULTICORE=y (stock; single-aux-
    channel mutex deadlocks against EL3 during SOCKET_EVENTS
    connect) and IWI DT-index mode (EVENT=0/PANIC=1 + node).
    Next: deploy FINGER trustlet (vendor/tee/...46494e474502)
    via tzdaemon, then HAL service. Patch 0305 + sources in
    kernel/drivers/misc/tzdev/.
  - Bisect update 9 (2026-12-15): TEEC client path proven with our
    own glibc client (tools/teecprobe.c) using exact libteecl flow:
    open /dev/tzdev, iwd setsockopt (SOL_IWD/MAX_MSG=256), connect
    root_task, InitializeContext serial 0. Earlier hangs were probe
    bugs (RECV_MSG takes tz_msghdr not tz_uiwsock_data; serial must
    start at 0), NOT a cred-hash wall at root_task. PREPARE+OPEN of
    EL3-resident TAs succeeds from our client (verified). File-based
    trustlets (FINGER, GATEKEEPER, driver TAs) still rejected at
    PREPARE with TEEC_ERROR_SECURITY in our environment -- including
    stock tzts_daemon's own driver-TA prepares -- while stripped
    images give BAD_FORMAT, so EL3 format parsing is fine and the
    gate is signature/policy/registration: tzdaemon's container
    registration invoke to its EL3 agent never replies here (45s+),
    unlike stock. Cred-stamp experiments (tzdev_stamp_mode param:
    stamp stock fp-HAL sha256 + uid1000 for non-tzdaemon clients)
    did not lift the gate. Binder enabled in kernel
    (CONFIG_ANDROID_BINDER_IPC, binder/hwbinder/vndbinder);
    hwservicemanager + fp HAL service staged under the Bionic
    runtime; HAL exits before TA open without a framework client.
    Commits: 00e14f6 (binder, cred stamp, probe+iotrace tools).
    Release v126 updated: sha256
    466b7e3f3c00a212b5e35a8f0f6cc338b74596391d8f61646ac4accb3c9f1b5a.
  - Bisect update 10 (2026-12-15): File-TA PREPARE gate narrowed.
    Our glibc TEEC client now PREPARE+OPEN+INVOKEs EL3-resident TAs
    successfully. All file-based TAs (FINGER/GATEKEEPER/driver TAs)
    return TEEC_ERROR_SECURITY at PREPARE in our environment --
    including stock tzts_daemon's own driver-TA prepares (captured
    via tools/iotrace.c ptrace tracer) -- while EL3 replies
    instantly without consulting tzdaemon. Ruled out: packet format
    (byte-identical to stock captures), cred hash/uid stamps
    (real, HAL hash, HAL hash+uid1000, tzdaemon hash), image bytes
    (memcmp-verified in region), SEC2 stripping (BAD_FORMAT),
    PFN width (32-bit, matches stock), iwio/mem/platform code
    (identical to stock), EL3 time (ree_time socket connects but
    EL3 never requests time; code stock-identical). tzdaemon's
    container-registration invoke to its EL3 agent TA never replies
    here (45s+; invoke path itself proven healthy via resident TA).
    Suspects: EL3 registration state (tzdaemon StartupLoader;
    /vendor/tee/startup.tzar absent in stock dumps too), NWd kernel
    version SMC (7.3 vs stock 5.4; init accepts it), anti-rollback.
    Userboot container upload probes panic EL3 (IWI_PANIC) on
    malformed containers -- format probing is reboot-per-attempt.
    Container header (from tzdaemon loader validation):
    {u32 total_size, u32 magic=0xc8cd7a59, ...entries EL3-parsed}.
  - Bisect update 11 (2026-12-15): EL3 log oracle online
    (CONFIG_TZ_BOOT_LOG + CONFIG_TZLOG=y/POLLING; SW_BOOT>/SW>
    lines in dmesg). Root cause of file-TA SECURITY pinpointed:
    root_task get_tapp_status() -> "Can not open Driver [2]:
    ENOENT" -> [ACSD] ta_status_valid fails -> verify_ta_image
    fails -> deploy fails 0xffff000f. Drivers register at EL3
    when the startup container is uploaded; in our env it never
    is (tzdaemon agent invoke long-polls forever; container file
    /vendor/tee/startup.tzar absent in stock dumps too; stock
    kernel has no deploy_tzar code/blobs either). Container
    format (from tzdaemon loader validation + public RE):
    header {u32 total_size, u32 magic=0xc8cd7a59, ...} then
    entries {i32 name_len, i32 data_len, name, data} (data may
    be LZ4-custom-framed); entries are SWd libs + root_task +
    resident TAs (S10 list documented by astarasikov). Kernel
    version SMC patch (pass 5.4.242) and EL3 RTC push via
    ree_time (EL3 RTC resets to 2017/2020 at boot; certs valid
    2022-2042) both tested: no effect on the gate. Next: obtain
    genuine exynos2100 startup.tzar (stock ramdisk/tzsw only;
    not in public kernel trees) or replicate tzdaemon's full
    stock env (system user, taadaemon/conscrypt, logd).
  - Bisect update 11 (2026-12-15): EL3 log oracle online
    (CONFIG_TZ_BOOT_LOG + CONFIG_TZLOG=y/POLLING; SW_BOOT>/SW>
    lines in dmesg). Root cause of file-TA SECURITY pinpointed:
    root_task get_tapp_status() -> "Can not open Driver [2]:
    ENOENT" -> [ACSD] ta_status_valid fails -> verify_ta_image
    fails -> deploy fails 0xffff000f. Drivers register at EL3
    when the startup container is uploaded; in our env it never
    is (tzdaemon agent invoke long-polls forever; container file
    /vendor/tee/startup.tzar absent in stock dumps too; stock
    kernel has no deploy_tzar code/blobs either). Container
    format (from tzdaemon loader validation + public RE):
    header {u32 total_size, u32 magic=0xc8cd7a59, ...} then
    entries {i32 name_len, i32 data_len, name, data} (data may
    be LZ4-custom-framed); entries are SWd libs + root_task +
    resident TAs (S10 list documented by astarasikov). Kernel
    version SMC patch (pass 5.4.242) and EL3 RTC push via
    ree_time (EL3 RTC resets to 2017/2020 at boot; certs valid
    2022-2042) both tested: no effect on the gate. Next: obtain
    genuine exynos2100 startup.tzar (stock ramdisk/tzsw only;
    not in public kernel trees) or replicate tzdaemon's full
    stock env (system user, taadaemon/conscrypt, logd).
  - Bisect update 12 (2026-12-15): genuine exynos2100 startup
    container obtained from stock firmware BL tar (tzar.img,
    LZ4 custom framing; decompressed 6159648B, magic
    0x4154a57f, 44 entries parse cleanly to EOF). Upload paths
    all panic EL3 userboot (tzinitd.c:52): userspace userboot
    socket (any cred stamp), kernel deploy built-in (too
    early), kernel deploy as module ("deploy method mismatch:
    SYSCONF_NWD_TZDEV_DEPLOY_TZAR active!"), tzdaemon loader
    (skips: EL3 sysconf EARLY_SWD_INIT bit set; forcing it via
    sysconf patch makes loader upload -> same panic). Kernel
    cred presented as tzdaemon hash (stamp mode3, now default)
    fixed attach-time panics (healthy boots restored). EL3
    boot log shows verified_boot_state=2, device_locked=0,
    warranty_bit=1: file-TA/driver loading is likely gated on
    verified boot (orange/unlocked refused), consistent with
    stock tzts_daemon also failing here. Parked: TEEC client
    path complete for resident TAs; file-TA loading blocked at
    EL3 ACSD Driver[2]. Phone healthy on b87d5f95 (deploy off,
    mode3 default, TZLOG on, tzdaemon insmod delayed 20s).
  - Bisect update 13 (2026-12-15): container upload paths all
    panic EL3 userboot (tzinitd.c:52) regardless of cred
    (kernel/tzdaemon/HAL stamps) or timing (built-in early
    attach 0.4s, module late attach 30s). EL3 log root cause:
    get_tapp_status "Can not open Driver [2]: ENOENT" -> ACSD
    check fails -> verify_ta_image fails -> SECURITY. Stock
    Android (JHZC2 boot+vendor_boot on this device) enrolls
    fingerprints fine, and returning to mainline keeps the
    gate -- EL3 drivers register only under the stock NWd
    sequence. Verified-boot state=2/unlocked noted as likely
    contributor. Final config: tzdev built-in (no deploy,
    stamp mode3 default, TZLOG on), startup.tzar present at
    /vendor/tee/startup.tzar, phone healthy. Fingerprint
    parked: TEEC client path proven for resident TAs; file-TA
    loading blocked at EL3 ACSD.
  - Bisect update 14 (2026-12-15): genuine startup container
    obtained from stock firmware BL tzar.img (identical across
    2023 EWF3 / 2023 EWH5 / 2025 JHZC2; sha256 5b98e0ad...).
    All upload paths panic EL3 userboot (tzinitd.c:52) in our
    env: kernel deploy (built-in early / module late, cred
    mismatch), userspace userboot socket (any stamp; reply
    result=0 with valid-clock pushes, then panic processing),
    tzdaemon loader (sysconf bit0 cleared forces upload ->
    same panic). Agent-invoke upload hangs (no reply, no EL3
    log processing lines). EL3 time: RTC resets to 2017/2020
    at boot; ree_time pushes now gated on valid clock
    (sec>1.7e9) -- no effect on gate. Stock Android (same
    device, unlocked) enrolls fingerprints fine; EL3 log
    oracle (TZLOG) shows ACSD Driver[2] ENOENT is the sole
    blocker in mainline. Phone left healthy: built-in tzdev,
    deploy off, stamp mode3 default, startup.tzar NOT placed
    (its presence makes tzdaemon loader panic EL3 at boot).

### Camera phase 2 (2026-12-16): CMU_CMGP USI1 clocks + USI wrapper for hsi2c_40
- Root cause of dead front bus (hsi2c@0x14f20000 CON=0/timeouts):
  USI_CMGP1 is clock-gated in CMU_CMGP at mainline boot (LK leaves
  it off; the v113 direct node + clk_hsi2c stub never ungated it),
  and SW_CONF was never programmed (no sysreg_cmgp_usi node).
  Accesses to the gated sysreg slice (0x14e22000) hang the SoC.
- Patch 0306-clk-cmgp-usi1.patch (clk-exynos2200.c, mirrors 0304):
  Exynos2100 USI1 mux 0x1020 / div 0x1820 (oscclk parents), new
  gate clocks 25-28 (USI1 SR 0x2064, IPCLK 0x2084, PCLK 0x2088,
  SYSREG pclk 0x2078 CLK_IS_CRITICAL, CG_VAL bit21), 2100-only
  clk_regs list. Probe forces MANUAL(bit20)|CG_VAL and QCH
  ENABLE|CLOCK_REQ for USI1/I2C1/SYSREG/CMU (+ CMU_ALIVE BUS/PERI
  gates, LHS_AXI_C_CMGP QCH) - vendor ra_set_gate/ra_set_qch
  semantics from cmucal.
- DTS: cmu_cmgp node @0x14e00000, sysreg_cmgp_usi syscon@0x14e22000,
  hsi2c_40 wrapped in usi@0x14f200c0 (sysreg slice +0x10,
  USI_V2_I2C, real CMGP gate clocks). Image built 2026-12-16
  (boot-mainline121usb.img, sha256 fed8feeb...), NOT yet flashed
  (needs user flash approval). Previous good image saved as
  boot-mainline121usb-good590.img.
- Next after flash: confirm t2s-cmgp ungate log lines + clk_summary
  gout_cmgp_* enable counts, i2c-1 enumeration, then S5K3J1 detect
  at 0x10 (needs VT rails L5/6/11/16 + reset gpp13-0 + MCLK1
  sequencing per camprobe7).
- v1 FLASHED by user 2026-12-16 (dd to /dev/sda13 on phone via ssh,
  verified hash, rebooted): HUNG at boot (framebuffer test image on
  screen, no USB gadget, no ping). Suspects: CMU_ALIVE ungating in
  t2s_cmgp_ungate (foreign always-on block) or exynos-usi SW_CONF
  write to sysreg_cmgp_usi+0x10 still stalling.
- v2 (2026-12-16): ALIVE ungating removed; CMU_CMGP_CMU gate 0x2004
  + LHM 0x2044 added to manual-on list; stage markers 0x11112xxx;
  USI wrapper status=disabled (isolates registration vs SW_CONF
  probe). Built OK: boot.img sha256 2a990dcc... Awaiting user flash.
  Fallback good image: boot-mainline121usb-good590.img (a3ee1ea9...).
- v2 also HUNG at boot (wrapper disabled - so hang is in CCF
  cmu_cmgp registration, not USI probe or ALIVE). Released markers
  were overwritten by the 590 boot; pstore empty.
- Live diagnosis on 590 (mmio, 2026-12-16): CMGP gates all read
  0x00200000 (CG_VAL=1, MANUAL=0 auto), QCHs 0x003f0002 (ENABLE=0).
  Forcing MANUAL|CG_VAL on gates 2064/2084/2088/2078 + QCH |=3 on
  3024/303c/3044 + SW_CONF=0x4 @sysreg+0x10 works live: USI_CON
  0->0x80083, i2cdetect -y 1 completes (no ACKs - sensor unpowered).
- v3: DTS identical to 590 (direct hsi2c_40 node, no cmu_cmgp/
  sysreg/wrapper nodes); ungate sequence incl. SW_CONF + USI_CON
  reset clear moved to subsys_initcall in exynos-s2mpu.c (patch
  0307). CCF cmgp registration abandoned (hangs boot for unknown
  reason despite live-readable regs). Built: boot.img sha256
  1ef4a7e3... Awaiting user flash.
- v3 FLASHED by agent (dd to /dev/sda13, verified, rebooted):
  BOOTS CLEAN (#593). Initcall ungate ran (USI_CON=0 at 0.068s -
  QCH clock not yet passing when reset-clear executed).
- Live bus diagnosis on #593: transfers timed out until
  USI_OPTION (0x14f200c8) bit0 was 1 (LK default; our mmio test
  clearing it broke the bus, restoring 0x1 fixed instantly -
  instant NACK like working i2c-0). Initcall must poll USI_CON
  until nonzero before clearing reset, and ensure OPTION bit0=1.
- Sensor power sequence (stock power_seq from module_3j1.dtsi):
  rails VDDAF2.8/L16=0xd8, VDDA2.95/L11=0xde, VDDIO1.8/L6=0xb0,
  VDDD1.05/L5=0xa4 (S2MPB02 on i2c-0), rst gpp13-0 (gpiochip44),
  MCLK1 = CIS_CLK1 (mux 0x101c/div 0x1818/gate 0x2020/QCH 0x3008
  in CMU_TOP; pin gpg1-1 fn2 - pin toggles when gate forced).
  Result: rails-on -> bus free (DAT=1); rst_high -> sensor clamps
  SCL+SDA low indefinitely (all MCLK sel/div combos, >5s);
  rst_low -> bus free but no ACK at 0x10. Sensor detect still
  blocked on MCLK-rate/reset semantics. Master side is FIXED.
- Web search 2026-12-16: no public MAINLINE S21 camera port exists.
  exynos-linux (pmOS Duranium) only lists Tab Active3/9810 so far;
  xfwdrev "Chiclet" and linux-on-exynos2100 are vendor-5.4 Android
  kernels, not mainline. Our port is on its own for camera.
- Rail map CORRECTED from stock dtbo: VDDA_2.95V_VT=s2mpb02-L15
  (ctrl 0x2a, val 0xde), VDDIO_1.8V_VT=L9 (0x24, 0xb0),
  VDDD_1.05V_VT=L5 (0x20, 0xa4), VDDAF_2.8V_VT=L16 (0x2b, 0xd8).
  Earlier L6/L11 assignment was wrong (L6=VDDIO_SUB, L11=VDDAF_SUB).
- v4 (#594, full ungate combo in initcall) and v5 (#595, v3 replica
  + OPTION/CON-poll fix) both boot clean, but master clocking is
  inconsistent: #593 (v3) clocked after mid-boot accumulated mmio
  writes + rails-on; replicas with same final register state do
  NOT clock on fresh boots (first transfer times out, then IP
  appears wedged for the boot - SW_RST doesn't clear). Suspect a
  timing/settle element (QCH expire, USER mux enable in CMGP
  PLL_CON, or alive BUS/PERI dividers) not yet identified.
- Sensor (with rails on, reset low, bus free): no ACK anywhere.
  Reset high: transfers time out (sensor stretches/holds SCL or
  IP wedges). MCLK1=CIS_CLK1 confirmed toggling at pin (sel0 OSC
  26MHz and sel1 PLL_SHARED2_D2/16~25MHz; PLL_SHARED2=799.5MHz).
  NOTE: CIS_CLK1 gate parent is mux directly - div reg 0x1818 is
  NOT in the pin path, sel1 undivided = ~400MHz.
- Next: bisect kernel builds (cmu_cmgp CCF node variants with the
  ungate call removed first) to find both the v1/v2 boot hang and
  the reliable clocking sequence; capture full register dumps in
  working vs non-working states for diffing.
- Bisect results: A (cmu_cmgp CCF node only) HANGS at boot -
  registration itself stalls (probe-time, before ungate). B
  (alive BUS/PERI pre-ungate in clk probe) built but NOT flashed
  (user recovered via 590 first). C (initcall + I2C gates + alive
  PERI gate) hung due to ioremap size bug (0x100 vs offset 0x2044).
- C2 (#599, fixed ioremap 0x3100, sha c212ee42): boots clean.
  Master clocking STILL fails fresh-boot baseline (rails on,
  first transfer times out) despite final register state matching
  the one successful live session (#593). Tried live on #594/#595/
  #599: alive peri sel 0-3, alive bus manual, CMU/LHM gates,
  QCH 0x3010, LHS QCH, I2C gates, OPTION toggles - none reproduce.
  Successful session had ~30min of accumulated experimental writes
  (incl. TOP CLK2 gate/QCH) - essential element unidentified,
  likely a settle/timing or USER-mux-enable element.
- Sensor: correct rails L5/L9/L15/L16 verified from dtbo. With
  bus free (reset low): no ACK anywhere. Reset high: transfers
  time out (sensor holds SCL while booting or IP wedges).
  MCLK1 (CIS_CLK1) toggling at pin confirmed (sel0 OSC 26MHz,
  sel1 PLL_SHARED2_D2 ~400MHz undivided - div not in pin path).
- Phone left on #599 (C2): boots clean, all non-camera hw fine,
  i2c-1 master dead but harmless (initcall ungates USI1 regs,
  SW_CONF=I2C; transfers time out). Camera park here pending
  register-dump diff from a working boot or CCF variant B test.
- Variant B (alive pre-ungate in clk probe): HUNG at boot too.
  Alive-feed theory dead. Registration stalls at probe time for
  another reason (suspect CMU_CMGP_CMU pclk gate 0x2004 off at
  LK state; reads stall, writes by s2mpu initcall at subsys level
  work later). Next: marker-persistence test at 0x9a000100 +
  blind-writel pre-ungate variant, or park CCF path entirely.
- Marker persistence test FAILED: LK zeroes ramoops region
  (0x9a000000) on every boot - stage markers don't survive hangs.
- Master clocking: reproduced live ungate writes on #590 do NOT
  reproduce the one successful session (#593, after ~30min of
  accumulated experiments incl. TOP CLK2 gate/QCH writes and mux
  combo loop). Tried live: alive sel 0-3, alive bus manual, CMU/
  LHM gates, QCH3030/LHS on/off, I2C1-path clocks, AUTO vs MANUAL
  gates, QCH ENABLE on/off, CON reset clear, sensor power-cycle.
  USI1 pclk alive (ID=4), SW_CONF=I2C, CON=0 - SCL still never
  completes a data transfer (quick-write detect completes via
  poll timeouts). USI0 works throughout with identical-pattern
  registers. Missing element unidentified.
- Variant B (alive pre-ungate in clk probe, boot.img sha
  7406524f) built but NEVER flashed/tested.
- Phone left on #590 (stable), rails off, reset released.
- GHIDRA (2026-12-16): pulled LK (BL2, base 0x02000000) from phone
  UFS boot LUN sdb.img; analyzed in Docker Ghidra 11.4.2 headless.
  LK CMGP init (FUN_02016bdc): bulk-writes MUX table (u8->+0x1000)
  and DIV table (u16->+0x1800) - USI1 mux=1/div=0, USI0 mux=0 -
  then PLL_CON USER enables (0x600/610/620 |=0x10) and option reg
  0xf1000000. All match live LK-leftover state; no extra USI1 step.
  LK hsi2c init: pinmux CON/PUD, SW_CONF RMW (&0xf8|4), CON=0,
  timing regs. No clock-gate writes (relies on cmuinit + reset
  defaults). sdc.img = VDDCALFW clock-name DB (data only).
  Scripts: reference/bootloader-dumps/DecompileRefs.java etc.
- Live AUTO-mode test (gates auto + QCH |=3 RMW + SW_CONF RMW
  verified=4 + CON=0 + rails on): still timeout. SW_CONF writes
  during gated window are silently LOST (readback 0) - settle
  delay after QCH enable required before SW_CONF write.
- Next: framebuffer stage-marker bisect of CCF registration hang
  (draw progress colors to fb from clk probe; photo on hang).
- 2026-12-17: FULL REVERT to pre-hang baseline (patches 0306/
  0307/0308 reverse-applied and deleted, cmu_cmgp + sysreg DTS
  nodes removed, hsi2c_40 back to bare v113 direct node, CMU
  header GOUT ids removed). Clean build OK:
  artifacts/boot.img sha256 70af3e56... (kernel 3af50f6f image).

### Poweroff fix (2026-12-17, WORKING - stays off even with cable/charger)
Root cause: t2s_poweroff handler returned NOTIFY_DONE after PS_HOLD low,
so PSCI SYSTEM_OFF then reset the SoC ("poweroff just reboots"); the
PMIC watchdog (WTSR/SMPL) was never cleared and INST_ACOK was set, so
VBUS-powered PMIC restarted the AP.
Fix (kernel/drivers/acpm-pmic/t2s_poweroff.c, following nyl
exynos2400-mainline + stock exynos-reboot.c):
- clear WTSR/SMPL via ACPM (RTC type 2, reg 0x01, bits 6-7)
- clear INST_ACOK by default (acok_restart=1 param restores stock)
- NPU power-gate workaround PMU+0x3b20 bit13, VGPIO TX drain wait
  PMU+0x0a10 bit22
- PS_HOLD low (PMU+0x30c bit8) then spin forever (never hand to PSCI)
Verified on hardware: poweroff stays off both without and WITH the
USB cable/charger attached (#602+, boot.img 172de1f7).
### Charger-insertion boot analysis (2026-12-17)
Question: plugging a charger into the powered-off phone boots the OS
(big charging icon = LK drawLPM UI, then normal boot). Desired: charge
without booting the OS.
Findings (LK sdb.img decompiled in Ghidra + two controlled boots):
- LK sbl_set_bootargs (FUN_02144a20) appends "androidboot.mode=charger"
  + "sec_mparam.lpcharge=1" ONLY when its internal charger flag
  (_DAT_02cd44ec bit18) is set; gated by battery temp check.
- Those args never reach our kernel in ANY observed boot (our DT
  /chosen/bootargs arrives untouched; LK does not modify it).
- Controlled test: Boot A (charger re-insert while off) vs Boot B
  (power key, cable in): PMIC PWRONSRC/STATUS identical (06/da:cc),
  cmdline identical - no kernel-readable discriminator found.
- LK LPM logic (strings): enters LPM for "chargable jig"; does NOT
  for normal/pin/WTSR/SMPL resets or Knox auto-start. With a healthy
  battery LK boots normally (same as stock boots Android).
- Conclusion: cannot reliably detect charger-boot in the kernel with
  current data. Options: (a) accept (charging while off works fine),
  (b) marker-file heuristic from our poweroff driver, (c) more LK RE.
- 2026-12-17 charge-menu experiment (abandoned): built a separate
  minimal charge initramfs image (chargeui.c: One UI-style charge
  screen + boot menu writing android/linux images from cache to
  sda13). It booted and the menu flow worked, but the boot console
  was verbose and touch was unusable (touch reports raw 0-4095
  units; row math assumed pixels). User decision: drop the idea.
  Reverted: rootfs/chargeui.c, charge-init.sh,
  initramfs-charge.list, CHARGE_MODE build support removed. The
  121usb image remains the boot image and poweroff stays off
  (with or without cable) via the t2s_poweroff fix.
- docs/PARTITIONS.md added: full sda/sdb-sde partition map, ALLOWED
  (sda13 boot, sda31 cache), NEVER TOUCH (efs/sec_efs, keys, bootloader
  LUNs, optics...), and the rules learned from the optics mistake
  (0-based GPT vs 1-based sdaN, always check PARTLABEL+size first).
- Modem M2 progress (2026-12-17): EL3 CP boot SMC verified from
  mainline (mode 5 ret=0; second call 0x10=ALREADY_ENABLE_CPMEM_ON),
  CP shmem region map extracted, IPC header init ported+verified
  (table[0x60]=0xc0). Module: kernel/drivers/misc/t2s_cp_smc.c
  (loadable, does not touch boot image). Details in docs/MODEM.md.
- Modem M2 progress 2 (2026-12-17 evening): **CP boot achieved from
  mainline**. Found the real exynos2100 CP PMU layout (PMU 0x15860000,
  CP block +0x3900..0x3944, CP_CTRL_S/NS via SMC READ/WRITE_CTRL;
  stock pmucal_cp_exynos2100.h). Implemented in t2s_cp_smc.c: CP power
  init, reset assert/release, and the stock boot order with exact
  stock security params: mode 5 (cpmem) -> mode 2 (RE_INIT) -> load
  TOC/BOOT/MAIN/VSS from radio (payloads at TOC b_offset) -> mode 7
  (TOC, p2=base+TOC cp_off, p3=TOC size) -> mode 12 (VSS, p2=base+VSS
  cp_off, p3=(VSS region size<<32)|VSS size) -> mode 0 (MAIN,
  p2=BOOT size, p3=MAIN size, mode|=CP base). mode 0 now returns
  0x100 (checking) and completes after 122x mode 8 -> 0x0, AP stays
  up (earlier attempts reset the AP because power/RE_INIT/TOC were
  missing). After AP2CP_CFG (0x14020000)=1 the CP MAIN firmware runs
  (prints "S5123AP EVT1.1 ... ONEM..." to its log ring at IPC+0x7ff000
  and rewrites the IPC tables); the UDL ring handshake (0x900D/0x9F00)
  was not consumed. Next: mailbox driver + IPC stack. Details in
  docs/MODEM.md.
- Modem M2 progress 3 (2026-12-17 late): CP log ring at IPC+0x7ff000
  decoded (count + chars, must be cleared before boot): after mode 0
  the CP prints "S5123AP EVT1.1 (Apr 8 2021/14:46:10) : ONEM..." and
  rewrites the IPC tables - MAIN firmware runs. UDL handshake values
  confirmed from the CP bootloader AND s21-modem cpboot.py: 0x900D ->
  0xA00D, 0x9F00 -> 0xAF00 (stage 0 done, stage 15 start); the boot
  magic at IPC+0 selects handshake ("BOOT"=0x424f4f54) vs normal IPC
  loop (0xbdbd). Correct stock security params now used (mode 7:
  base+TOC.cp_off/TOC.size; mode 12: base+VSS.cp_off/(VSS rgn<<32|VSS
  size)) and all TOC stages are loaded (TOC/BOOT/MAIN/VSS; NV skipped).
  AP2CP_CFG=1 works. CMU_ALIVE mailbox gates: forcing APM_CP (0x2074)
  was writable, the next gate access reset the AP - mailbox needs a
  proper driver with CCF clock refs (no MAILBOX IDs in the current
  dt-binding header). Phone recovered cleanly.
- Modem M2 progress 4 (2026-12-17/18): **boot-channel UDL handshake
  works from mainline**. Correct CMU_ALIVE base is 0x15800000 (the
  0x18200000 cmu_id belongs to pd_embedded_ssp; poking it reset the
  AP twice). Forcing MANUAL|CG_VAL on the mailbox gates
  0x15802074/2084/2088/2094/20a0/20b8 is safe; INTMR0/INTCR0=
  0xffff0000 arms CP2AP IRQ (INTGR0 bit16, SPI 11), AP2CP doorbell =
  INTGR(+0x1c) bit0. Module stage=9 verified: handshake 0x900D->
  0xA00D and 0x9F00->0xAF00 over the raw ring, CP status bit set in
  cp2ap_united_status (0x2), CP2AP mailbox interrupt received
  (SR=0x10000). Phone healthy.
- Modem M2 progress 5 (2026-12-18): **CP fully boots**. Bootloader log
  ring (clear IPC+0x7ff000 count first) now reads: "S5123AP EVT1.1
  (Apr 8 2021/14:46:10) : ONEM... Mode=424F4F54 #Boot_SIPC Ready => FIN
  Run" - the "BOOT" magic at IPC+0 selects the SIPC handshake path,
  the UDL exchange completes and MAIN runs. CMU_ALIVE gates forced
  (correct base 0x15800000), mailbox INTMR/INTCR armed, CP2AP IRQ
  received (SR=0x10000), AP2CP doorbell works. /dev/umts_boot0
  registered (misc). GIC SPI 11 cannot be requested from EL1
  (request_irq -> -ENOSYS), so the device runs in poll mode (read()
  drains the ring). MAIN re-initialises the IPC region with its own
  layout (table at IPC+0: 0x0129d293, 0x04377300, then 0x08NN13xx
  entries with 0x100 stride) - next: decode that layout / the SIPC5
  channel protocol. Phone healthy.
- Modem M3 progress 1 (2026-12-18): the SIPC boot command exchange
  works over the mailbox. After the UDL handshake (rings 16/16), the
  CP sends INIT_START (cp2ap_msg=0xC1); AP replies PIF_INIT_DONE
  (0xCD); CP sends PHONE_START (0xC8); AP re-inits the legacy rings
  (magic 0xAA/access 1) and replies INIT_END (0xC2); CP acknowledges
  (cp2ap_united 0x2 -> 0x22 -> 0x23) and then sends CRASH_EXIT (0xC9)
  because no NV/RFS service or IPC channel layer is present.
  Command coding: ap2cp_msg/cp2ap_msg (IPC cmsg +0x0/+0x4),
  MASK_CMD_VALID 0x40, MASK_INT_VALID 0x80, cmd in bits 0-5
  (link_device_memory.h). Notes: /dev/umts_boot0 registered (misc,
  poll mode - GIC SPI 11 request fails with -ENOSYS from EL1);
  a page-wise mmap read of the IPC region works when PROT_READ is
  passed explicitly. Next: umts_ipc0 FMT/RFS channels + rfsd
  (NV server) before INIT_END. Phone healthy.
- Modem M3 progress 2 (2026-12-18): CP crash reason identified. The
  CP log page at IPC+0x7ff000 is a rolling ASCII log (count at +0 is
  only the early part; read the whole 4K page for later messages).
  After INIT_END the CP logs ">>> IM1/IM2/PI1/NV1/PI2/PI3",
  "LOTID : 107C-W17-X210-Y190-002", "UpTimer Init: Complete.",
  ".#Device is rooted", then "szError : Fatal error:
  PAL_INVALID_SIZE" at hw_Shm_SBD.c Line 1329 and crash-exits
  (cp2ap_msg 0xC9). So the next kernel piece is the SBD descriptor
  region (stock init_sbd_link / link_device_memory_sbd.c) plus the
  channel multiplexer and NV/RFS service. CP capability_0=1 was read
  at IPC+0xa4 (AP capability 0 is compatible).
- Modem M3 progress 3 (2026-12-18): **SBD rings working**. Ported the
  stock SBD descriptor layout (sbd.h: global desc + rpwp + per-channel
  buff_pos/buff_len arrays, buffers at IPC+0x10000; 12 IPC channels in
  DT order, desc end 0x8eec, buffers 0x828000). With SBD init before
  PIF_INIT_DONE the CP no longer crash-exits; it toggles active bits and
  the rings carry real traffic: ipc0 DL rp=0 wp=31 (SIPC5 FMT frames,
  e.g. f8 eb 1d 00 ... "AST_POWERON"), rfs0 DL rp=0 wp=63 (RFS/NV
  frames, f8 f5 fc 07 ...). buff_len entries are (ch << 16) | len.
  Next: RFS/NV service (rfsd) + userspace channel devices. Phone
  healthy, module loaded.
- Modem M3 progress 4 (2026-12-18): **RFS/NV server answers the CP**.
  nv_data.bin extracted read-only from the efs image copy (sda1 ->
  debugfs; 1 MiB, md5 companion matches "nv_data.bin + Samsung_Android_RIL").
  In-kernel RFS service on the SBD rfs0 rings: frames are fragmented
  across SBD buffers and reassembled (first u32 = total); NV_READ
  (0x01) / NV_WRITE (0x02) answered from a RAM copy (never the real
  EFS). The CP sent one 125484-byte NV write frame and got its 15-byte
  reply; the ipc0 FMT channel streams the CP boot log ({u16 len, ...},
  binary Shannon log, AST_POWERON first). CP stays healthy (no crash
  message in its log ring). Module params: nv_path, serve_s. Next:
  userspace channel devices (umts_ipc0/rfs0) and the FMT service
  handshake.
- Modem M3 progress 5 (2026-12-18): FMT channel decoded. Frames are
  SIPC5 (4-byte hdr) + Samsung IPC 4.1: [len u16][mseq u8][aseq u8]
  [main u8][sub u8][type u8][payload]; type 1=EXEC, 3=SET, 5=EVENT.
  During init the CP sends a sequence of SET notifications (mseq
  0,1,2,...; main/sub e.g. 0x13/5 AST_POWERON, 0x01/1 PWR, 0x0d/15
  GPRS, 0x05/* SEC, 0x08/* NET, 0x04/* SMS, 0x06/5, ...) plus one
  EXEC request (main=0x26 sub=1 aseq=0xff). RFS write frame (125482 B)
  answered. Next: userspace channel devices (umts_ipc0/rfs0) so the
  s21-modem stack (ril4/modemd) can drive the service handshake; that
  is also the path to SIM/USIM access (SIM is on the CP side).
- Modem M3 progress 6 (2026-12-18): userspace SIPC device layer added
  (umts_ipc0 = FMT ch 0xeb, umts_rfs0 = RFS ch 0xf5; read/write/poll
  over the SBD rings; in-kernel RFS answering disabled while a
  userspace client has rfs0 open). Test run reset the AP during the
  FMT service (no pstore record - hardware reset, cause unknown;
  the earlier stage-11 run without the device layer was stable for
  25 s). Suspect a CP-side reaction to unacknowledged FMT/active
  requests (CP kept toggling REQ_ACTIVE). Next: validate device
  registration with serve_s=0, then a short service run, and answer
  the CP's EXEC request (main=0x26 sub=1) before long runs.
- Modem M3 progress 7 (2026-12-18): userspace SIPC devices verified
  (/dev/umts_ipc0, /dev/umts_rfs0 registered after stage 11 with
  serve_s=0; phone stable). Tried real RIL commands from userspace on
  umts_ipc0 (PWR_ENABLE_MODEM 0x01/09, SEC_SIM_POWER 0x05/0d,
  PWR_PHONE_STATE 0x01/07 EXEC, SIM SELECT MF APDU 0x05/06): the AP
  frames are written to the SBD UL ring and the doorbell rung, but
  the CP neither consumes nor answers them. Replying RES_ACTIVE
  (0xC4) to the CP's repeated REQ_ACTIVE (0x83) does not stop the
  toggling. The CP also overwrites the SBD global descriptor and rpwp
  array with its own tables, so its SBD view differs from the stock
  sbd.h layout. One reset happened during an earlier service run
  (intermittent, CP-triggered, no pstore record). Next would be a
  deeper CP-side protocol analysis (Ghidra on main.bin) or finding
  the CP-side SBD contract in the ShannonLoader/FirmWire project.
- Modem safety note (2026-12-18): powering the CP down by clearing
  CP_CONFIGURATION while it runs HANGS/RESETS the AP (module exit path
  test). A clean CP shutdown must follow the stock sequence
  (cp_mbox_set_interrupt, cal_cp_disable_dump_pc_no_pg, CP_CTRL
  assert via SMC, cp_mbox_reset). Until that is implemented, leave the
  CP running or reboot the phone; do not clear CP_CONFIGURATION.
- Modem M3 progress 8 (2026-12-18): CP active-handler decompiled
  (0x40cc964a): it writes 0x83 (REQ_ACTIVE) to [mailbox+4] and sets
  bit16 in [mailbox+8]; CP mailbox base 0x8f940000 = AP 0x15940000.
  So the ACTIVE handshake runs over mailbox registers, not the DRAM
  cmsg - the AP-side mailbox+4 is the unread counterpart. Also: a
  CP left half-powered (CP_IN stuck 0xc) cannot be recovered by the
  reset sequence; rm/insmod cycles in that state reset the AP
  (several reboots 2026-12-18, phone recovered each time). No
  partition writes were done (cache was only mounted read-only).
- Modem M3 progress 9 (2026-12-18): post-boot mailbox dump (clean
  boot, stage 12): MBOX+0=0x0, MBOX+4=0x1 (NOT the CP's 0x83), INTGR0
  bit16 set, INTMR0=0x73d20000 (changed by the CP/hw after our
  0xffff0000 write), INTSR0=0x10000, shared SR regs all 0. The CP
  active message is therefore not visible in any AP-side mailbox
  register either; it stays CP-internal. Everything reachable from the
  AP side has now been checked. Remaining path: CP firmware RE with a
  full Ghidra project (or a stock TRM/capture).
- Modem M3 progress 10 (2026-12-18): active handler fully decompiled
  (saved in ghidra-work/decomp_active.txt): it only WRITES cp2ap_msg
  (0x83 when status==0, else ~(st>>8)&0x80|st) and INTGR0 bit16 - no
  read of ap2cp_msg. So REQ_ACTIVE is a CP status heartbeat; RES_ACTIVE
  replies are pointless. Also decompiled 0x40c5bfe2 (proves the CP
  reads the offset table at IPC+0x60..0x70 exactly as the AP writes
  it) and saved it in artifacts/modem-work/decomp_40c5bfe2.txt. Next:
  CP FMT UL consumption / channel state.
- Modem M3 progress 11 (2026-12-18): **stock SBD capture from rooted
  Android** (option b). Booted stock Android (already rooted), captured
  /sys/devices/platform/cpif/sbd/region+status, full dmesg, interrupts
  via adb (saved in artifacts/modem-work/android_*.txt). Result: the
  stock SBD has **10 channels in a different order** than our driver
  had (cass, ipc0, ipc1, rfs0, csd, router, dm0, loopback, multiraw0->10,
  multiraw1->11). Our old table had 12 channels in DT order (ipc0 was
  ID2 instead of ID1, rfs0 ID10 instead of ID3), which shifted every CP
  ring ID - the likely cause of the CP not consuming AP FMT frames.
  Driver channel table fixed; module rebuilt. Android has no /dev/mem
  (ENXIO) so no raw IPC dump was possible there. Next: boot back to
  Linux and test stage 11 with the corrected table.
- Modem M3/M5 progress 12 (2026-12-18): **modem ONLINE on mainline**.
  Found a complete hardware-tested cpif port for the same SoC:
  unboundsrv (papadopouloskyriakos/unboundsrv, GPL-2.0,
  modules/p3s-cpif, 17k lines incl. SBD, mailbox, boot device, PMU
  shim). It compiles unmodified against our 7.3.0-rc5 tree and runs
  on t2s: all umts_*/rmnet devices created, then the s21-modem stack
  (rfsd + cpboot + modemd + radio_on) booted the CP:
  modem_state ONLINE, UDL handshake done, COMPLETE_NORMAL_BOOTUP.
  SIM access through the stack works (identity values intentionally
  not recorded here). Their README documents three t2s-relevant
  findings: EVT1 power sequence, pktproc BAAW mode 11, and real clock
  tables (empty tables make the modem reset ~4 s after handshake).
  Next: fold this into the t2s port proper (t2s board values/clock
  tables, t2s_cp_smc.c superseded).
- Modem M3/M5 progress 13 (2026-12-18): transport verified both
  directions with the p3s-cpif driver: after radio_on, sbd/status shows
  ipc0 TX rp==wp (all AP->CP FMT frames consumed by the CP) and rfs0
  TX rp==wp, RX rp==wp; CP messages are received, NV is served
  read/write and the CP's FLL.bin file request is served. t2s ECT
  DVFS tables extracted from the reserved ECT blob (0x90000000) and
  parsed with the stock ect_parser format - MIF/CP_CPU/CP levels are
  identical to the p3s tables already in use, so clock tables are not
  the registration blocker. Still not registered (signal 0, PLMN
  000000). Identity/SIM values are not recorded in project docs.
- Modem M3/M5 progress 14 (2026-12-18): registration narrowed to RF.
  Stock Android on the same phone/SIM registers (reg_state HOME), so
  hardware/SIM/antennas are fine. On mainline the CP measures no
  networks (PLMN scan count 0) and a scan request wedges its NET task.
  RFS file service (open/read/lseek/close/stat) implemented in
  tools/modem/rfsd.py; the CP's FLL.bin request is now served
  (open -> read 144 -> close). Ruled out: FLL alone, NV state
  (pristine EFS NV restore behaves the same; consecutive CP NV writes
  are normal incremental item updates), CP time, band/mode/attach
  config, manual PLMN selection. MISC 0x0a/0x10 [01 xx 00] switches on
  the CP's NET status stream on umts_ipc1 (useful oracle). CP boot log
  capture works (module verbose=1 + SBD log dump) but holds only the
  bootloader banner on a healthy boot. CP RAM is not AP-readable
  (S2MPU), so next would be CP firmware RE or a CP ramdump path.
  Details in docs/MODEM.md.
- TEE/fingerprint RE progress 15 (2026-12-18): stock tzdaemon
  (vendor binary from the tee-runtime bundle) analyzed with Ghidra.
  Startup loader: reads /vendor/tee/startup.tzar, prepares the
  container, connects to the "userboot" IWI service over
  /dev/tziwsock, sends a 20-byte {1, size, shmem} command and expects
  a 16-byte reply {3, ...}. It is skipped when EL3 sysconf flags are
  set (EARLY_SWD_INIT) - i.e. the bootloader already loaded the SWd
  container (44 records: libscrypto/libteesl/...), which is why
  re-sending the same genuine container to userboot panics it.
  TA install path: client request -> tzdaemon -> local container from
  /vendor/tee (or /data/vendor/tee) -> if missing, OTA via
  /dev/socket/taa (taadaemon) and tee_admin_agent. The FINGER driver
  TA on Android therefore comes through the TAA daemon chain, not
  only /vendor/tee. Two stack flags gate the loader; our env has the
  early-init bit set. This explains the EL3 Driver[2] ENOENT wall:
  without the driver TA deployed by that chain, file-based TAs fail
  verification.
- TEE/fingerprint RE progress 16 (2026-12-18): tzts_daemon (the
  vendor "TS server") analyzed: it is the driver-TA loader. It scans
  /vendor/tee/driver/, parses each file's UUID from its name,
  allocates the image (SEC2/SEC3 container wrapping an ELF - all but
  one 32-bit ARM, Sboxdv is AArch64), and opens a session to that TA
  with the image passed inline (TEECS_OpenSession); it then keeps the
  session alive (TEECS_WaitTADeath) and reloads on SIGHUP. EL3's ACSD
  registers each accepted session as a Driver[N]. The local driver
  images are ICC, MST, sandbox, vold-like and one plain UUID - none is
  obviously the SPI/fingerprint driver. The FINGER TA's Driver[2]
  ENOENT therefore means "the driver TA it depends on was never
  registered"; in Android tzts_daemon does that at boot. Our env: EL3
  rejects those driver loads (documented earlier), and stock
  tzts_daemon fails the same way, so it is an EL3 policy/credential
  gate, not a missing file.
- TEE/fingerprint RE progress 17 (2026-12-18): the secure-world image
  is on the phone's /dev/sde LUN (10 MiB, read-only dump kept as
  /root/sde.bin on the phone). It contains TEEgris ("teegris", "TEEG"),
  the ACSD and RPMB driver strings, libtzld linker text and a build
  string "exynos991 ... clang 3.8.0". Regions are mixed plaintext and
  high-entropy (encrypted/compressed), so it needs image-boundary and
  decompression work before Ghidra analysis. Also: the FINGER TA image
  itself was found in /vendor/tee/00000000-0000-0000-0000-46494e474502
  (SEC2 container, AArch64 ELF, interpreter /lib64/libtzld.so, needs
  libmath/libteesl/libtzsl; contains the Erie/QBT sensor and SPI
  command-list code). No /vendor/tee/startup.tzar exists in vendor.img
  (only the string inside tzdaemon), so the BL tzar.img container
  remains the only startup container available. The sde dump also
  embeds a TZAR container copy at 0x980010 (same magic/header as
  startup.tzar, with minor on-device differences); a local copy of the
  10 MiB sde dump is kept as artifacts/sde-secure-world.bin.
- TEE/fingerprint RE progress 18 (2026-12-18): the "Driver [2]"
  message in the EL3 log is NOT a driver index - root_task's
  acsd_api get_tapp_status() opens "/dev/acsd_driver" and on failure
  logs "ERROR: Can not open Driver [%d]: %s" with %d = errno. [2] is
  ENOENT: the ACSD driver node does not exist in the secure world.
  The ACSD_DRV TA itself is record 40 of the startup container
  (UUID 00000007-0007-0707-070707070707, strings [ACSD_DRV],
  acsd_driver, sys.acsd). Opening a session to it from our client
  (installed at /vendor/tee/<uuid>) works up to PREPARE, which returns
  0xffff000d; the EL3 log then says "Trusted storage is not ready".
  So the chain is FINGER TA -> ACSD driver -> trusted storage
  (RPMB), and RPMB-backed trusted storage is not brought up in the
  mainline boot. That is the next blocker to understand.
- TEE/fingerprint RE progress 19 (2026-12-18): trusted-storage path
  identified. The secure world's RPMB driver gets its RPMB I/O from
  the AP through Samsung's Secure RPMB driver (stock
  drivers/scsi/scsi_srpmb.c): it allocates a coherent buffer
  (Rpmb_Req + RPMB_BUF_MAX_SIZE), maps the "samsung,ufs-srpmb" IRQ
  (DT: interrupts = <0 0xe1 4> = GIC SPI 225), and hands the buffer's
  physical address plus hwirq to EL3 with SMC_SRPMB_WSM
  (0x82003811). The SWd raises the IRQ, the AP performs the RPMB
  request on the UFS well-known LUN and writes the status back. UFS
  side helpers: drivers/scsi/ufs/ufs-exynos-srpmb.c
  (exynos_ufs_srpmb_set_wlun_uac). Mainline has none of this, which
  is why trusted storage is not ready and ACSD cannot start.
  Next: port the srpmb proxy to mainline (DT IRQ 225, coherent
  buffer, SMC 0x82003811, RPMB request handling over UFS).
- TEE/fingerprint progress 20 (2026-12-18): the secure RPMB proxy is
  written and the EL3 handshake works. kernel/drivers/misc/t2s_srpmb.c
  (t2s_srpmb.ko): finds the UFS controller device, allocates the
  coherent request buffer, maps GIC SPI 225 at runtime
  (irq_create_of_mapping against the arm,gic-v3 node - no DTB change),
  requests the IRQ and calls SMC_SRPMB_WSM (0x82003811). Details:
  the SMC takes the GIC hardware IRQ number as irqd_to_hwirq reports
  it, i.e. DT SPI index + 32 = 257; with 193 (the bare SPI offset) EL3
  returns 0x1011e, with 257 it returns success and the proxy reports
  "secure RPMB proxy ready (virq 77 hwirq 257 buf 0x8a2400000)".
  The worker ports Samsung's GET_WRITE_COUNTER / WRITE_DATA / READ_DATA
  request handling over the UFS RPMB LUN (SCSI SECURITY PROTOCOL
  IN/OUT, protocol 0xEC) with the stock status codes. However no RPMB
  request has arrived yet (srpmb IRQ count 0) and opening the FINGER
  driver still reports "Trusted storage is not ready", so the SWd
  storage stack needs something more (or the WSM must be in place
  before its bring-up). Next: find what initializes the SWd RPMB
  driver/trusted storage in stock (likely a tzdaemon-side service).
- TEE/fingerprint progress 21 (2026-12-18): TSS dependency located.
  root_task's send_socket_and_reply() compares the TA being opened with
  a table at 0x113da0 (0x21-byte entries {uuid[16], name[16]}: entry 0
  = acsd_drv 00000007-..., entry 1 = samsung_drv
  00000005-0005-0005-0505-050505050505) and, for samsung_drv, waits up
  to 10x100 ms for the POSIX mqueue "mq://totss" (the trusted storage
  service). If it is missing the thread panics (code 3), tzinitd hits
  its restart limit, userboot panics at tzinitd.c:52 and the whole SWd
  kernel panics. Verified the hard way: opening samsung_drv from the AP
  crashed the secure world (phone rebooted, healthy again). init.tzrc
  creates /tss (0777) at post-filesystem but there is no tss service;
  the TSS is expected to be started some other way. Do NOT open
  samsung_drv again until the TSS bring-up is understood.
- TEE/fingerprint progress 22 (2026-12-18): samsung_drv TA (record
  41) IS the trusted storage service: TA_OpenSessionEntryPoint does
  mq_open("mq://totss", ...) and TA_CloseSessionEntryPoint does
  mq_close + mq_unlink (src/tsserv/tsserv.c). root_task waits up to
  1 s for that queue right after handing the socket to the TA. Our
  attempt to start it from the AP (bare container ELF at
  /vendor/tee/<uuid>) got prepare/open success but the queue never
  appeared, so the TA evidently did not start; root_task then panicked
  and the SWd went down. A real attempt needs the TA image in the
  format the SWd accepts from the AP (signed/manifest-wrapped), not the
  resident-container ELF.
  Confirmed again with prepare-without-image (mode 4): open returns
  success but the TSS queue is not created and the SWd panics, so it is
  not about the TA image we send - the TSS startup itself does not
  complete under our boot. Phone rebooted to restore the SWd.
- TEE/fingerprint progress 23 (2026-12-18): TSS channel internals from
  libteesl (64-bit, plaintext in the startup container). create_iwd_
  shared_mem() builds the name "/tss/shmem-iwd-%04d", shm_open + mmap
  of 0x41000 bytes (creating and truncating it if absent), and
  TSL_MsgSendToTSS talks over mqueue "mq://totss" (mq_send/mq_receive,
  with mq://totss opened/closed in the TSS TA itself). So trusted
  storage is a shared-memory channel plus a secure-world mqueue, and
  the AP side (stock tzdaemon through tzdev's IW shmem) is expected to
  set that up. Our boot has neither the daemon nor the channel, which
  is why the TSS cannot start and root_task panics waiting for it.
- TEE/fingerprint progress 24 (2026-12-18): the TSS handshake order is
  now clear from libteesl handle_message_queue(): the client creates a
  per-process reply queue "mq://fts_<pid>", then opens the already
  existing "mq://totss" (O_RDWR). ENOENT there returns TEESL error
  0xf0100003. mq://totss is created by samsung_drv's OpenSession, so
  something must open samsung_drv first and keep the session alive.
  root_task only waits 1 s for the queue, and in our environment the TA
  does not create it in time (or fails), which panics root_task and
  takes userboot down. A plausible cause for the slow TA start is the
  SWd running without DVFS (the iwservice channel in tzdev exists for
  exactly the SWd CPU frequency requests, and mainline serves none).
  This is where the fingerprint chain currently ends.
- Audio/mic revisit (2026-12-18): nyl/exynos2400-mainline (exynos2400-next)
  cloned as reference. Its ABOX DSP boots through a clean remoteproc
  driver (exynos_abox_rproc.c) with the same pieces we have: PMU silent
  reset/pad retention, ACP_CTRL ACP_DIS clear, ABOX-GIC init through
  SMC_CMD_REG (-101) SFR writes, CORE0_CTRL0/1/2 release, then waiting
  for ABOX_SYSTEM_BOOT_DONE over the IPC ring. It has no CPACR/FPU trap
  handling, so it offers no transferable fix for the CA32 illegal
  instruction in our ABOX. Live state on our kernel: the DSP remoteproc
  is offline; writing "start" blocks waiting for boot-done and the
  phone reset (watchdog) - the DSP boot path is unsafe to poke on the
  current image. Mic remains blocked on the DSP, which is blocked on
  the CPACR/EL2 trap issue documented earlier (v116-v119).
- Sensors/GPS revisit (2026-12-18): all sensors, gyro, light and GPS live
  on the BCM47755 hub, so they all depend on the hub patch download.
  Found and fixed a real config difference: the sensorhub SSP ran at
  6 MHz in our DTS while stock uses 25 MHz (spi-max-frequency 0x17d7840)
  and no CS setup/inactive delays. New DTB built and flashed
  (artifacts/boot-t2s-spi25.img), but the patch download still wedges
  identically: the hub receives our frames (target PacketsLost stays 0)
  while the host sees TxPacketRetry climb by 8 per ~0.5 s until MaxRetry
  and crashes - the hub's ACKs are not reaching or not matching on the
  host (RxPacket stays at 2). Our bbd/ssp_dev port is otherwise the stock
  code (only API modernization diffs), so the next step is kernel-side
  SPI RX frame capture (needs a kernel rebuild/flash) to see whether the
  ACK bytes arrive from the hub at all.
  Follow-up: the stock t2s kernel serves the "unbound" hub patch
  (verified from the PatchAddress string inside stock bbd.o) while our
  build was configured for r9s; the config is now flipped to
  CONFIG_SENSORS_SSP_UNBOUND. With the correct patch the download still
  fails, and enabling the BBD SSI packet log (echo SSI:DEBUG=1 >
  /dev/bbd_control) shows the real error: spi_sync returns -110
  (ETIMEDOUT) - the hub stops answering mid-download, so the SPI
  transfers never complete and the reliable transport retries until
  lhd crashes. The next thing to check is the hub response handshake
  (mcu_req/mcu_resp GPIOs) and the SSP power-cycle between attempts.
  Note: the BBD hex packet log (SSI:DEBUG=1) is compiled only with
  CONFIG_BCM_GPS_SPI_DRIVER, which our kernel config does not set, so
  the runtime control string had no effect; enabling it needs a config
  change and rebuild. The SPI driver's own messages (frame stats,
  spi_sync -110) are visible without it.
  GPIO handshake observed during a download run: mcu_power=1,
  MCU RESP (gpm11-0) stays high (the hub is awake as bcm4773_hello()
  expects), MCU REQ (gpb1-0, AP output) toggles, SHUB INT (gpa4-0)
  never asserts. So the hub is powered and awake, but stops answering
  the SPI flow-control frames mid-download; no interrupt is raised.
  Further detail: g_bcm_bitrate=12000 is only an informational
  constant; ssi_fc=3 (flow control enabled), ssi_mode=1 (full duplex),
  ssi_len=2. The spi_sync timeouts happen on the tiny 5-byte control
  frame that asks the hub for flow-control credit, and the FC failure
  counters climb - consistent with the hub asserting after an RX
  overrun because our flow-control exchange stops working partway
  through the download. The DMA AXI wrapper properties are present in
  our DTS, so that earlier lead is confirmed done. Remaining variables:
  DMA vs PIO for the SSP transfers (dropping the dmas properties in the
  DTS forces PIO), and the FC credit handling itself.

## Light sensor topology + v127 (2026-12-22)

- **exynos2400-mainline reference**: commit `c9fc26a0d` ("enable IMU, mag,
  baro, ALS/prox, and Hall sensor") bypasses the S24's in-SoC CHUB: it puts
  `i2c-gpio` buses on the SoC pins the CHUB normally owns (`gph6`/`gph1` under
  `pinctrl_chubvts`/`pinctrl_vts`) and hangs LSM6DSV, AK09918, LPS22DF and an
  STK33F11 ALS/prox directly off the AP, with S2MPS27 LDO14 as the always-on
  1.8 V sensor rail. `drivers/iio/light/stk3310.c` was extended for the
  STK33F11 there.
- **Why it does not transfer to t2s**: the sensorhub is the *external*
  BCM47755 on SPI, and the light/prox, accel/gyro, mag and baro sensors hang
  off the hub's own I2C - not off Exynos pins. `i2c-gpio` has nothing to drive.
  The front ALS/prox therefore remains gated by the hub patch download.
- **AP-reachable light sensor on t2s**: AMS TSL2510 (`als_rear@29`) on
  hsi2c@105b0000 (the NFC bus, same bus as pn547@2b), `i2c_1p8` = S2MPS23
  LDO26 (`nfc_pvdd`), plus SX9360 (capacitive prox) elsewhere. The TSL2510 is
  a rear-camera ALS/flicker sensor, not the auto-brightness ALS.
- **v127**: new `kernel/drivers/light-tsl2510/t2s_tsl2510.c` IIO driver
  (power, ID 0x5C, vendor ALS init: 781 us sample time, AGC, 50 ms
  integration, gain 16k, lux formula `coef_a=61 coef_b=45`) + DT node in
  `exynos2100-t2s-firstlight-v127.dts` + `kernel/config/t2s-light.fragment`
  (`CONFIG_T2S_TSL2510`). Driver compiles clean; not yet tested on hardware.
- **Hub debug**: `bbdpl/Kconfig` is now sourced by build.sh, so
  `CONFIG_BCM_GPS_SPI_DRIVER=y` can be set (t2s-gyro.fragment). That makes the
  runtime control string `SSI:DEBUG=1` (`/dev/bbd_control`) effective, giving
  TX/RX hex dumps of every SSP SPI frame including the failing 5-byte FC
  frame. Debug image: `artifacts/boot-mainline126hubdebug.img`
  (sha256 24f218db...f6d3).

### TSL2510 digging (2026-12-22, later)

- The TSL2510 is real on t2s: the stock Android userland (DDB dump of an S21+)
  has `/dev/als_rear`, an input device named `als_rear`, the `tsl2510` module
  and a `tsl2510_wq` thread; the HAL loads `sensors.bio.so` for it. It is the
  rear-camera ALS/flicker sensor ("Rear ALS" in the sensor list), not the
  auto-brightness ALS (that one is TMD4912 behind the BCM47755 hub).
- Stock source confirms the DT: `t2s_eur_openx_w01_r18.dts` fragment@46 puts
  `als_rear@29` (compatible "ams,tsl2510") on the NFC hsi2c controller at
  400 kHz, `vdd_1p8` = S2MPS23 LDO20 (ctrl 0x58) and `i2c_1p8` = LDO26
  (nfc_pvdd). INT is gpa2-7, LED_EN gpg0-4, FLASH_EN gpb5-3.
- LDO20 support was added to `t2s_s2mps23_ldo25` (compatible
  "t2s,s2mps23-ldo20"). On the phone the enable readback is 0xEC = enable
  bits set + 1.8 V - exactly the value LDO26 shows while powering working NFC.
  So the chip has both documented rails.
- Still no I2C response: `i2cdetect -y -r 3` shows only the NFC chip (0x2b,
  UU); 0x29 and 0x39 both NAK. The driver probes and powers, then
  `failed to read chip ID`.
- Open leads, in order:
  1. The stock bus node sets `samsung,scl-clk-stretching`,
     `samsung,check-transdone-int` and `samsung,reset-before-trans`; the
     mainline `i2c-exynos5` driver implements none of them. The stock driver's
     stretch handling waits for MASTER_ST_INIT after each transfer, which a
     slow optical sensor can need. Next test: add the stretch wait (or test
     the ALS with an i2c-gpio bit-banged bus on the same pins).
  2. Configure gpa2-7 as EINT input (stock pinctrl "default"/"idle") and
     request it in the driver.
  3. Verify with i2c-gpio at 100 kHz on the same pins (requires temporarily
     disabling the NFC bus) to separate controller timing from chip/power.
- Phone went offline (suspend) in the middle of the hardware work; all of the
  above is ready to continue when it is reachable again.

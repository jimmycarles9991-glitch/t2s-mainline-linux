# DP-out (wired external display) — bring-up map

Started 2026-12-07. Goal: DisplayPort Alt Mode over USB-C (wired DeX path,
lanes are on this board per user) from mainline Linux.

## Hardware (from stock DT `reference/stock-device-tree/live.dts`)

| Block | Value |
|---|---|
| DP controller | `displayport@0x10AB0000`, reg size `0x6da8`, IRQ SPI 345, clock id `0x2bd` (CMU, "aclk") |
| DP PHY window | second reg `0x10AE0000` size `0x263c` (programmed by DP cal code, no separate PHY driver node on 2100) |
| USB-C mux select | `dp,usb_con_sel` = gpm17-0 (orientation/lane-swap select) |
| SBU switch | `dp,sbu_sw_sel` = gpp12-0; pinctrl `sbu-sel` |
| AUX switch OE | `dp,aux_sw_oe` = gpp13-3; pinctrl `aux-oe` |
| sysmmus | 4 entries on DP node (`iommus = <0xf2 0xf3 0xf4 0xf5>`) |
| Misc | `dp,dex_fhd_support` (DeX is FHD here), `samsung,tzmp` |

## Architecture (vendor)

- Vendor driver: `reference/samsung-stock-kernel/drivers/video/fbdev/exynos/dpu30/`
  — `displayport_drv.c` (5273 lines: link training, EDID, modes, DeX state
  machine), `displayport_edid.c`, `displayport_aux_client.c`,
  `cal_2100/displayport_reg.c` (2364 lines of register sequences),
  `cal_2100/regs-displayport.h` (SYSTEM_* map: VERSION 0x00, SW_RESET 0x04,
  CLK_CONTROL 0x08, BANDWIDTH 0x0c, LANE_COUNT 0x10, FUNC_EN 0x14/0x18/0x1c,
  MISC 0x24, HPD 0x28, PLL_LOCK 0x2c, IRQ 0x100).
- Standalone PHY driver `phy-exynos-displayport.c` (175 lines) is only a
  PMU isolation bypass; on 2100 there is no DT node for it — isolation/PHY
  programming lives in the DP cal code. Verify before relying on it.
- **Video input is DECON, not memory:** `decon_displayport.c` — DECON has
  `DECON_OUT_DP` output mode; DECON composes windows (DPP) and streams
  pixels to DP over the internal bus, frame-done IRQs drive DP vsync.
  Our mainline scanout driver (`exynos2100_scanout.c`) programs DECON/DPP
  for DSIM today; DP-out needs a DECON_OUT_DP mode in it (mirror or
  second output) — the hard integration point.
- Alt-mode entry: USB-C attach handled by MAX77705 MUIC/CCIC:
  `drivers/usb/typec/maxim/max77705_alternate.c` (1898 lines) +
  `max77705-muic-ccic.c`. Samsung's stack detects a DP partner over CC,
  then DP driver is told to init; mux/SBU/AUX GPIOs are driven by the DP
  driver itself (`gpio_sw_oe/sw_sel/usb_dir` in displayport_drv.c ~3209).

## Milestones

- [x] **M1: probe — DONE (ctrl window).** v122 hang root cause was
  **DPUB powered down**, not S2MPU: bare readl with PD down stalls the
  interconnect. Stage B–D experiments (exynos-s2mpu.c, logs in dmesg):
  SET_S2MPU "DPU" opens = `0x702` in every PD state (LK left ctrl open;
  pd-dpub has no S2MPU block, `0x2003`; pd-hsi0 full tz cycle works but
  doesn't change opens). The HSI0 wakeup SMC cycle wakes DPUB as a side
  effect; after that, ctrl SYSTEM regs read sane from /dev/mem and from
  the probe driver (v124 stage E, node enabled, ctrl-only):
  VERSION=`01040110`, LANE_CNT=2, HPD_CTRL=`1a5e0000`, PLL_LOCK=0.
  **Phy window (0x10ae0000) faults** (userspace SIGBUS, kernel readl
  hangs) — its clock/S2MPU prerequisites are the next blocker (M2).
  Check: `dmesg | grep t2s-dp`, `cat /sys/kernel/debug/t2s-dp/regs`.
- [ ] **M2: link training skeleton.** Port minimal init from
  `cal_2100/displayport_reg.c` + AUX reads (DPCD), EDID read via AUX.
  DRM bridge/connector stub registering a modeset-less connector.
  Mux GPIOs (gpm17-0, gpp12-0, gpp13-3) driven like vendor.
- [ ] **M3: picture.** DECON_OUT_DP in scanout driver: route DPP output
  to DP instead of DSIM (mirror internal panel first), DP timing from
  EDID preferred mode limited to FHD. This is the risky unknown
  (DECON output-select registers are in vendor `decon_reg.c`).
- [ ] **M4: alt-mode entry.** Minimal MAX77705 MUIC CC handling port:
  detect DP-capable sink, flip mux by orientation, call M2 init.
  Our kernel already talks to MAX77705 charger regs (t2s_usbphy).
- [ ] **M5: polish.** Hotplug IRQ (SPI 345) + HPD, modesetting via DRM,
  GNOME extended display, remove DeX-specific assumptions.

## M2 findings (2026-12-07): AUX blocked by alt-mode entry

- DPUB wakeup via SMC (s2mpu initcall stages B–D; SET_S2MPU "DPU" always
  0x702 — LK left ctrl window open; pd-dpub has no S2MPU block).
- Mux GPIOs owned by probe driver (aux_oe gpp13-3 low=on, sbu_sel gpp12-0,
  usb_dir gpm17-0 in). AUX DPCD read transplanted from vendor cal
  (cmd 9, defer, 1800us timeout): all 4 sbu×pn_inv combos → CMD_STATUS=2,
  RX buffer 0xFF (nothing replies), HPD_STATUS=0.
- **Blocker: PD alt-mode entry never happens** (no MUIC/PD driver).
  MUIC (MAX77705, I2C 0x4A) NACKs on all buses from userspace — held
  unpowered until enabled (vendor enables via PMIC path in probe).
  usb_dir pin reads static 1 (PDIC not driving it).
- M4 scope: (1) MUIC power/access (vendor muic probe init sequence;
  ACPM vs I2C routing on exynos2100), (2) minimal CCIC PD TX/RX +
  DP Status/Configure VDM exchange (vendor max77705_alternate.c
  process functions as spec), (3) then AUX/EDID/link-training work.

## M4 findings (2026-12-07): MUIC accessible, PD contract needs AP state machine

- MUIC is I2C **0x25** on bus1 (vendor `I2C_ADDR_MUIC (0x4A>>1)`), alive:
  HW_REV=0x1a FW=0x65.18. (Probing 0x4A was the 8-bit form — wasted an hour.)
- Access path = opcode mailbox: write block to reg 0x21
  `[opcode, data...]`, write 0x41=0x00, read response from 0x51.
  Phase-1/2 driver in tree (`kernel/drivers/max77705-muic/`): status
  dump, vendor INT_M masks, SET_ALTERNATEMODE (0x55/0x08), CCCTRL1_W
  (0x0C/0x1F), ENABLE_DETECTING_SHORT (0x56/0x07), poll PD/VDM/CC ints
  and dump opcode blocks. All opcodes ACK.
- With VBUS on (role=host, kill ttyGS0 holder first): VBUSDet=1,
  Vconn on, CC analog bits flip with plug orientation, UIC_INT fires —
  but FW CC attach never latches (CC_STATUS0 CCStat=0) and PD_INT never
  fires; dock also fails USB enumeration (-71). CCIC reset (reg
  0x80=0x0F) + full vendor init sequence replayed from userspace:
  same result. The FW evidently needs the AP-side PDIC state machine
  (vendor max77705_usbc.c opcode queue + pd.c/altmode.c: answer
  SRCCAP_REQUEST, send SourceCap via SET_SRCCAP, drive VDM exchange
  Discover Identity→SVIDs→Modes→Enter→DP Status→Configure).
- **M4 proper = transplant minimal PDIC AP driver** (opcode queue
  worker + pd contract + DP alt-mode VDM sequence from vendor
  alternate.c process_* functions), then AUX/EDID/link-training.
  Multi-session. DisplayLink (UDL in img) is the shortcut meanwhile.

## M4 phase 2/3 state (2026-12-07 evening)

- MUIC opcode mailbox transport works from kernel driver (probe sends
  CCCTRL1_W=0x1F, SET_ALTERNATEMODE, DETECTING_SHORT, SET_SNKCAP (DT
  blob), SET_SRCCAP (1xFPDO 5V/1.5A) — all ACK). Dock attach latches
  (CC_STATUS1 SOURCE bits, Vconn, VBUSDet with role=host flip; note the
  ttyGS0-holder kill needed before role flip).
- FW PD engine: dock SourceCap arrives (PD_INT PDMsgI at flip, PD
  contract runs inside FW; PD_STATUS0 is a FW *event code*, not raw PD).
  But polling the mailbox at 100–500ms cadence reads stale responses —
  vendor design is IRQ-driven (gpa1-6): APCmdResI (UIC_INT bit7) signals
  opcode responses, PDMsgI carries event codes, SRCCAP_REQUEST (0x32)
  select returns ff until SNK ready state.
- **Phase 3 (next build)**: rewrite t2s_max77705_muic as IRQ-driven
  PDIC client: threaded IRQ on gpa1-6, opcode queue with completions,
  handlers: GET_SRCCAP (0x31) after SourceCap event → select PDO via
  0x32 → PS_RDY → VDM exchange (Discover Identity/SVIDs/Modes/Enter/
  DP Status/Configure per vendor alternate.c process_* functions,
  payloads via 0x48 SET_VDM_REQ / 0x4b GET_VDM_RESP mailbox). Then
  AUX should work; EDID via I2C-over-AUX; link training; DECON_OUT_DP.

## M4 phase 3 state (2026-12-07 late)

- Driver rewritten IRQ-driven (shared dispatch for IRQ + 100ms poll;
  gpa1-6 IRQ works threaded, pinctrl-0 must NOT be set — probe fails
  -22 on muxed-EINT apply). Opcode sync via APCmdResI completions
  (FW responses take ~1-2s; sync timeout now 3s).
- Dock attach: CC analog bits + VBUSDet/Vconn respond to plug/VBUS,
  UIC/CC ints fire, but FW CC attach state (CC_STATUS0 CCStat) never
  latches and PD_INT never fires after boot-time events — even after
  CCIC reset (reg 0x80=0x0F) + full vendor init opcode sequence
  (BCCTRL1/2, CCCTRL1=0x1F, SET_ALTERNATEMODE, DETECTING_SHORT,
  SET_SNKCAP, SET_SRCCAP) replayed from userspace. STATUS1 shows
  Vcn+bit1 (SOURCE-like) post-reset but STATUS0 CCStat stays 0.
- Missing piece is some FW/CC init precondition (candidates:
  OPCODE_CTRL1_W/CTRLREG_INIT_W sequence from usbc probe, or AP must
  ack CC_INT storm in a specific way). Next session: read vendor
  max77705_usbc_probe + cc_init fully for the exact init writes, and
  check p3s downstream kernel (linux-samsung-p3s) MUIC handling.
- Driver in tree handles: probe init opcodes, PD event logging,
  GET_SRCCAP→select PDO1 on SRC_CAP_RECEIVED, PS_RDY contract log.
  Phase 3b (VDM exchange) not started.

## M4 phase 3 findings (2026-12-08)

- IRQ-driven driver works (threaded gpa1-6, shared dispatch with
  100ms poll; pinctrl-0 must NOT be set or probe fails -22).
  Opcode sync fixed (op_lock dropped during wait; FW responses
  take ~1-2s regardless).
- FW CC attach will not latch: with dock plugged + VBUS on, analog
  CC bits + UIC/CC ints fire, STATUS1 shows Vcn+SOURCE-like bits,
  but STATUS0 CCStat stays 0 and PD_INT never fires after boot —
  across CCIC reset, full vendor init opcode replay, both plug
  orientations, and role device/host. Dock USB enumeration also
  fails (-71). Missing FW precondition unknown (candidates:
  CTRLREG_INIT/CTRL1_W sequence from usbc init, or dock needs PD
  contract power sequencing we haven't replicated).
- **Next diagnostic**: capture Android's own MUIC/PDIC logs with the
  same dock attached (adb `su -c dmesg | grep -iE "muic|pdic|alt|dp"`)
  to see the expected init/contract sequence, then mirror writes.
- Parked here 2026-12-08. Driver remains in tree (observer + init
  opcodes at probe, inert otherwise).

## Parked (2026-12-08)

DP is parked after phase 3: driver (IRQ/poll dispatch, opcode sync,
PD contract flow) is in tree and boots clean, MUIC comms all work,
but FW CC attach won't latch under Linux (analog CC present, UIC/CC
ints fire, CCStat stays 0, PD_INT silent after boot events) despite
CCIC reset + full vendor init replay. Android reference flow captured
via wireless adb (attach→SINK→SourceCap→PS_RDY 300ms→DR_SWAP→VDM
Discover Identity VID 0x57E→SVID 0xFF01→Modes 0xC05→Enter→DP Status
PinAssign D→Configure→HPD→DPCD read). To resume: find the missing FW
CC-latch precondition by diffing vendor usbc/cc/pd init writes against
ours line-by-line, or transplant vendor PDIC AP stack wholesale.
DisplayLink (UDL in img) remains the working external-display path.

## M4 phase 3 outcome (2026-12-08)

- IRQ/poll dispatch + opcode sync (3s timeout, lock dropped during
  wait) in tree; PD contract flow coded (SRC_CAP_RECEIVED ->
  GET_SRCCAP -> select PDO1 -> PS_RDY log).
- FW CC engine does not latch attach under Linux after our CCIC
  reset experiment (reg 0x80=0x0F): fresh replugs show analog CC
  bits + CC_INTs but CCStat stays 0 and PD_INT never fires. Boots
  with dock pre-plugged show retained SINK latch from Android.
- **Next diagnostic**: dump all MUIC direct registers (0x00-0xFF)
  under Android (unbind dummy driver, i2cget sweep, rebind) vs Linux
  values; the diff names the missing FW config write(s). Do NOT
  write opcodes from Android userspace (malformed writes rebooted
  the phone once already).

## M4 phase 3 outcome (2026-12-08)

- IRQ/poll dispatch + opcode sync (3s timeout) in tree; INT_M masks
  corrected to Android readback (UIC=04 CC=20 PD=00 VDM=F0).
- FW CC attach still won't latch on fresh replug under Linux
  (analog CC bits + CC_INTs fire, CCStat stays 0, PD never starts),
  even after CCIC reset + full vendor init opcode replay and
  AUTOIBUS/FACTORY_TEST opcodes. Boots with dock pre-plugged show
  retained SINK latch from Android session (CC0=0x51).
- Android reference (wireless adb, dock attached, DeX up):
  STATUS0=0x4A STATUS1=0x09 PD0=0x11 PD1=0xD7 (ENTER_MODE+DFP),
  BC=0x80; flow attach SINK -> SourceCap (50ms) -> PSRDY (300ms,
  FW auto-select) -> DR_SWAP -> VDM Identity (VID 0x57E) -> SVID
  0xFF01 -> Modes (0xC05) -> Enter -> DP Status (PinAssign D) ->
  Configure -> HPD Attention 0x9A -> DPCD read OK.
- **Next**: read Android CTRL regs (BCCTRL1/2, CTRL1/2/3, CCCTRL1/2/3
  via opcode reads with -f under Android, reads only) and diff vs
  Linux readbacks (BCCTRL1=c5/00, CTRL1=00, CTRL2=80, CTRL3=36,
  CCCTRL1=1f, CCCTRL2=04, CCCTRL3=ef). The diff names the missing
  config write. Careful: malformed opcode writes rebooted Android
  once — reads only, correct syntax.

## M4 phase 3 SOLVED (2026-12-08) — PD contract + DP alt-mode entry works

Live sequence that worked (dock PSU-connected + powered):
1. **Dock must be powered by its own PSU** — unpowered dock PD chip is
   dead (no Rp/VBUS/caps); this was half the "FW won't latch" mystery.
2. **CTRLREG3 lock_error_en clear** (vendor probe-end
   `pdic_manual_ccopen_request(0)`): read op 0x1C, if bit1 set write
   0x1D with bit1 cleared. With lock set, FW CC engine never latches.
   Observed stuck at `CC_STATUS0=0x51` even with cable out.
3. Contract: SRC_CAP (0x0B) -> SRCCAP_REQUEST (retry on 0xFF) ->
   PS_RDY (0x01) -> FW also sends DR_SWAP req (0x07, auto-handled).
4. **SET_ALTERNATEMODE (0x55) payload must be 0x03 (SRC_VDM)**, not
   raw ALTERNATE_MODE_START 0x08 (that's AP-side bitmask). With 0x08,
   SET_VDM_REQ returns SinkTxNg (0xFE) forever.
5. VDM seq (opcode 0x48 SET / 0x4B GET; GET resp VDO1 at resp[8..11]):
   Discover Identity (VID 0x057E) -> SVIDs (FF01) -> Modes (0xC05:
   DFP pins C|D) -> Enter Mode -> DP Status fetch (VDO 0x1A: conn,
   enabled, multi=1, HPD=0) -> Configure pin D (cfg VDO 0x806) ACK.
6. Driver now codifies all of the above (img fbbe19d9, 2026-12-08);
   serialization rework img 9918bbcd (single pd_work flow + retries).
7. **AUX SOLVED (2026-12-08)**: the PHY window is gated by PMU
   isolation (combo-PHY node `pmu_offset_dp=0x730`): set PMU
   0x15860000+0x730 bit0 → window readable (reads before that hang
   the bus — killed phone 3×). Then vendor phy_init_setting
   (CMN0008 AUX_EN, CMN000A TX level 0xF, CMN00BD reset deassert,
   PLL divs) + **lane mux** (CMN00B8/00B9: pin D + orientation →
   0xC or 0x3) makes AUX work: DPCD rev `12 14 c2 81`. Lane mux was
   the final gate. All codified in t2s_dp_probe aux xfer path
   (img 27887f4e) incl. EDID read (I2C-over-AUX, vendor sequence).
   HPD_State still 0 in DP Status (dock-side, may follow link training).

## M2/M4 DONE (2026-12-08): link trained HBR2x2

Winning sequence (manual triggers, debugfs):
1. MUIC alt-mode Configure pin D (automatic, see above).
2. Combo PHY enable steps 1-5 (gen2-v4 transplant: ctrl_pma_ready
   (2ms reset release!), aux_force_off, default_sfr_update,
   lane_mux_sel, rst_release) -> LCPLL locks. PHY window needs
   PMU isolation (0x730) released before ANY access or reads hang.
   combo_ctrl (0x10c00000) must be mapped non-exclusively
   (t2s_usbphy owns it; -EBUSY otherwise -> NULL deref panic).
3. Train trigger: DP-cal init_setting + lane mux (CMN00B8/B9 by
   orientation) + PCS lane map (0x3004: sw=1->0x1023, sw=0->0x2310)
   + reset-toggle per rate + DPCD bw/lanes + TPS1 CR loop +
   TPS4 EQ loop with vendor phy_tune table -> LINK TRAINED.
- AUX PN_INV invariant: pn_inv = sbu_sel XOR usb_dir (auto: 0).
- Monitor: Samsung C24F390, EDID 1.3 + CTA ext; modes 1080p60
  (148.5MHz) and 1080p72 overclock (210.25MHz, CTA DT at 0x5a).
- HPD_State in DP Status stays 0 even when trained (dock quirk);
  training succeeds regardless.
- REMAINING: M3 DECON_OUT_DP routing + DRM connector; automate
  combo+train on alt-mode entry (currently manual debugfs).

## M3 map (picture path, researched 2026-12-08)

- DP video source = **DECON2** (0x19F02000; DEFAULT_DECON_ID=2,
  SST1_DECON_ID). DECON0 drives DSIM panel (our scanout driver).
- Routing: DECON2 DATA_PATH_CON (0x200) = NOCOMP_DPIF (full write,
  COMP_OUTIF_PATH bit3) + DPIF_SEL(2)=SEL_DP(2) in DECON_SUB block
  (DPIF_OFFSET(2)=0xC000 from sub base).
- DP ctrl video: displayport_reg_set_video_configuration (SST1
  timing from EDID mode, TU/M-N), set_video_clock, set_active_symbol,
  then start. Vendor cal in cal_2100/displayport_reg.c:1504+.
- DECON2 window/DPP config mirrors scanout driver's DECON0 win2
  programming (regs-decon.h offsets are per-DECON stride 0x1000...
  actually DECON2 base = DECON0 base + 0x2000).
- Implementation plan: extend t2s_dp_probe with (a) combo+train
  automation on alt-mode entry, (b) EDID mode parse (1080p60
  default; 72Hz CTA DT available), (c) DP video config writes,
  (d) DECON2 minimal window + static test fb (dma_alloc), verify
  on monitor; then wire DRM connector in scanout driver.

## Shortcut available now

DisplayLink over USB host: `CONFIG_DRM_UDL=y` (built since v122) +
USB host role flip. Any DL-3x50/DL-6950 dongle = external display with
zero DP work. Native DP (above) remains the proper path.

## Unknowns / risks

- DP aclk gate state under our boot (M1 answers).
- DECON→DP output routing registers (vendor decon_reg.c, not yet read).
- SysMMU entries for DP (4 of them) — driver may need them mapped or
  bypassed; our kernel has exynos-iommu for other blocks.
- TZMP/security: DP node has `samsung,tzmp` — hypervisor may reject
  some windows (like AUD S2MPU 0x702 saga). M1 reads will show it
  (reads returning garbage/0x702-style faults vs clean VERSION).

Reference trees: stock kernel `reference/samsung-stock-kernel/`,
stock DT `reference/stock-device-tree/live.dts`.

## 2026-12-09: full-screen picture (AFBC_EN was the garbler)

- BIST at 1080p SST = full bars (SST/TU/link fine).
- DPP2 BASE must be carveout *physical* (vendor dpp node has no
  iommus); IOVA gave mumble line. fb mapped via ioremap of
  fb_scanout+32MB (pool base is live panel fb).
- RDMA_IN_CTRL_0 AFBC_EN=1 (Android-verbatim) AFBC-decoded our raw
  fb -> checker strip ~15% height. Clearing bit1 (0xff400100)
  = full-screen red/blue halves. DPP IRQ clean 0x10001 after.
- DECON2 VCLK measured 148142kHz (59.8552fps @2200x1125, 60s);
  SST stream_clk matched to it (may be unnecessary now - retest
  at 148500 later).
- WINCON win1 enable (Android 0x71) stalls framing (FRAME=1,
  DPP DEADLOCK): ch7 has no DPP data. win1 stays disabled.

## 2026-12-09 (later): DRM connector works (plug-in modeset)

- Second simple-display-pipe + DisplayPort connector in
  exynos2100_scanout; modeset deferred to delayed work (3s),
  video_start exported from t2s-dp (mux_on required in work
  context; get_modes context mux_on hangs).
- Hangs bisected via pstore: manual drm_crtc_send_vblank_event
  in update double-sends with core fake_vblank (Oops+oops=panic).
  Removed; fake_vblank delivers. hrtimer vblank for pipe2.
- EDID: AUX dead at get_modes (no mux) -> CVT fallback mode;
  post-train EDID read cached in dp driver for later probes.
- Plug-in: contract -> hotplug -> modeset -> desktop live
  (scribble proof). Settings primary/scale reconfigure hangs
  (disable-path commit) - known issue, avoid.
- fb pool enlarged 64MB -> 96MB (0xfa000000..0x100000000):
  mutter dumb allocs exhausted 64MB (ENOMEM spin).

## 2026-12-09 (vblank root cause, DP parked)

- Live flips never complete: mutter commits time out
  ("commit wait timed out" 10s cadence). Root cause: simple-pipe
  crtc1 has vblank initialized but no get_vblank_counter ->
  drm_update_vblank_count diff=0 forever (hrtimer fires,
  handle_vblank runs, count frozen). wait_for_vblanks stalls.
- vblank_on in enable was WRONG fix (private refcount games):
  reverted. Fallback = 42deb65-equivalent (static display,
  no plug hang).
- Proper fix options when resumed:
  A) manual crtc for pipe2 with get_vblank_counter returning
     hrtimer-fed atomic counter (drop simple pipe for pipe2).
  B) cs->no_vblank=true in pipe2 check + enable_vblank return
     -EINVAL (fake_vblank delivers, wait_for_vblanks skips).
  Option A cleaner.
- Settings primary/scale reconfigure hangs - likely same
  vblank/commit area + panel disable cycle; revisit with A.

## 2026-12-09 (vblank fix candidate + panel 120 regression)

- Simple-pipe crtc has no get_vblank_counter -> core count never
  advances -> commit waits time out. Fix candidate: pipe2 check
  sets cs->no_vblank=true (fake_vblank delivers) +
  enable_vblank=-EINVAL (wait_for_vblanks skips). Untested.
- Panel 120Hz: persistent orange after switch (worked in v123).
  Vendor sequence identical; suspect DSIM write failures in
  refresh work (check "panel refresh -> 120 Hz ret N").

## 2026-12-09 (manual CRTC + vblank, train EQ regression?)

- Manual CRTC for pipe2 (simple pipe has no get_vblank_counter):
  hrtimer increments atomic64 counter + handle_vblank; enable
  holds vblank ref (offdelay>0 skip-enable workaround);
  atomic_flush arms event (drm_crtc_arm_vblank_event).
- Flip events then delivered; mutter flips live (buffer-age
  damage strip was the frozen-counter symptom).
- Panel 120Hz regression was post-v123 sleep/displayon cycle
  (refresh work cancelled by disable + blanked early-return);
  fixed by restoring v123 enable/disable + reschedule guards.
- Train EQ intermittently stuck at 0x11 (CR done, no EQ) after
  many replugs/power cycles - likely sink/cable state; power
  cycle monitor + replug (flip orientation) recovers.

## 2026-12-09 (live flips work; lag + primary-toggle hang)

- Manual CRTC: flip events deliver (arm in atomic_flush),
  mutter flips live (~15-20fps on window drag = CPU software
  rendering of dumb buffers, not kernel pacing).
- Toggling Primary Display to DP-1 in Settings hangs the
  kernel (disable-cycle commit wedge, no stack captured -
  read pstore console IMMEDIATELY after hang-reboot next time).
  Workaround: leave Built-in as primary (default Join works).

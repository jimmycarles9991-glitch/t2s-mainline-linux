# S21+ Linux Audio Debug Status

Updated: 2026-11-11

## Goal and current result

Get the Galaxy S21+ (SM-G996B, Exynos 2100) speaker working under EndeavourOS aarch64. Progress this session: the firmware search-path bootarg is live, and the Calliope now boots far enough to report dump buffers (it never did in #50) — but `wireplumber` panics the kernel on a dump PCM's `hw_params` memset, fixed in #52. Playback itself still ends in `Write error: -5, Input/output error`.

## Known playback route

Set the ABOX mixer route before testing:

```sh
amixer -D hw:0 cset name='ABOX SPUS IN0' RDMA
amixer -D hw:0 cset name='ABOX SPUS OUT0' SIFS0
amixer -D hw:0 cset name='ABOX UAIF2 SPK' SIFS0
speaker-test -D hw:0,0 -c 2 -r 48000 -F S16_LE -t sine -f 440 -l 3
```

All three controls read back at the intended values. The PCM front end is 48 kHz, S16_LE, stereo. The UAIF2 backend is configured from the Android reference as 48 kHz, 32-bit, 4-channel, BCLK 6.144 MHz. UAIF2 pins switch to `aud-i2s2-bus` while a stream is active. The route and clocks therefore reach the expected stream configuration, but this does not establish that samples reach the speaker.

## Kernel changes and images

The active work is in `/home/tom/s21/linux`.

- `sound/soc/samsung/exynos2100_madera.c`: UAIF2 backend parameters are 4-channel/32-bit; DAI format is DSP_A; CS35L41 sysclk setup is configured for the Android BCLK.
- `sound/soc/codecs/cs35l41.c`: synchronizes the CS35L41 speaker rate control with its selected SCLK reference.
- `sound/soc/codecs/cs35l41-lib.c`: diagnostic build defers the internal-boost PUP_DONE wait until playback, because the amps timed out waiting for a clock before UAIF2 started.
- `drivers/clk/t2s_uaif2_clk.c`: custom UAIF2 divider support used for the 6.144 MHz backend clock.
- `drivers/base/firmware_loader/main.c`: logs firmware lookup paths and errors.
- `fs/kernel_read_file.c`: latest diagnostic build logs whether firmware lookup fails at `filp_open`, kernel read, or security hooks.

Images built during the investigation:

- `boot-mainline47defer-pup.img`: deferred CS35L41 PUP_DONE wait; booted, but was packaged with an older DTB.
- `boot-mainline48fwdiag.img`: firmware lookup-path logging; also had the stale DTB.
- `boot-mainline49fw-audio-dtb.img`: diagnostic kernel and DTB rebuilt from the current DTS, which includes all 20 ABOX `ext-bin` entries.
- `boot-mainline50fw-stage-diag.img`: current DTB plus firmware open/read/security-stage diagnostics. SHA-256: `ae96b779c80e5da1e5dade3d4767e55ccd422d5d76d007f119783e3431b5aed8`.
- Current DTB source artifact: `t2s-audio-current.dtb`; verified to contain 20 `samsung,abox-ext-bin` nodes.

The latest phone output contains the stage-diagnostic strings from #50. Its reported `uname` was not included in that output, but the ext-bin firmware requests are present, so the #49/#50 DTB with ext-bin entries is active.

## Firmware discovery and status

The active DT contains 20 ext-bin entries. Their `samsung,area` is DRAM area 1; offsets include `txse1.bin` at `0x01800000`, `txse2.bin` at `0x01b00000`, and `txse4.bin` at `0x02000000`.

The active Android vendor slot was unpacked from `/dev/sda28` with `lpunpack` and extracted as EROFS. Its audio blobs were copied into `/usr/lib/firmware` (also visible at `/lib/firmware`). ABOX now loads these files:

- `dax_param.bin`
- `AP_AUDIO_SLSI.bin`
- `APBargeIn_AUDIO_SLSI.bin`
- `APBiBF_AUDIO_SLSI.bin`
- `APDV_AUDIO_SLSI.bin`
- `SoundBoosterParam.bin`
- `bidirmic.bin`
- `rxse.bin`
- `avsyncmix.bin`

`ATUNE_Param.bin` is absent from the extracted vendor firmware and ABOX reports it missing.

These files are present, readable from the shell, and visible through `/proc/1/root`; `stat` showed regular files with the same device and inode through both paths. `/lib` is a symlink to `usr/lib`, and `/lib/firmware` is on the root ext4 loop filesystem.

Despite that, ABOX firmware loading fails with `-40` (`ELOOP`) for:

- `txse1.bin`
- `txse2.bin`
- `volumemonitor.bin`
- `sb_music.bin`
- `sb_others.bin`
- `sb_ll.bin`
- `listenbackeffect.bin`
- `a2dpcom.bin`
- `APVD_AUDIO_SLSI.bin`
- `txse4.bin`

The latest #50 logs show the error at `initns filp_open`, for every search candidate, including the final direct path such as `/lib/firmware/txse1.bin`. The working files use the same directory and are successfully opened. The latest stage logs did not report a security-hook or file-read failure, pointing to path resolution in the init filesystem context as the current firmware-loading problem.

## DSP and amplifier errors

The Calliope firmware identifies as OYC0. Its runtime log reports `C2C IPC Send error, data queue overflow!` on core 1 during initialization and multiple `Calliope vendor class1 is empty` messages. The empty class1 addresses include regions corresponding to blobs that fail to load (for example, `0x81800000` for `txse1.bin`). On playback, the kernel reports `undefined exception(0x5, 0xffffffff, 0x8005e3cc)` from Calliope. Playback then stops with EIO.

The two CS35L41 amps at I2C addresses `4-0040` and `4-0041` previously timed out waiting for PUP_DONE and PLL_LOCK. The diagnostic kernel defers that wait, eliminating the timeout but not restoring audio. Do not treat the deferred-wait workaround as a completed amplifier fix.

## Next steps

1. #52/#53 results:
   - **All 20 ext-bin blobs load**; `-ELOOP` fully solved by `firmware_class.path=/usr/lib/firmware`. Only `ATUNE_Param.bin` missing (absent from the sda28 extraction).
   - abox_dbg works in #53 ("min debug dump"); `/proc/abox/debug/calliope_{log,dram,sram}` readable.
   - Calliope still reports `undefined exception(0x5, 0xffffffff, 0x8005e3cc)` right after "Main init completed! Go processing!" -> playback EIO.
   - Calliope log analysis (calliope_log.bin): core0 faults at 0x8005e3cc where the loaded `calliope_dram.bin` has 0xffffffff (data). DRAM layout verified correct: calliope_dram.bin @0, calliope_dram_2.bin @0x280000, all 20 ext-bin offsets match stock exactly. So the DSP jumped into garbage - config problem, not load problem.
2. Root-cause candidates found by DT diff vs stock (fixed in #54, DTB-only, kernel = #52):
   - `abox-tplg@0` node missing -> `abox_tplg.bin` (DSP processing graph) never loaded. The "Go processing!" threads walk an empty graph. **Prime suspect.**
   - `abox-vss@0` node missing -> "vss parameter(0x0) alloc"; VSS magic page never zeroed.
   - `abox-effect@18e2e000` node missing.
   - abox props missing: `samsung,pm-qos-aud/int/stable-min`, `samsung,abox-llc-way`, `samsung,quirks` ("try to asrc off", "silent reset").
3. #54 result: abox-vss probed (magic-offset OK) but **zero tplg activity** - the abox-tplg component never probed because the sound card never bound it. Stock sound node carries `samsung,aux = <&abox_effect &abox_tplg>` and exynos2100_madera.c:2074 parses it into `aux_dev[]` (MADERA_AUX_MAX=2). Fixed in #55 (`boot-mainline55aux-tplg.img`): labels added to abox-effect/abox-tplg + `samsung,aux` in the sound node.
4. #55 test:
   - Make sure `abox_tplg.bin` is on the phone: `scp fw/abox_tplg.bin root@10.21.0.2:/usr/lib/firmware/`
   - Flash, run the amixer route + speaker-test, `dmesg > /tmp/boot55.log`, scp back.
   - Expect: `abox-tplg: loaded abox_tplg.bin` (it retries 100x1s, so a late push still works, but it must land before the stream opens). Then watch whether `undefined exception 0x8005e3cc` finally stops.
5. #56 result: system **froze** in an infinite failsafe reset loop caused by the "silent reset" quirk added in #54: DSP fault -> abox_failsafe_report(true) latch -> next runtime suspend abox_failsafe_start -> abox_silent_reset (PMU ABOX_OPTION) -> audio subsystem hw reset -> fw reboots -> faults again -> console flooded with t2s DIAG + GPR dumps until wedge. No usable log.
6. #57 (`boot-mainline57no-silentreset.img`, DTB-only): dropped "silent reset" from samsung,quirks (kept "try to asrc off"). Result: system boots and stays alive; one fault + one GPR dump cycle visible at ~6.8 s boot; console still spammy because abox_t2s_diag() runs on every runtime suspend.
7. #58 (`boot-mainline58quieter.img`, Image SHA 7c5cce34…, kernel change only): removed the abox_t2s_diag() call from abox_disable() (debug aid; mdelay(50) + 3 GPR dumps per suspend). Fault-path one-shot GPR dump retained. Flash this, run the route + speaker-test, capture `dmesg > /tmp/boot58.log`, scp back. Then analyze the actual fault (still expected `undefined exception 0x8005e3cc` until the topology/`-19` problem is solved).
8. #57/#58 froze too: #57 (silent-reset dropped) spamming but alive at ~6.8 s (ABOX fault+dump cycle during boot); #58 (t2s_diag removed) froze at ~6.3 s before any ABOX output. Analysis: with the #56 tolerant tplg probe, the topology graph pass still aborts at the first route referencing a DAI the card lacks (ABOX RDMA1 -> -ENODEV), so the component half-loads - widget IPC configs after that point never reach the DSP, and the DSP now faults at boot instead of stream-open, wedging the machine in the fault/dump path.
9. #59 (`boot-mainline59tplgroutes.img`, Image SHA 6623aca0…09cf6, kernel change): soc-topology.c `soc_tplg_dapm_graph_elems_load` now *skips* routes that fail to add (warn + continue) instead of aborting the pass. All widgets/graph configs should now reach the DSP. If the Calliope `undefined exception` finally stops, the chain left is CS35L41 PUP_DONE/PLL on UAIF2. If the DSP is still unhappy, next step is replicating the stock DAI farm (rdma1-11, wdma0-7, uaif0-6 etc.) + BE links in the DTS from live.dts.
10. #60 froze earlier still (~4.2 s, before any tplg output) - freeze point is nondeterministic -> points to the DSP-side debug-register reads (GPR/mem dumps) in the fault/watchdog/panic/standby-timeout paths: reading debug regs of a dead or clock-gated Calliope hangs the interconnect.
11. #61 (`boot-mainline61nodump.img`, Image SHA 35d7a58c…, kernel): all those dump reads removed (fault IPC handler, wdt IRQ + wdt work, panic handler, iommu fault handler, abox_core_standby timeout). Faults now log one line and continue. #60 tplg trace markers retained, so if it still freezes the last `header type N pass M` line shows the spot. ramoops node already present (0x8f000000, console 0x10000) as a fallback diagnostic.
12. #63 result: booted fully (no aux) -> wedge confirmed in the tplg/aux path. Also proved pstore survives warm reboots but NOT the flash cycle: the download-mode kernel overwrites the ramoops region (freeze.txt was full of adbd/recovery logs), so frozen-boot traces can't be recovered across flashing.
13. #64 (`boot-mainline64ratelimit.img`, Image SHA df6dfaaa…6471, kernel): restored samsung,aux (full audio DTB) + ratelimited the route-failure prints (soc-dapm.c + soc-topology.c). Theory: ~500 failed routes x 2 console lines to fbcon at 4.1s held console_sem so long the console looked frozen / deadlocked. If it still freezes, next bisect: samsung,aux = <&abox_effect> only vs <&abox_tplg> only, then instrument abox_tplg_complete/manifest.
14. Known cosmetic: `pcmc clocks absent, pcmc disabled` - our clock-names differ from stock (cpu/dmic vs cp_pcmc/aud_pcmc); revisit only if DMIC/PCMC paths are needed.

15. 2026-12-13 (BYPASS + INJECTION session): two tracks advanced, neither audible yet.
    - REMAP_MASK crack (rproc path): boot-type peek at SRAM 0x159ffc external-aborted
      because ABOX_REMAP_MASK read 0xfff00000 (1MB window) after AUD power cycles;
      vendor patch writes 0xffe00000. With it, both Calliope cores execute crt0.
      The firmware's first DRAM fetch (memset via PLT in crt0's GIC-init helper)
      still external-aborts despite a verified-correct mainline SysMMU table —
      the SysMMU is EL3-owned/secure on E2100 as on E990 (z3s). Firmware
      page-table injection (z3s recipe: hook builder exits at SRAM 0x3210 /
      core1 0x3511c, add phys−IOVA delta 0x0d800000 to DRAM-window L1 section
      descriptors) gets DRAM code executing, but the SoC hard-wedges ~1s after
      core release in all variants (both cores injected, GIC-skip, short poll).
      Parked; code lives in `kernel/drivers/abox2100/` (remoteproc + ASoC trio).
    - Bypass (`kernel/drivers/t2s-abox-bypass/`): RDMA3 streams a verified
      nonzero buffer, CS35L41 amps power/clock (PUP lock, ASP RX enables at
      0x4800 — set them raw over I2C; DAPM never runs), UAIF2 clocks reach the
      amps (stream-start pop heard). But paced MIXP→SIFS0→UAIF2 flow never
      establishes: MIXP sync is DSP-firmware-managed; dummy-start bursts reach
      UAIF2 (overflow + hiss) proving the downstream link, while every paced
      variant tried (SYNC_CTRL/EN/RESTART, ticks, FC3 variants, CNT kicks)
      stays silent or stalls RDMA3. SIFS_CNT0 stock is 0 for the UAIF-fed
      speaker path (Android dumps omit zero regs). Full SFR diff vs Android
      playback dump (`artifacts/android-audio-dump/abox-sfr-play.txt`) shows
      our ABOX regs match except REMAP_MASK (0x28) and DYN_CLOCK_OFF2 (0x38),
      both now set to stock at init. RDMA0/RDMA1 direct routes do not start
      on E2100 (only RDMA3 is live without the DSP).

Current audio outcome: **not working yet** (pop/buzz only; no clean tone on either path).

## Addendum 2026-12-14: web research sweep + direct RDMA8 build

Full research (4 parallel sweeps, raw sources saved in `/tmp/opencode/research-abox/`):

- **nyl Exynos2400** (github.com/nyl/exynos2400-mainline, `exynos2400-next`): speaker
  verified (author-claimed Dec 11-13) via DSP IPC, RDMA5->SIFS0->UAIF3, 48k S16.
  **Dec 14 added `direct_rdma` mode** (commit 81bc721) — after our Dec 10-13 port,
  so our tree was missing it. Pitfalls catalogued: SIFS_FORMAT enum differs per SoC,
  TDM slot saga, period-size cap, UAIF parent must be a running clock.
- **pulpoff E990/E9820** (github.com/pulpoff/linux-r8s, exynos990-abox.c, 2658 lines):
  AP-direct playback **proven by ear** — RDMA8->SIFS1->UAIF2 (chains 8-11 have no
  ASRC; chains 0-7 stall). SIFS_CNT(x)=0, STATUS RBUF_OFFSET/CNT pointer, hrtimer
  period ticks, BIT_CTRL0 DST width. Calls still boot firmware. Bentlybro z3s
  (E990, DSP boot) stays silent at the same SIFS0 serializer wall; y2sios (E990
  AP-direct via RDMA3) read 0 frames — consistent with the ASRC explanation.
- **E2100 downstream working reference**: SalaniLeo/postmarketos-s21plus (t2s
  speaker, user-confirmed 2026-11-18) + PhialsBasement/s21-modem (p3s VoLTE
  speaker+earpiece+mic) — both stock vendor ABOX on Proton 5.4 + 4 patches
  (vts-mailbox-no-mask-read, unbound-prince-t2s incl. 65520B period cap,
  t2s-audio-dt-enable, abox-ctl-deadlock-fix) + failsafe-reset boot ritual.
  No mainline 6.x/7.x E2100 port has audible onboard audio (t2s-mainline,
  omnipha p3s audit: EL2 rejects SET_S2MPU AUD with 0x702, PLL_AUD1 BL31-opaque).
- **AP-direct lineage**: gtactive3 (E9810, proven), Scion starlte (E9810),
  beyond0lte (E9820). Our Dec-10 bypass used RDMA3->SIFS0 (the stalling route).

Bugs found in our abox2100 port while porting the research:

1. `ABOX_CONFIG_SIFS_FORMAT(n)` was `21+n` (E2400 value). E2100 vendor header
   (universal2100 abox_ipc.h): `SET_SIFS0_FORMAT = 0x11`. Fixed (DSP mode).
2. No TDM slot support: BCLK was `params_to_bclk` (1.536 MHz for 2ch S16)
   instead of rate*slots*slot_width. Added `set_tdm_slot`.
3. Period max 256 KiB > BUF_OFFSET hardware max (bits [15:4], 65520 B).
   Capped at 32 KiB; buffer 1 MiB -> 256 KiB.
4. `SIFS_CH_SEL0` written as whole reg (SIFS0 byte) — now per-SIFS byte.
5. DMA mask 36-bit -> 32-bit (RDMA regs are 32-bit; direct uses PA as IOVA).

**direct1 build** (`artifacts/boot-direct1-rdma8.img`, sha256
`24f1d4fdf7c4b57b760647f13e3d25c8b0027f0c83bed1a236c4a5313aae1eda`):
path RDMA8->SIFS1->UAIF2, S32_LE 48k 2ch, direct mode default
(`direct_rdma=1` module param on snd-soc-exynos2100-abox2), DSP mode kept
behind param. Modules: `artifacts/snd-soc-exynos2100-abox2-direct1.ko`,
`artifacts/exynos2100_abox_rproc.ko` (load rproc first — symbol dep).

On-phone test (user flashes; agent does not flash):
```
fastboot flash boot artifacts/boot-direct1-rdma8.img   # host side
scp artifacts/exynos2100_abox_rproc.ko artifacts/snd-soc-exynos2100-abox2-direct1.ko root@192.168.1.66:/root/
ssh root@192.168.1.66
insmod /root/exynos2100_abox_rproc.ko
insmod /root/snd-soc-exynos2100-abox2-direct1.ko direct_rdma=1
cat /proc/asound/cards; amixer -c 0 contents | head -n 100
# LOW volume first (no speaker-protection DSP on direct path):
amixer -D hw:0 cset name='Digital PCM Volume' 80   # adjust to actual control name/range
speaker-test -D hw:0,0 -c 2 -r 48000 -F S32_LE -t sine -f 1000 -l 2
dmesg > /tmp/direct1.log
```
Success = 1 kHz tone audible + RDMA PROGRESS in dmesg. If silent but stream
runs: check UAIF2 CTRL1/SIFS1 regs vs stock play dump, amp slot config
(cs35l41 default RX1=slot0 makes both amps play L — mono but audible).

### direct1 on-device results (2026-12-14, user-flashed #468)

- Card registers, PipeWire streams, `hw_ptr` advances; RDMA8 STATUS/RBUF
  advance, ring buffer contains correct samples (verified via /dev/mem).
  **But silent.** Verified live mid-stream: FC4=4 (RDMA8->SIFS1), SIFS_SEL=8,
  ROUTE=SIFS1, UAIF2 CTRL0=stock 0x01880015, pinmux aud-i2s2-bus applied,
  CMU gates UAIF2 on (0x2028/0x20a0 MANUAL=0/AUTO=0/CG=1), AUDEN sync=1.
- Amp @40: mainline driver never sets ASP clock (simple-card doesn't call
  set_sysclk without mclk-fs) — SP_RATE_CTRL stayed 0x28 (6.144 MHz) and PLL
  REFCLK=0 while we ran 1.536 MHz. Manual poke (RATE=0x1B, PLL cold-start)
  set PUP_DONE, raw status then matched stock — still silent even at stock
  levels (digital 790, analog gain 19; note analog gain defaults to code 0).
- Amp @41 (TOP): never powered (GLOBAL_EN=0, only BOT codec controls
  registered; simple-card multi-codec DAPM issue — BOT alone should sound).
- Phone rebooted once during /dev/mem CMU gate scan (cause unconfirmed,
  pstore empty; avoid bulk CMU reads, single-offset reads were fine before).
- SIFS_CNT=12287 poke: no effect. 4-slot/3.072 MHz live poke: no effect.

### direct2 (2026-12-14): pulpoff-exact electrical config

`artifacts/boot-direct2-s32.img` (sha256 cfd1bcd4…):
- S32_LE end-to-end (stock slot width; BCLK 3.072 MHz for 2ch — pulpoff-proven
  on E990) instead of S16 @1.536 MHz.
- `kernel/patches/0006-cs35l41-s32rx.patch`: CS35L41_RX_FORMATS += S32_LE.
- UAIF hw_params now calls codec set_sysclk (component SCLK PLL/SP_RATE +
  DAI FS-monitor) for every codec DAI — the pulpoff machine-driver step
  simple-card was missing.
Test: flash boot-direct2-s32.img, insmod both .ko (direct2 abox2 +
rproc), `amixer numid1=790 numid2=19`, play S32 tone:
`aplay -D hw:0,0 tone32.wav` (880 Hz, -12 dBFS, 30 s).
## direct3
- direct3 (`boot-direct3.img` sha 9d4833af…): in-driver stage2 unlock,
  dummy-start+flush in prepare, channel-map slots (bot=1/top=0),
  cs35l41 RX_WL clamp 24 (patch 0007). direct1/2 finding: VERIFY+REQUEST
  unlock made tone audible (loud buzz gating, then solid buzz with
  dummy kicks) — remaining buzz = format/slot, addressed in direct3.

### direct4/direct5 outcome (2026-12-14, hardware-verified)

Working chain for clean tone on GNOME/PipeWire (Amberol plays music):
1. **Stage-2 unlock** in-driver (VERIFY signed `calliope_sram.bin` +
   `REQUEST_FW_STAGE2_AP(AUD)` -> 0x0). Without it AUD DMA reads as zeros.
2. **SysMMU VM enable**: exynos-iommu attach skips `__sysmmu_enable` when
   the SysMMU device is runtime-suspended (autosuspend at probe) — rproc
   probe now `pm_runtime_get_sync`s the SysMMU (18d50000.iommu) first.
3. **SysMMU QCH ungate**: CMU_AUD +0x3068/0x306c |= 3 in rproc probe.
   With VM enabled but QCH gated, translations silently return zeros.
4. Dummy-start (LATENCY ASRC8 bit + RDMA DUMMY_START) + SIFS/MIXP FLUSH
   pulse in prepare (stream gating fix).
5. CS35L41: `SP_RX_WL` clamped to 24 (patch 0007), S32 RX allowed
   (patch 0006), codec sysclk set from UAIF hw_params (simple-card never
   calls it), channel-map slots bot=1/top=0.
6. Levels (OneUI-matching, user-verified "much like OneUI"): BOT digital
   raw 790 (817 = 0 dB ceiling), analog gain 14; PipeWire soft volume
   scales below that ceiling. TOP (earpiece) amp not yet in the card
   (simple-card multi-codec limitation) — bottom speaker only for now.
7. Boot image `boot-mainline121usb.img` sha256 64b026ef… (direct5).
   Boot persistence done: `t2s-audio.service` (rootfs.sh.in) insmods both
   modules from /usr/local/lib (pushroot installs them like cpufreq) and
   reapplies OneUI levels (digital 790, analog 14) + PW sink 0.5/unmuted
   every boot; TOP earpiece amp still pending machine-driver fix.

### Mic brought up, then parked (2026-12-14 evening)

Custom machine driver (`t2s-audio-machine.c`, pulpoff-style) replaced
simple-card: **top earpiece amp now binds** (simple-card multi-codec
limitation bypassed), both amps at OneUI levels (digital 790, analog 14),
GNOME/PipeWire output works (Amberol verified by ear).

Mic path implemented (SLIF codec adapted from pulpoff, UAIF6 slave +
NSRC1/WDMA1 direct capture, SMDK clock tree: AUD0 parent 294.912 MHz,
DMIC_AUD /24, DIV2 /4 from DMIC_AUD, SERIAL_LIF /192). Card registers,
capture streams open/prepare/trigger without hanging (after WDMA regmap
ranges fix), SLIF decimators enable (FIFO holds idle -14), **but UAIF6
reports ERROR_OF_MIC and WDMA starves** — no signal crosses SLIF→UAIF6
despite clocks/gates/pinmux/decimator enables all verified live.
Suspects for next session: DMIC_IF/SERIAL_LIF_CORE clock parents
(CMU_VTS mux tree), PDM pad clock routing (SEL_DIV2_CLK), DMIC rail.
Capture code is in-tree but mic is silent; playback unaffected.

### Final state (2026-12-14 late) — speaker DONE, v126 released

This supersedes the two stale notes above ("TOP not yet in the card",
"boot persistence is the next step"):

- **Both speakers work**: custom machine driver (`t2s-audio-machine.c`,
  pulpoff r8s-audio pattern) replaced simple-audio-card — it now binds
  both CS35L41 amps (simple-card silently dropped the second codec),
  sets per-amp sysclk + TDM channel-map in machine hw_params (vendor
  order), and wires the Mic link placeholder. Bottom + earpiece amps
  both at OneUI levels: digital raw **790** (-3.4 dB ceiling; 817 = 0 dB)
  and analog gain **14** on both, user-verified "much like OneUI".
- **GNOME/PipeWire**: "Built-in Audio Stereo" sink appears, Amberol
  playback verified by ear. PipeWire soft volume scales below the ALSA
  ceiling; sink defaults to 0.5/unmuted at boot via the service.
- **Boot persistence**: `t2s-audio.service` (rootfs.sh.in, pushroot
  installs the .ko files to /usr/local/lib like cpufreq) insmods
  rproc -> abox2 -> vts-slif -> machine and reapplies levels every boot.
  Verified: manual level change + service restart -> 790/14 restored;
  full reboot -> card + PW sink present with no manual steps.
- **Release v126** (2026-12-14): `bootlinux.img` sha256
  93d0f7b1f6b95965af062e4a415e99db99e84ea21714aeb8381ec989241ade2a.

### Mic deep-dive findings (for the next session)

Verified live during capture attempts (all single reads, PW stopped):
clocks correct under both parent schemes (LK RCO state and forced AUD0
294.912 MHz with /24, /4-from-DMIC_AUD, /192 dividers), all CMU_VTS +
CMU_AUD gates for SLIF/DMIC_AUD/UAIF6/WDMA on (`0x200000` CG_VAL),
decimators enabled (EN=0xa0030000, CONTROL=0x8c63004c, gains stock),
SLIF CTRL=0x101/DONE=0x11/INPUT_EN=7 readbacks correct, DMIC_AUD FIFO
holds idle -14 (decimator alive but no PDM signal), SAMPLE_PCNT frozen
at 0xffffffff, UAIF6 ERROR_OF_MIC latched, WDMA1 starves (CTRL
self-clears on fault, STATUS frozen) -> ALSA XRUN in ~1 s.
Exonerated: rates (both parents tested), gates, pinmux (dmic groups
applied), VOL_SET (unity), DIFF_MSIF_STR (0 and 2 both tried),
FILTER_CNT (no effect), dummy-start/flush (playback-side gating, not
capture), SysMMU/S2MPU (capture tap via WDMA4 proved DMA works).
Next suspects, in order: (1) DMIC_IF / SERIAL_LIF_CORE clock parents
(CMU_VTS mux tree — vendor clk framework enables aud0/mux_dmic_aud/
mux_serial_lif/dmic_aud/div2/serial_lif explicitly in SLIF startup;
our direct divider writes may miss a mux select that leaves a domain
dead), (2) DMIC rail/MICBIAS power (stock routing names MICBIAS1-3;
if those are ACPM PMIC LDOs they are off at mainline boot — the
sensorhub LDO25 precedent; check with the ACPM peek driver),
(3) PDM pad clock routing (SEL_DIV2_CLK=0x38, PAD_CLK gates verified on).
Suggested first probe next time: scope/logic-analyzer on gpv0-0
(DMIC clock) during capture, and read the full CMU_VTS mux/div tree
against vendor clk set_rate calls in vts_s_lif_soc.c startup.

### Mic session 2026-12-14 evening-2 (parked again, progress made)

- **MICBIAS rail confirmed**: stock `micbias_1p8_pmic` = S2MPS23 **LDO30**
  (ctrl 0x62, enable bits 7:6). OFF at mainline boot (LK leaves it off);
  enabling via ACPM alone changed nothing (still starves).
- **DMIC_IF CONTROL SYS_SEL**: vendor `vts_set_dmicctrl()` RMWs SYS_SEL=4
  (bits[14:12], AUD0 combination) at record start; LK leaves 0 and our
  driver never wrote the register (CONTROL at dmic_if0+0x04). Driver now
  sets SYS_SEL=4 in slif_enable (logged `dmic_if ctrl=00004000`).
- **CONFIG_SLAVE** (SLIF SFR+0x108) now programmed mirroring MASTER
  (OP_C/OP_D/WS_POLAR) as vendor set_params does; LK slave defaults can
  mismatch channels/format.
- **Capture stop/close drain-wait added** (playback-style PROGRESS poll
  before WDMA disable/unmap). Driver-enabled WDMA no longer wedges the
  SoC on close; streams now fail cleanly with XRUN instead of hanging.
- **UAIF6 STATUS is at CTRL0+0xc** (BIT1 ERROR_OF_MIC) — telemetry was
  reading IRQ_CTRL/FILTER_CNT at +8. Correct STATUS shows ERROR_OF_MIC
  latched ~150 ms after MIC_ENABLE; WDMA1 PROGRESS=1 with CNT=0.
  LIF->UAIF6 delivery still broken despite SYS_SEL/SLAVE/LDO30 fixes.
- Next suspects: SERIAL_LIF_CORE divider (candidate CMU_VTS div 0x1810,
  untested), DMIC_IF mux identity (0x1008 assumed; candidates 0x1000/
  0x1010 — live flips during streaming hang the SoC, do not flip live),
  decimator SAMPLE_PCNT/FIFO telemetry (in-driver, during stream only).
- **CMU_VTS safety map (E2100, hard-won)**: safe reads: PLL_CON
  0x600/0x610/0x620, mux 0x1000/04/08/0c/1010, div
  0x1804/08/0c/14/18/1c, gates 0x2000/04/68/0x2104 (all CG_VAL=1 on).
  Toxic reads (hard hang): 0x1014, 0x1820. ABOX/VTS SFR reads hang when
  the block is gated at idle — only read during active streams.
- Phone modules after session: slif a120e064 (SYS_SEL+SLAVE+tele-safe),
  abox2 a7690f6b (drain fix). Mic still silent; speaker unaffected.

### Mic session 2026-12-15 (parked again — VTS core domain)

Progress this session (all in-tree, modules on phone):
- LDO30 micbias confirmed off at boot; enabling alone insufficient.
- DMIC_IF CONTROL SYS_SEL=4 was being written to the WRONG block
  (sys 0x15511004); correct block is dmic_if0 @0x15570000 (+if1
  @0x155d0000) with master-enable bit31 in/offsets 0x0/0x4. Driver
  now primes both blocks in slif_enable (verified held mid-stream).
- DMIC_IF dividers corrected to E2100 cmucal-sfr map (DMIC_IF
  0x1810=/48, DIV2 0x1814=/2; was E990 offsets 0x1814/0x1818).
- DMIC_AUD/DMIC_IF/SERIAL_LIF QCH + HWACG gates force-enabled in
  driver (all read expired at boot; writes hold).
- CONFIG_SLAVE programmed; capture stop/close drain-wait added
  (streams now fail cleanly, no wedge on close-unmap).
- Result: LIF delivers frames (UAIF6 ERROR_OF_MIC stays clear with
  WDMA off), but decimator FIFO frozen at idle (-14) and WDMA1
  aborts on enable (ERROR_OF_MIC returns). DMIC_AUD0 APB regs read
  fine (EN/CONTROL), but reads of DSP-domain regs (PCNT @+0x110)
  HANG the SoC. VTS core block @0x15510000 (SYSPOWER @+0x500) also
  unresponsive (read hangs) -> VTS MCU domain off; decimators are
  likely held by the unbooted VTS co-processor. Next step when
  resumed: boot VTS firmware (vts.bin in vendor dump, imgloader
  sequence in vendor vts.c) or find its power/reset control.
- Safety map additions: CMU_VTS QCH page 0x3000+ reads hang when
  gated (DMIC_AUD0 PCNT, SYSPOWER); SW_CONF sysreg regs are
  write-only (reads hang); MICBIAS/LDO30 + DMIC gates above.

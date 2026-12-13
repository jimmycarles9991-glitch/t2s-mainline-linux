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

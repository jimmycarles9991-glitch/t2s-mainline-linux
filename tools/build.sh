# v127:=v126 + AMS TSL2510 rear ALS/flicker IIO driver (t2s_tsl2510) on the
#       NFC hsi2c bus (0x29) + CONFIG_BCM_GPS_SPI_DRIVER so the BBD SSI hex
#       packet log can be enabled at runtime for sensorhub debugging.
# v126:=v125 + fix: thermal-sensors phandle must target the registering device
#       node (acpm rtc, now #thermal-sensor-cells=<1>), not a standalone
#       sensor node; of_thermal_zone_find matches dev->of_node exactly.
# v125:=v124 + mainline thermal management: CONFIG_CPU_THERMAL/CPU_FREQ_THERMAL/
#       DEVFREQ_THERMAL, DT thermal-zones over the ACPM TMU with trips and
#       cooling maps (cpufreq per cluster + GPU devfreq), driver registers
#       zones via devm_thermal_of_zone_register (tripless fallback kept).
#!/bin/sh
# v124:=v123 + cpufreq retry (t2s_acpm_cpufreq): cached-rate .get (no
#       mailbox reads), policy->max clamped to boot OPPs, ondemand default,
#       breadcrumbs. v100 died ~6s in (likely performance-gov max boost).
# v123d: ROOT CAUSE of panel flash bug (journal-proven): refresh work
#       queued "48 Hz" at blank/shutdown (vrefresh=0 bucketed to 48),
#       writing v98 AOR/VFP config to the sleeping panel. 48 path
#       deleted, invalid rates ignored, sleeping panel never touched.
# v123c: panel blank proper (scanout+backlight): full vendor suspend
#       (DISPOFF+SLPIN) on disable/shutdown, full displayon replay
#       (DSC PRA/PPS, SLPOUT, B9, BCTRL, TE, ESD, FFC, fps, DISPON) on
#       enable; backlight driver shutdown = DBV 0x2000 off, dedupe removed.
#       v123/v123b (DISPOFF-only, then +boot-fb zeroing) both still flashed.
# v123:=v122 + panel blank fix (scanout): DISPOFF on pipe disable/shutdown,
#       DISPON on enable (vendor s6e3fab seq) AND bootloader framebuffer
#       zeroed on disable/wake so stale content can never flash white/green
#       on blank/suspend/poweroff/wake. Also DPU
#       S2MPU dp-regions open (DP-out stage A, node still disabled).
# v122:=v121 + DP-out milestone 1 (docs/DP_OUT.md): displayport@10ab0000
#       node (stock ctrl+phy windows) + read-only probe driver
#       t2s_dp_probe (dumps SYSTEM_* regs, no writes); DTS also carries
#       the v124 BT HOST_WAKE_BT wiring (gpa2-3 EINT, stock bt-hostwake).
#       + CONFIG_DRM_UDL=y (DisplayLink over USB host = immediate
#       external display while native DP-Alt-Mode port grinds).
# v121:=v120 + USB OTG host trigger (dwc3 dr_mode=otg, role via
#       /sys/class/usb_role/*/role) + CONFIG_SND_USB_AUDIO=y (USB DACs).
# v120:=v119 + S2MPB02 rear flash torch/flashlight: new hsi2c@14f00000 bus +
#       torch@59 node in DTS v113, minimal GPIO-way torch driver
#       (kernel/drivers/s2mpb02-flash/, brightness 0-15 = 0-300mA/channel).
#       Awaiting on-device test (i2cdetect on the new bus, then
#       echo <0-15> > /sys/class/leds/torch/brightness).
# v119:=v117 + undef-handler capture patch (SRAM 0xbe30: mov r0,lr;
#       mrs r1,spsr; mrs r2,cpsr; b .) - diagnostic build, resolver NOP
#       removed. Read core0 GPR window (0x18c55000) after fault for PC.
# v117:=v116 + ABOX-GIC secure init via EL3 SMC (exynos-s2mpu.c, from
#       z3s-mainline-linux abox-dsp-boot.c gic=1) and resolver NOP-skip
#       REMOVED (restore FPU-init path). v116 proved: NOP-skip keeps DSP
#       alive past Go-processing (no fault) but IPC starves in trap
#       emulation; secure-state GIC init should let CPACR writes run.
# v116:=v115 + undef-resolver skip patch (SRAM 0x5c0: mov r0,r1; bx lr).
#       FPU-init-on-undef handler traps on its CPACR write (EL2), loops to
#       padding fault. Skipping trapped insns keeps DSP alive (FPU NOPs).
# v115:=v114 + hyp-untrap stub in abox_core_download_firmware (SRAM vector
#       0x14 -> stub at 0x10000 clearing HCR.TVM + ERET, adapted from
#       z3s-mainline-linux abox-dsp-boot.c). DSP faulted as EL2 Hyp-trap
#       livelock class: SCTLR write traps, fw handler at 0xbcfc spins,
#       DSP dies at Go-processing. Verify: fault gone + SRAM markers at
#       0x10104/0x10108 overwritten from 0xdec0adde.
# v114:=v113 + AUD PD full save/restore cycle (SMC GET_IN_PD_DOWN + HVC
#       BACKUP, then WAKEUP + HVC RESTORE). v113 wakeup-only returned pd=0.
# v113:=v112 + AUD PD S2MPU restore at boot (SMC tz-restore with AUD
#       need_smc addr 0x18d10204 -> pd id -> HVC BACKUP_RESTORE_S2MPU).
#       v112: hypervisor rejected all AUD SET_S2MPU opens with 0x702;
#       vendor restore-before-use flow may be the missing step.
# v112:=v111 + AUD regions reordered (DRAM first) and continue-on-error:
#       v111 hypervisor rejected first SFR window with 0x702 and aborted.
# v111:=v109 + S2MPU AUD windows open (exynos-s2mpu.c + t2s,aud-regions in
#       DTS): DSP faults illegally at first DRAM (stage2) fetch after
#       "Go processing" because EL2 S2MPU never granted AUD its DRAM/SFR
#       windows (only G3D/PCIE were opened by our minimal driver).
# v109: A/B test = v106 DTS + pcmc clocks only (compr pool left in v106's
#       invalid/skipped state). v107+v108 both hung at boot; this isolates
#       whether the valid pool allocation or the pcmc clocks hang it.
# v108:=v107 + compr pool alloc-ranges 4-cell fix (v107 hung at boot on the
#       logo: 3-cell alloc-ranges under #size-cells=2 misparsed).
# v107:=v106 + DTS: cp_pcmc/aud_pcmc fixed-clock stand-ins on the abox node
#       (driver previously logged "pcmc clocks absent, pcmc disabled") and
#       compr pool size 2-cell fix. DSP still faults 0x8005e3cc on v106.
# v106:=v105 + DTS: compressed RDMA1 node + its reserved-memory pool (the
#       one stock ABOX child skipped in v104). DSP still faulted 0x8005e3cc
#       on v105 with enums fixed; compr widget may be the missing piece.
# v105:=v104 + abox_tplg enum texts kstrdup fix: dtexts[] pointed into the
#       fw blob (freed after load) -> garbage enums -> all mux None routes
#       failed and DSP faulted 0x8005e3cc. Now heap copies (as error path
#       always assumed).
# v104:=v103 + DTS: all stock ABOX DAI children (45 nodes: RDMA2-11 normal,
#       WDMA1-7, UAIF0/1/3-6, DDMA, DUAL, UDMA, DSIF; compr RDMA1 skipped).
#       DSP faulted 0x8005e3cc at graph start with only RDMA0/WDMA0/UAIF2.
# v103:=v102 + abox_tplg_widget_ready(): tolerate failure of the synthetic
#       MUX "None" route (RDMA0_A enum texts are garbage; dapm guard returns
#       -EINVAL, which aborted the whole tplg load with -22 on v102).
# v102:=v101 + soc-dapm.c guard in dapm_connect_mux(): vendor tplg contains a
#       mux widget with garbage enum texts; match_string()->strcmp panicked
#       during live tplg_load (pstore 2026-12-06). Texts are now copied with
#       strncpy_from_kernel_nofault() and bad pointers skip the route.
#       Test: boot, echo 1 > .../0.abox-tplg/tplg_load, watch dmesg, then
#       aplay via hw:0,0 / PipeWire.
# v101: SAFE = v97-equivalent. v100 (cpufreq) hung at boot (~6 s, unreachable);
#       cpufreq driver/DT/config are fully removed here. Scanout keeps the
#       v99 source state: 48 Hz not advertised, 60<->120 minimal seq (v97).
#       DTS = v96 (DSIM reg on scanout node, no cpufreq node).
# v99: drop the 48 Hz mode again (scanout get_modes). On v98, picking 48 Hz
#      faded the panel white->green->black; only a reboot (LK re-init)
#      recovered it. Cause: DECON timing is LK-programmed for its boot rate;
#      48 Hz needs DECON porch changes (vendor reprograms DECON per fps).
#      60/120 switching unchanged. monitors.xml note: mutter stores the
#      last mode per-user; delete ~/.config/monitors.xml to reset to 60.
# v98: add 48 Hz mode (scanout driver): third advertised mode (clock 4/5 of
#      60) + vendor HS fps seq per rate (0x60, AOR F2 00, VFP_FQ_LOW F2 0B,
#      VFP_FQ_HIGH F2 06, F7). 48HS differs from 60HS only in AOR/VFP_LOW.
# v97: DSIM region sharing fix. v96's scanout probe hit -EBUSY mapping DSIM
#      (backlight driver had claimed the region), so refresh switching was
#      silently off: GNOME committed 120 modes but the panel stayed 60 Hz
#      (testufo 60). Both drivers now plain-ioremap the shared DSIM window.
# v96: 60/120 Hz toggle. scanout driver advertises a second 1080x2400 mode
#      at 2x clock (GNOME Settings refresh selector); on modeset to it the
#      driver sends the vendor DCS seq (F0 unlock, 0x60 rate, F7 update,
#      F0 lock) via the DSIM reg added to the scanout node. Panel TE rate
#      (measured 60 Hz under LK) follows. v95 brightness LUT unchanged.
# v95: DBV is 11-bit (panel masks >0x7ff; raw 0x2000 measured fully off).
#      Slider now uses the vendor DBV table (unbound2 brt_table rows
#      0..255: 0x008..0x7ff) instead of linear-to-0x7fff. BE packing from
#      v94 kept. Same DTS/config as v89+.
# v94: WRDISBV is big-endian on this DDIC (measured: 0x03fc looks brighter
#      than 0x0ff0 order-independently; 0x0080 = fully black). v93 and
#      earlier sent [0x51, lo, hi], so the panel byte-swapped every value
#      and the slider was non-monotonic. Now sends [0x51, hi, lo]; the
#      linear+floor mapping itself is unchanged.
# v93: slider = linear DBV with a floor (t2s_s6e3fab_bl.c):
#      dbv = 0x100 + (0x7fff-0x100)*br/255. Same feel as v90 (which the
#      user validated) but slider 0 is 0x100 (dim, readable) instead of
#      black. The v91 OneUI nits LUT is dropped: it does not match this
#      DDIC's actual DBV response. raw_dbv debugfs stays for calibration.
#      Same DTS/config as v89..v92.
#      Why: v88 boots 1 CPU and has no /dev/dri, so GDM says "no primary GPU"
#      and the Wayland sessions (gnome-mali/plasma-mali) cannot start.
#      v88 (boot-mainline88bl.img) remains the no-DRM kexec-safe fallback.
#      - power key: t2s_s2mps23_keys.c polls S2MPS23 STATUS1 (0x0e bit0) over
#        ACPM ch2 type1 - the same read the XNU port uses (s21xnu patch 0125,
#        user-verified there) - and reports KEY_POWER. The button is on the
#        PMIC, not a GPIO, which is why v87 had no power key at all.
#      - volume keys: were already gpio-keys-polled (gpa0-3/4); DTS gains the
#        stock debounce-interval=<15>. Events: KEY_VOLUMEUP/DOWN.
#      - brightness: t2s_s6e3fab_bl.c registers a standard backlight device
#        ("s6e3fab-bl", 0..255) that sends DCS 0x51 to the panel DDIC through
#        the bootloader-owned DSIM command registers only (vendor
#        s6e3fab_set_light sequence). No PWM/LED backlight exists on this
#        AMOLED. Refuses to bind in DSIM video mode; all waits bounded 50 ms.
#      - test on device: evtest /dev/input/event* for the keys (power =
#        "t2s-s2mps23-pwrkey", vols = gpio-keys-polled), then
#        echo 128 > /sys/class/backlight/s6e3fab-bl/brightness
#        NOTE: KEY_POWER reaches logind like any keyboard power button;
#        if suspend misbehaves on this kernel, set HandlePowerKey=
#        poweroff/ignore in logind.conf instead.
# v87: kexec reliability, using boot-mainline40kx.img as the reference (it
#      kexecs fine, only slow). Bring back the two things that made 40kx safe:
#      (1) maxcpus=1 in the DTS bootargs, so kexec never has to offline the
#          secondary CPUs / hit the stock-EL2 PSCI CPU_OFF return path, and
#      (2) the no-map carve-outs at 0x880000000 and 0x890000000, so the kexec
#          initrd placed at --mem-min=0x880000000 cannot be reused by Linux.
#      #85 proved maxcpus=1 alone floods the console on one CPU, so the v87
#      DTS also drops ignore_loglevel / systemd debug logging (quiet bootargs).
#      Keeps v84's no-DRM/simplefb display handoff and the #86 park patch as a
#      dormant safety net. New DTS: exynos2100-t2s-firstlight-v112.dts.
# v86: kexec fix WITHOUT maxcpus=1 (v85 broke boot: ssh never came up, the
#      console just flooded with systemd/udev/devpts debug spam). Revert the
#      DTS cmdline and patch arch/arm64/kernel/smp.c instead: when the stock
#      EL2 PSCI CPU_OFF returns, park the CPU in wfe/wfi instead of BUG()ing
#      (that BUG is the Oops - BUG: 00000000f2000000 on swapper/1). All CPUs
#      stay online for the normal boot; only the kexec/hotplug-off path is
#      changed. Kept together with v84's no-GPU/no-DRM display change.
#      OUT renamed so v85/v84 images are preserved.
# v84: DISPLAY/kexec fix: NO GPU and NO DRM in this build. Merge
#      t2s-v84-nodrm.fragment last so DRM, Panfrost, simpledrm and the
#      Exynos2100 scanout driver are all off; fbcon uses the bootloader's
#      simple-framebuffer at 0xfa000000 instead. OUT renamed so the known-good
#      boot-mainline82wtrace.img is preserved.
# v83: kernel FIX 4: #82's freeze was a SILENT HANG (no oops, no pstore) during
#      the max printk flood - the #64 console-flood wedge mechanism. Silence the
#      flood: duplicate-control skip (was dev_warn) + "Failed to add: -16" (was
#      dev_err) now quiet, one "skipped N duplicate controls" summary per header.
#      widget_ready pr_info trace kept. Console flood = fbcon wedge on this hw.
# v82: kernel: abox_tplg_widget_ready logs EVERY widget via abox_info (dev_dbg
#      was compiled out). #81 crash: dapm_connect_mux strcmp against garbage
#      mux enum texts (0x7f.. pattern in regs) while adding the "None" route -
#      the widget's embedded enum parsed to garbage. The widget log names the
#      culprit; then we inspect that widget's blob data.
# v81: kernel FIX 3: #80 test showed the tplg load aborting EARLY with
#      "ASoC: invalid control type: 1 ... loaded: -16" (-EBUSY) - snd_ctl_add
#      rejects controls the vendor blob re-declares (already on the card via
#      the static abox components / blob duplicates). That abort is also why
#      every header pass logged "loaded: 0" in #77. soc-topology.c now treats
#      -EBUSY as "duplicate control, skip" and keeps parsing.
# v80: kernel FIX 2: oops #2 (NULL-ish read at 0xf18 in snd_dma_continuous_alloc)
#      = abox_dump.c passing (struct device *)GFP_KERNEL (0xcc0) as the "device"
#      for SNDRV_DMA_TYPE_CONTINUOUS preallocation - the ancient gfp-flags-in-
#      device-pointer hack; do_alloc_pages now treats it as a real device and
#      reads dev->coherent_dma_mask at 0xcc0+0xf18. Pass NULL (plain GFP_KERNEL)
#      instead. #79's RDMA1-BE drvdata guard worked (crash moved to PCM stage).
# v79: kernel FIX: the #77/#78 oops (NULL deref at 0x2ec) is
#      abox_dma_hw_params_set() called from abox_tplg_link_load(RDMA1 BE) with
#      a DAI whose device has no drvdata (our DTS only instantiates
#      RDMA0/UAIF2 DMA devices; the vendor topology wires up RDMA1..10 too).
#      &data->hw_params == 0x2ec. Guard: abox_dma.c returns early when
#      drvdata is NULL; abox_tplg.c checks dev_get_drvdata(dai->dev) before
#      calling. Deferred load still available (abox_tplg.defer=1).
# v78: kernel+DTB: abox_tplg DEFERRED load. The #77 photo showed the freeze at
#      soc-topology PCM pass (header type 1 pass 7) after the RDMA route -19
#      spam, with every header pass "loaded: 0". abox_tplg.c gains:
#      module_param defer (bootarg abox_tplg.defer=1 in the DTS bootargs) ->
#      probe returns 0 without loading abox_tplg.bin, and a sysfs trigger
#      (echo 1 > .../abox-tplg.0/tplg_load) runs the load from a workqueue.
#      Boot completes like #76; fire the load with ssh/console alive and watch
#      the wedge live + capture pstore. To load at probe again: drop defer=1.
# v77: DTB-only: audio bisect step B - samsung,aux = <&abox_tplg> only. #76
#      (effect-only) booted -> abox_tplg is the freeze. Expect a freeze; grab
#      the last console/journalctl line to locate the pass that wedges.
# v76: DTB-only: audio bisect step A - sound ON, samsung,aux = <&abox_effect>
#      only (abox_tplg excluded). Matrix: sound-off boots (#62/#71), no-aux
#      boots (#63), full-aux freezes (#67+). Effect-only boots -> abox_tplg is
#      the freeze; freezes -> abox_effect is.
# v75: rootfs.sh.in gains kexec userland: install-kexec.service (pacman -S
#      kexec-tools on first boot, only on fresh pushes) + /usr/local/sbin/
#      kexec-boot helper. Kernel already has CONFIG_KEXEC=y (t2s-kexec.fragment
#      since #40); zero boot-time cost - kexec only runs when invoked.
# v74: DTB-only: RESTORE el2_earlymem reservation - #73 (reclaimed) froze at the
#      fb render, so the stock EL2/hypervisor firmware still owns it. Map is now
#      identical to #72 (the stable ~6.0 GiB build). Sound remains DISABLED.
# v73: DTB-only: reclaim el2_earlymem (1.42 GiB @ 0x9a4a39000) too - the last
#      big block. #72 booted stable with all the CP/sec/log ranges reclaimed,
#      so this is the remaining gap to ~8 GB. If the stock hypervisor is still
#      resident, this build SErrors immediately at boot (cheap, unambiguous).
#      Sound remains DISABLED (#71).
# v72: DTB-only: RAM reclaim attempt 2, with sound still DISABLED (#71 proved
#      the freezes were audio bring-up, not the memory map). Reclaimed ~2.9 GiB:
#      sec_debug_next, secure_camera_heap, seclog_mem, camera_rmem, all vendor
#      log_* buffers, the "no static live node" ranges, cp_rmem/cp_rmem1 and
#      the other CP/modem ranges, sec_rdx_bootdev, rsv_99bc/99cbff. KEPT:
#      el2_earlymem (1.42 GiB, stock EL2 early memory - test separately),
#      el2_code, s2mpu_table, abox-rmem, abox-slog, ramoops, fb scanout,
#      ufs/wifi DMA pools, kaslr, ram_base, ect. Expect ~7.5-8.0 GB total,
#      ~7.4 GB usable if nothing in the reclaimed space is still owned.
# v71: DTB-only: sound node status="disabled" - freeze bisect (all of #67/#68/#69
#      froze in the audio bring-up window; v62 proved the phone boots stably with
#      sound disabled). Restore status="okay" once the freeze cause is found.
# v67: DTB-only fix: RESTORE samsung,aux = <&abox_effect &abox_tplg> in /sound.
#       #66 root cause: the v63-debug removal of samsung,aux was never undone,
#       so of_parse_phandle(np,"samsung,aux",0) returned NULL, num_aux_devs=0,
#       and the tplg/effect components never bound or probed. Kernel traces
#       from #66 kept (madera aux parse, soc-core aux bind/probe, tplg probe).
#       soc_bind_aux_dev per-aux result, soc_probe_aux_devices per-component,
#       samsung_abox_tplg_probe entry). #65's dyndbg was useless - those functions
#       have no pr_debug sites. DTB back to clean bootargs (dyndbg clause removed).
# v65: DTB-only: chosen bootargs += dyndbg trace of soc_bind_aux_dev /
#       soc_probe_aux_devices / soc_probe_component / abox_tplg.c / abox_effect.c
#       to find why the aux components registered but never probed in #64.
#       REMOVE the dyndbg clause once the aux mystery is solved.
# v64: kernel: ratelimit the route-failure prints (soc-dapm.c "Failed to add route"
#       + soc-topology.c "route skipped") - ~500 failed routes x2 lines to fbcon at
#       boot ground the console to a halt and likely looked like (or caused) the
#       wedge. DTB = t2s-audio-fwpath.dtb (samsung,aux restored, full audio config).
# v63: DTB-debug: sound node samsung,aux REMOVED (bisect the boot wedge; pstore is
#       useless here - the download-mode kernel overwrites the ramoops region during
#       flashing). Boots OK  -> wedge is in the tplg/aux path. Freezes -> plain ABOX
#       enable. DTB = t2s-noaux.dtb. Kernel = #61.
# v62: DTB-debug: sound node status="disabled" - phone boots past the ~4.1s wedge
#       so /sys/fs/pstore/console-ramoops-0 (left by the frozen #61 boot) can be
#       read via ssh. NOTE: t2s-bootdbg.dtb; restore sound (remove status line)
#       for audio builds. Kernel = #61.
# v61: kernel: remove ALL DSP-side debug-register reads (GPR dumps, mem dumps) from
#       fault/watchdog/panic/iommu-fault/standby-timeout paths - reading debug regs of
#       a dead/clock-gated Calliope hangs the interconnect (nondeterministic SoC freeze
#       seen in #57-#60). Fault/wdt/panic still log one line; #60 trace markers kept.
# v60: kernel: instrumentation for the boot wedge during tplg load - header/pass
#       markers in soc-topology.c, abox_info on dai/link/manifest/complete in
#       abox_tplg.c. #59 froze right after the route-skip lines; this shows which
#       pass kills it.
# v59: kernel: soc-topology.c - per-route failures in the DAPM graph pass are now
#       skipped (warn) instead of aborting with -ENODEV. The vendor tplg routes
#       between DAIs our 3-link card lacks; aborting half-loaded the graph and left
#       the DSP misconfigured (faulting at boot in #57/#58). With all widget IPC
#       configs delivered, the Calliope graph should finally be complete.
# v58: kernel: remove abox_t2s_diag() call from abox_disable() - it ran on every
#       runtime suspend with mdelay(50)+3 GPR dumps and flooded the console at boot.
# v57: DTS-only: drop "silent reset" from samsung,quirks. #56 froze in an infinite
#       failsafe loop: DSP fault -> abox_failsafe_report(true) -> next runtime suspend
#       abox_failsafe_start sees the latch -> abox_silent_reset -> PMU ABOX_OPTION hw
#       reset -> fw reboots -> faults again -> console flooded with t2s DIAG/GPR dumps.
# v56: kernel: abox_tplg.c probe tolerant of topology load failure (-19 from stock
#       tplg referencing DAIs our 3-link card lacks); card stays registered.
# v55: DTS: sound node samsung,aux = <&abox_effect &abox_tplg> (stock has it; the driver
#       parses samsung,aux into aux_dev[] - without it the tplg component never probes and
#       abox_tplg.bin never loads, so #54's abox-tplg node alone did nothing).
# v54: DTS: add stock abox children that were missing - abox-vss@0 (magic-offset 0x700000),
#       abox-tplg@0 (loads abox_tplg.bin = DSP processing graph; without it Calliope faults
#       0x8005e3cc at "Go processing!"), abox-effect@18e2e000; abox props pm-qos-aud/int,
#       pm-qos-stable-min, abox-llc-way, quirks. Kernel unchanged since #52.
# v53: DTB-only fix: abox-debug@0 memory-region = <&abox_rmem &abox_slog> (was <0 &abox_slog>;
#       the literal 0 defeated of_parse_phandle(0) -> abox dbg never initialized -> no Calliope
#       GPR/mem dumps, no /proc abox_dbg files, no slog). Kernel identical to #52.
# v52: + pcm_native.c guard the hw_params info-leak memset with virt_addr_valid()
#       (ABOX dump PCMs expose ioremap'd SRAM as dma_area once Calliope boots far
#       enough to REPORT_DUMP -> alignment-fault Oops -> panic in wireplumber).
# v51: audio bringup - firmware_class.path=/usr/lib/firmware bootarg in the DTS to test ext-bin
#       blob loading (txse*.bin etc. fail with -ELOOP via kernel_read_file_from_path_initns());
#       kernel tree carries the audio stack (abox, exynos2100_madera, CS35L41, t2s_uaif2_clk)
#       and the #50 firmware stage diagnostics; DTS is the current v32 one with 20 ext-bin nodes.
# v20: + t2s_s2dos05.c (S2DOS05 LDOs: tsp_io/tsp_avdd) on hsi2c1 (also an A/B test of the I2C path), v20 DTS. Everything else as v19.
# v19: + hsi2c8 touch bus via mainline exynos-usi + i2c-exynos5 (t2s-v19.fragment, v19 DTS). Everything else as v18.
# v18: + t2s_poweroff.c (ACPM/S2MPS23 power-off replaces syscon-poweroff), v18 DTS. Everything else as v17.
# v17: + kernel USB2 PHY driver (t2s_usbphy.c, replaces init.c phy_full() at boot), hall switches, v17 DTS. Everything else as v13.
# v13: + Exynos2100 pinctrl/watchdog patches (patches/), fixed clocks, PMU/reboot/poweroff, polled volume keys, debug UART, v13 DTS. Everything else as v12.
# v11: init v5.0 (UFS DMA test with the Exynos quirks from ufshcd.c/ufs-exynos.c: byte-granular UTRD offsets, per-slot NEXUS_TYPE,
#      /dev/mem fd kept across switch_root, TCP monitor forks a session per client), storage/landlock/coredump kernel config, rootfs.sh v5.
# Run from the repo root with: ./tools/build.sh (inputs: kernel/drivers/acpm-pmic/t2s_acpm_rtc.c, kernel/patches/, kernel/config/*.fragment, kernel/dts/exynos2100-t2s-firstlight-v112.dts, rootfs/init.c, rootfs/rootfs.sh.in, bootloader/ and the linux/ tree).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p artifacts
STOCK=${STOCK:-$HOME/shtuff/s21-safe/boot-stock.img}
ENGINE=${ENGINE:-docker}
OUT=artifacts/boot-mainline127lights.img
DTB=artifacts/t2s-kexec-safe.dtb
[ -f "$STOCK" ] || { echo "no stock image at $STOCK (set STOCK=...)"; exit 1; }
[ "$(grep -c 's21 probe stub' "$STOCK")" = 0 ] || { echo "$STOCK already contains the stub"; exit 1; }
for f in kernel/drivers/acpm-pmic/t2s_acpm_rtc.c kernel/drivers/acpm-pmic/t2s_acpm_peek.c kernel/patches/0001-pinctrl-samsung-add-exynos2100.patch kernel/patches/0002-watchdog-s3c2410-add-exynos2100.patch kernel/patches/0005-arm64-smp-park-after-psci-cpu-off.patch kernel/config/t2s-v13.fragment kernel/config/t2s-v17.fragment kernel/config/t2s-v19.fragment kernel/config/t2s-v20.fragment kernel/config/t2s-v22.fragment kernel/config/t2s-v21.fragment kernel/config/t2s-v24.fragment kernel/config/t2s-v26.fragment kernel/config/t2s-v27.fragment kernel/config/t2s-bt.fragment kernel/config/t2s-v29.fragment kernel/config/t2s-v30.fragment kernel/config/t2s-usbhost.fragment kernel/config/t2s-bthid.fragment kernel/config/t2s-kexec.fragment kernel/config/t2s-scanout.fragment kernel/config/t2s-haptics.fragment kernel/config/t2s-gyro.fragment kernel/config/t2s-v88.fragment kernel/drivers/ufs/ufs-e2100-drv.c kernel/drivers/regulator-s2dos05/t2s_s2dos05.c kernel/drivers/usb-phy/t2s_usbphy.c kernel/drivers/acpm-pmic/t2s_poweroff.c kernel/drivers/acpm-pmic/t2s_s2mps23_keys.c kernel/drivers/acpm-pmic/t2s_s2mps23_ldo25.c kernel/drivers/display-backlight/t2s_s6e3fab_bl.c kernel/drivers/s2mpb02-flash/t2s_s2mpb02_torch.c kernel/drivers/dp-out/t2s_dp_probe.c kernel/config/t2s-dp.fragment kernel/drivers/cpufreq/t2s_acpm_cpufreq.c kernel/config/t2s-dvfs.fragment kernel/drivers/max77705-muic/t2s_max77705_muic.c rootfs/init.c kernel/drivers/acpm-pmic/t2s_fmp.c rootfs/rootfs.sh.in rootfs/initramfs.list kernel/dts/exynos2100-t2s-firstlight-v127.dts kernel/drivers/light-tsl2510/t2s_tsl2510.c kernel/config/t2s-light.fragment kernel/config/t2s.fragment rootfs/initramfs.list bootloader/pack.py firmware/cs40l25a/cs40l20.bin firmware/cs40l25a/cs40l25a.wmfw firmware/cs40l25a/cs40l25a_exc.bin firmware/cs40l25a/cs40l25a_f0.bin; do [ -f "$f" ] || { echo "missing $f"; exit 1; }; done
grep -q shrank bootloader/pack.py || { echo "bootloader/pack.py is not the fixed one"; exit 1; }

# v17: the kernel PHY driver owns the USB PHY now; comment out the boot-time userspace phy_full() call (monitor 'p' still has it).
[ -f artifacts/init.c.v13 ] || cp rootfs/init.c artifacts/init.c.v13
sed -i 's|^\tphy_full();$|\t/* v17: USB PHY is brought up by the kernel driver t2s_usbphy.c */|' rootfs/init.c
grep -q 'USB PHY is brought up by the kernel driver' rootfs/init.c || { echo "init.c: could not disable the boot-time phy_full() call"; exit 1; }

# rootfs.sh with the build time baked in (pacman rejects signatures when the phone clock is 1970/July)
sed "s/@EPOCH@/$(date +%s)/" rootfs/rootfs.sh.in > artifacts/rootfs.sh

sed -i '/^CONFIG_USB_G_SERIAL=/d' kernel/config/t2s.fragment
sed -i '/^CONFIG_INITRAMFS_SOURCE=/d' kernel/config/t2s.fragment
for l in \
  'CONFIG_BLOCK=y' 'CONFIG_BLK_DEV=y' 'CONFIG_BLK_DEV_LOOP=y' 'CONFIG_PARTITION_ADVANCED=y' 'CONFIG_EFI_PARTITION=y' \
  'CONFIG_SCSI=y' 'CONFIG_SCSI_UFSHCD=y' 'CONFIG_SCSI_UFSHCD_PLATFORM=y' 'CONFIG_BLK_DEV_SD=y' \
  'CONFIG_EXT4_FS=y' 'CONFIG_F2FS_FS=y' 'CONFIG_UNICODE=y' \
  'CONFIG_SECURITY=y' 'CONFIG_SECURITYFS=y' 'CONFIG_SECURITY_LANDLOCK=y' 'CONFIG_LSM="landlock"' \
  'CONFIG_COREDUMP=y' 'CONFIG_MAGIC_SYSRQ=y' 'CONFIG_HOTPLUG_CPU=y' 'CONFIG_PROC_PAGE_MONITOR=y' 'CONFIG_DEBUG_FS=y' \
  'CONFIG_BINFMT_ELF=y' 'CONFIG_PROC_FS=y' 'CONFIG_DEVMEM=y' 'CONFIG_STRICT_DEVMEM=n' \
  'CONFIG_SYSFS=y' 'CONFIG_DEVTMPFS=y' 'CONFIG_USB_SUPPORT=y' 'CONFIG_USB_GADGET=y' 'CONFIG_USB_DWC3=y' 'CONFIG_NET=y' 'CONFIG_NETDEVICES=y' 'CONFIG_INET=y' 'CONFIG_USB_CDC_COMPOSITE=y' 'CONFIG_U_SERIAL_CONSOLE=y' \
  'CONFIG_TMPFS=y' 'CONFIG_TMPFS_POSIX_ACL=y' 'CONFIG_TMPFS_XATTR=y' 'CONFIG_CGROUPS=y' 'CONFIG_MEMCG=y' 'CONFIG_CGROUP_SCHED=y' \
  'CONFIG_INOTIFY_USER=y' 'CONFIG_FANOTIFY=y' 'CONFIG_FHANDLE=y' 'CONFIG_EPOLL=y' 'CONFIG_SIGNALFD=y' 'CONFIG_TIMERFD=y' 'CONFIG_EVENTFD=y' \
  'CONFIG_FUTEX=y' 'CONFIG_POSIX_TIMERS=y' 'CONFIG_SHMEM=y' 'CONFIG_MULTIUSER=y' 'CONFIG_FILE_LOCKING=y' 'CONFIG_ADVISE_SYSCALLS=y' \
  'CONFIG_UNIX=y' 'CONFIG_UNIX98_PTYS=y' 'CONFIG_SYSCTL=y' 'CONFIG_PROC_SYSCTL=y' 'CONFIG_BINFMT_SCRIPT=y' 'CONFIG_AUTOFS_FS=y' \
  'CONFIG_NAMESPACES=y' 'CONFIG_UTS_NS=y' 'CONFIG_IPC_NS=y' 'CONFIG_PID_NS=y' 'CONFIG_NET_NS=y' 'CONFIG_SECCOMP=y' 'CONFIG_SECCOMP_FILTER=y' \
  'CONFIG_PACKET=y' 'CONFIG_IPV6=y' 'CONFIG_TTY=y' 'CONFIG_PRINTK_TIME=y' \
  'CONFIG_INITRAMFS_COMPRESSION_NONE=y' 'CONFIG_INITRAMFS_SOURCE="/w/rootfs/initramfs.list"'; do
  k=${l%%=*}; grep -q "^$k=" kernel/config/t2s.fragment || echo "$l" >> kernel/config/t2s.fragment
done

cat > inner14.sh <<IN
set -e
export DEBIAN_FRONTEND=noninteractive
if [ "\${HOST_BUILD:-0}" != 1 ]; then
  apt-get update -q
  apt-get install -y -q patch git make gcc gcc-aarch64-linux-gnu bison flex bc libssl-dev libelf-dev dwarves device-tree-compiler xz-utils
else
  command -v aarch64-linux-gnu-gcc >/dev/null
  command -v dtc >/dev/null
fi
aarch64-linux-gnu-gcc -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector \\
  -fno-tree-loop-distribute-patterns -O1 -Wall -Wl,--build-id=none -o artifacts/init rootfs/init.c
aarch64-linux-gnu-strip artifacts/init
if [ "\${HOST_BUILD:-0}" != 1 ]; then
  dpkg --add-architecture arm64
  apt-get update -q
  if [ ! -f artifacts/busybox ]; then ( cd /tmp && apt-get download busybox-static:arm64 && dpkg-deb -x busybox-static_*_arm64.deb bb && cp "\$(find bb -name busybox -type f | head -n1)" /w/artifacts/busybox && chmod +x /w/artifacts/busybox ); fi
fi
file artifacts/busybox || ls -l artifacts/busybox
ls -l artifacts/init
[ -d linux ] || git clone --depth 1 https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git
cd linux
for p in ../kernel/patches/*.patch; do if patch -p1 -N --dry-run -s < \$p >/dev/null 2>&1; then patch -p1 -N -s < \$p && echo "applied \$p"; else echo "NOT applied (already applied or does not fit): \$p"; fi; done
cp ../kernel/drivers/acpm-pmic/t2s_fmp.c drivers/firmware/t2s_fmp.c
cp ../kernel/drivers/ufs/ufs-e2100-drv.c drivers/ufs/host/ufs-e2100-drv.c
cp ../kernel/drivers/usb-phy/t2s_usbphy.c drivers/phy/t2s_usbphy.c
cp ../kernel/drivers/acpm-pmic/t2s_acpm_peek.c drivers/firmware/t2s_acpm_peek.c
sed -i '/t2s_audprobe/d' drivers/firmware/Makefile; rm -f drivers/firmware/t2s_audprobe.c
# v24: audprobe removed
cp ../kernel/drivers/acpm-pmic/t2s_acpm_rtc.c drivers/firmware/t2s_acpm_rtc.c
cp ../kernel/drivers/acpm-pmic/t2s_poweroff.c drivers/firmware/t2s_poweroff.c
cp ../kernel/drivers/acpm-pmic/t2s_s2mps23_keys.c drivers/firmware/t2s_s2mps23_keys.c
cp ../kernel/drivers/acpm-pmic/t2s_s2mps23_ldo25.c drivers/regulator/t2s_s2mps23_ldo25.c
cp ../kernel/drivers/display-backlight/t2s_s6e3fab_bl.c drivers/video/backlight/t2s_s6e3fab_bl.c
cp ../kernel/drivers/regulator-s2dos05/t2s_s2dos05.c drivers/regulator/t2s_s2dos05.c
cp ../kernel/drivers/s2mpb02-flash/t2s_s2mpb02_torch.c drivers/leds/t2s_s2mpb02_torch.c
cp ../kernel/drivers/dp-out/t2s_dp_probe.c drivers/gpu/drm/t2s_dp_probe.c
cp ../kernel/drivers/cpufreq/t2s_acpm_cpufreq.c drivers/cpufreq/t2s_acpm_cpufreq.c
cp ../kernel/drivers/sound/exynos2100-abox.c sound/soc/samsung/exynos2100-abox.c
cp ../kernel/drivers/abox2100/exynos2100_abox_rproc.c drivers/remoteproc/exynos2100_abox_rproc.c
cp ../kernel/drivers/abox2100/exynos2100_abox.h include/linux/remoteproc/exynos2100_abox.h
cp ../kernel/drivers/abox2100/exynos2100-abox2-core.c sound/soc/samsung/exynos2100-abox2-core.c
cp ../kernel/drivers/abox2100/exynos2100-abox2-pcm.c sound/soc/samsung/exynos2100-abox2-pcm.c
cp ../kernel/drivers/abox2100/exynos2100-abox2-uaif.c sound/soc/samsung/exynos2100-abox2-uaif.c
cp ../kernel/drivers/abox2100/exynos2100-abox2.h sound/soc/samsung/exynos2100-abox2.h
cp ../kernel/drivers/abox2100/exynos2100-abox2-reg.h sound/soc/samsung/exynos2100-abox2-reg.h
cp ../kernel/drivers/sound/exynos2100-vts-slif.c sound/soc/samsung/exynos2100-vts-slif.c
cp ../kernel/drivers/sound/t2s-audio-machine.c sound/soc/samsung/t2s-audio-machine.c
cp ../kernel/drivers/clk/clk-t2s-acpm-gpu.c drivers/clk/clk-t2s-acpm-gpu.c
rm -rf drivers/misc/tzdev; cp -r ../kernel/drivers/misc/tzdev drivers/misc/tzdev
cp ../kernel/drivers/fingerprint/qbt2000_common.c drivers/firmware/qbt2000_common.c
cp ../kernel/drivers/fingerprint/qbt2000_spidev.c drivers/firmware/qbt2000_spidev.c
cp ../kernel/drivers/fingerprint/qbt2000_common.h drivers/firmware/qbt2000_common.h
cp ../kernel/drivers/fingerprint/fingerprint_common.h drivers/firmware/fingerprint_common.h
cp ../kernel/drivers/fingerprint/fingerprint.h drivers/firmware/fingerprint.h
cp ../kernel/drivers/fingerprint/fingerprint_sysfs.h drivers/firmware/fingerprint_sysfs.h
grep -q T2S_QBT2000 drivers/firmware/Kconfig || printf '\nconfig T2S_QBT2000\n\ttristate "Samsung QBT2000 fingerprint sensor (t2s)"\n\tdepends on SPI && GPIOLIB\n\thelp\n\t  QBT2608 optical fingerprint sensor: event/power driver\n\t  (qbt2000_common) plus raw SPI transport (qbt2000_spidev).\n' >> drivers/firmware/Kconfig
grep -q T2S_QBT2000 drivers/firmware/Makefile || echo 'obj-\$(CONFIG_T2S_QBT2000) += qbt2000_common.o qbt2000_spidev.o' >> drivers/firmware/Makefile
grep -q CLK_T2S_ACPM_GPU drivers/clk/Kconfig || printf 'config CLK_T2S_ACPM_GPU\n\ttristate "Exynos2100 GPU clock via ACPM DVFS (t2s)"\n\tdepends on COMMON_CLK\n' >> drivers/clk/Kconfig
grep -q clk-t2s-acpm-gpu drivers/clk/Makefile || echo 'obj-\$(CONFIG_CLK_T2S_ACPM_GPU) += clk-t2s-acpm-gpu.o' >> drivers/clk/Makefile
grep -q EXYNOS2100_VTS_SLIF sound/soc/samsung/Kconfig || printf 'config SND_SOC_SAMSUNG_EXYNOS2100_VTS_SLIF\n\ttristate "Samsung Exynos2100 VTS serial LIF (DMIC to ABOX)"\n\tdepends on SND_SOC_SAMSUNG\n' >> sound/soc/samsung/Kconfig
grep -q exynos2100-vts-slif sound/soc/samsung/Makefile || echo 'obj-\$(CONFIG_SND_SOC_SAMSUNG_EXYNOS2100_VTS_SLIF) += exynos2100-vts-slif.o' >> sound/soc/samsung/Makefile
grep -q SND_SOC_SAMSUNG_T2S_AUDIO sound/soc/samsung/Kconfig || printf 'config SND_SOC_SAMSUNG_T2S_AUDIO\n\ttristate "Samsung Galaxy S21+ sound card (t2s-audio)"\n\tdepends on SND_SOC_SAMSUNG\n' >> sound/soc/samsung/Kconfig
grep -q t2s-audio-machine sound/soc/samsung/Makefile || echo 'obj-\$(CONFIG_SND_SOC_SAMSUNG_T2S_AUDIO) += t2s-audio-machine.o' >> sound/soc/samsung/Makefile
cp ../kernel/drivers/max77705-muic/t2s_max77705_muic.c drivers/soc/samsung/t2s_max77705_muic.c
cp ../kernel/drivers/misc/t2s_cp_smc.c drivers/misc/t2s_cp_smc.c
grep -q t2s_cp_smc drivers/misc/Makefile || echo 'obj-m += t2s_cp_smc.o' >> drivers/misc/Makefile
grep -q T2S_CS40L2X drivers/input/misc/Kconfig || printf 'config T2S_CS40L2X\n\tbool "t2s cs40l2x deps"\n\tselect FW_LOADER\n\tselect FW_CS_DSP\n' >> drivers/input/misc/Kconfig
sed -i '/^obj-y += cs40l2x_s1\.o$/d' drivers/input/misc/Makefile
grep -q t2s_s2dos05 drivers/regulator/Makefile || echo "obj-y += t2s_s2dos05.o" >> drivers/regulator/Makefile
grep -q t2s_acpm_rtc drivers/firmware/Makefile || echo "obj-y += t2s_acpm_rtc.o" >> drivers/firmware/Makefile
grep -q t2s_poweroff drivers/firmware/Makefile || echo "obj-y += t2s_poweroff.o" >> drivers/firmware/Makefile
grep -q t2s_s2mps23_keys drivers/firmware/Makefile || echo "obj-y += t2s_s2mps23_keys.o" >> drivers/firmware/Makefile
grep -q t2s_s2mps23_ldo25 drivers/regulator/Makefile || echo "obj-y += t2s_s2mps23_ldo25.o" >> drivers/regulator/Makefile
grep -q t2s_s6e3fab_bl drivers/video/backlight/Makefile || echo "obj-y += t2s_s6e3fab_bl.o" >> drivers/video/backlight/Makefile
grep -q t2s_s2mpb02_torch drivers/leds/Makefile || echo "obj-y += t2s_s2mpb02_torch.o" >> drivers/leds/Makefile
grep -q t2s_dp_probe drivers/gpu/drm/Makefile || echo "obj-y += t2s_dp_probe.o" >> drivers/gpu/drm/Makefile
grep -q 'bbdpl/Kconfig' drivers/sensorhub/brcm/Kconfig || sed -i '1i source "drivers/sensorhub/brcm/bbdpl/Kconfig"' drivers/sensorhub/brcm/Kconfig
cp ../kernel/drivers/light-tsl2510/t2s_tsl2510.c drivers/iio/light/tsl2510.c
grep -q T2S_TSL2510 drivers/iio/light/Kconfig || printf '\nconfig T2S_TSL2510\n\ttristate "AMS TSL2510 ambient light sensor (t2s)"\n\tdepends on I2C && IIO\n\thelp\n\t  Rear ALS/flicker sensor on the Galaxy S21+.\n' >> drivers/iio/light/Kconfig
grep -q tsl2510 drivers/iio/light/Makefile || echo 'obj-$(CONFIG_T2S_TSL2510) += tsl2510.o' >> drivers/iio/light/Makefile
grep -q t2s_acpm_cpufreq drivers/cpufreq/Makefile || echo 'obj-m += t2s_acpm_cpufreq.o' >> drivers/cpufreq/Makefile
grep -q t2s_max77705_muic drivers/soc/samsung/Makefile || echo "obj-y += t2s_max77705_muic.o" >> drivers/soc/samsung/Makefile
grep -q t2s_acpm_peek drivers/firmware/Makefile || echo "obj-y += t2s_acpm_peek.o" >> drivers/firmware/Makefile
grep -q t2s_usbphy drivers/phy/Makefile || echo 'obj-\$(CONFIG_GENERIC_PHY) += t2s_usbphy.o' >> drivers/phy/Makefile
grep -q t2s_fmp drivers/firmware/Makefile || echo "obj-y += t2s_fmp.o" >> drivers/firmware/Makefile
M="make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-"
\$M tinyconfig
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s.fragment ../kernel/config/t2s-fingerprint.fragment ../kernel/config/t2s-v13.fragment ../kernel/config/t2s-v17.fragment ../kernel/config/t2s-v19.fragment ../kernel/config/t2s-v20.fragment ../kernel/config/t2s-v22.fragment ../kernel/config/t2s-v21.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-v23.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-v24.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-v25.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-v26.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-v27.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-bt.fragment ../kernel/config/t2s-v29.fragment ../kernel/config/t2s-v30.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-usbhost.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-bthid.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-kexec.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-scanout.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-haptics.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-gyro.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-light.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-v88.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-dp.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-nfc.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-thermal.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-perf.fragment
# cpufreq as MODULE (z3s pattern): built-in registration hung boot at
# 0.4s across three attempts; load .ko from systemd instead.
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-dvfs.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-bypass.fragment
scripts/kconfig/merge_config.sh -m .config ../kernel/config/t2s-abox2100.fragment
# v89: no t2s-v84-nodrm.fragment - DRM, Panfrost and the scanout driver stay on.
\$M olddefconfig
# v89: DRM/GPU back on (GDM needs /dev/dri). All four must be =y.
for k in DRM DRM_PANFROST DRM_EXYNOS2100_SCANOUT DRM_UDL; do
  grep -qE "^CONFIG_\$k=y" .config || { echo "FATAL: CONFIG_\$k not enabled (GDM needs /dev/dri)"; grep -nE "CONFIG_(DRM|DRM_PANFROST|DRM_SIMPLEDRM|DRM_EXYNOS2100_SCANOUT|FB_SIMPLE)[= ]" .config; exit 1; }
done
grep -qE "^CONFIG_EXYNOS_IOMMU=y" .config || { echo "FATAL: EXYNOS_IOMMU not in .config"; grep -nE "CONFIG_(IOMMU_SUPPORT|EXYNOS_IOMMU|COMPILE_TEST|ARCH_EXYNOS|WERROR)[= ]" .config; exit 1; }
# (cpufreq FATAL check removed with the park above)
grep -qE '^CONFIG_INPUT_CS40L2X=y$' .config || { echo "FATAL: INPUT_CS40L2X not enabled"; exit 1; }
# vendor ABOX intentionally disabled for abox2100 (nyl-style) test builds
grep -qE '^CONFIG_SND_SOC_SAMSUNG_ABOX=[ym]$' .config || echo "WARN: SND_SOC_SAMSUNG_ABOX not enabled (abox2100 test config)"
grep -qE '^CONFIG_SND_SOC_EXYNOS2100_MADERA=[ym]$' .config || echo "WARN: SND_SOC_EXYNOS2100_MADERA not enabled (simple-audio-card in abox2100 config)"
grep -qE '^CONFIG_SND_SOC_CS35L41_I2C=y$' .config || { echo "FATAL: SND_SOC_CS35L41_I2C not enabled"; exit 1; }
export KBUILD_MODPOST_WARN=1
\$M -k -j"\$(nproc)" Image
cp arch/arm64/boot/Image ../artifacts/Image.tmp
mv -f ../artifacts/Image.tmp ../artifacts/Image
\$M modules
cp drivers/cpufreq/t2s_acpm_cpufreq.ko ../artifacts/
cp sound/soc/samsung/snd-soc-exynos2100-abox2.ko ../artifacts/ 2>/dev/null || true
cp sound/soc/samsung/snd-soc-exynos2100-abox2.ko ../tools/ 2>/dev/null || true
cp drivers/remoteproc/exynos2100_abox_rproc.ko ../artifacts/ 2>/dev/null || true
cp drivers/remoteproc/exynos2100_abox_rproc.ko ../tools/ 2>/dev/null || true
cp sound/soc/samsung/t2s-audio-machine.ko ../artifacts/ 2>/dev/null || true
cp sound/soc/samsung/t2s-audio-machine.ko ../tools/ 2>/dev/null || true
cp drivers/clk/clk-t2s-acpm-gpu.ko ../artifacts/ 2>/dev/null || true
cp drivers/misc/t2s_cp_smc.ko ../artifacts/ 2>/dev/null || true
cp drivers/clk/clk-t2s-acpm-gpu.ko ../tools/ 2>/dev/null || true
cp sound/soc/samsung/exynos2100-vts-slif.ko ../artifacts/ 2>/dev/null || true
cp sound/soc/samsung/exynos2100-vts-slif.ko ../tools/ 2>/dev/null || true
gcc -E -nostdinc -undef -x assembler-with-cpp -I include -I scripts/dtc/include-prefixes \\
  ../kernel/dts/exynos2100-t2s-firstlight-v127.dts | dtc -I dts -O dtb -o ../$DTB -
IN
if [ "$ENGINE" = host ]; then
  export HOST_BUILD=1
  bash inner14.sh
else
  $ENGINE run --rm -v "$PWD":/w:Z -w /w docker.io/library/debian:stable bash inner14.sh
fi

echo "--- config (every line below must be =y; a missing one was dropped by olddefconfig: stop)"
for k in REGULATOR I2C I2C_EXYNOS5 EXYNOS_USI RTC_CLASS RTC_HCTOSYS EXYNOS_MBOX EXYNOS_ACPM_PROTOCOL MAILBOX BLOCK SCSI SCSI_UFSHCD BLK_DEV_SD EFI_PARTITION EXT4_FS SECURITY_LANDLOCK COREDUMP MAGIC_SYSRQ HOTPLUG_CPU TMPFS CGROUPS NET INET UNIX USB_GADGET USB_DWC3 USB_CDC_COMPOSITE USB_F_ECM USB_F_ACM PSTORE_RAM DEVMEM PINCTRL_EXYNOS_ARM64 PINCTRL_SAMSUNG S3C2410_WATCHDOG POWER_RESET_SYSCON POWER_RESET_SYSCON_POWEROFF KEYBOARD_GPIO_POLLED SERIAL_SAMSUNG MFD_SYSCON GENERIC_PHY INPUT_EVDEV EXYNOS_IOMMU INPUT_MISC INPUT_UINPUT INPUT_CS40L2X LEDS_CLASS FUSE_FS BLK_DEV_LOOP BT RFKILL BT_HCIUART BT_HCIUART_SERDEV BT_HCIUART_BCM SERIAL_DEV_BUS SERIAL_DEV_CTRL_TTYPORT ZONE_DMA ZONE_DMA32 PCI BRCMFMAC_PCIE DMA_RESTRICTED_POOL BACKLIGHT_CLASS_DEVICE; do
  grep -E "^CONFIG_$k=" linux/.config || echo "MISSING CONFIG_$k"
done
grep -E '^CONFIG_(STRICT_DEVMEM|LSM)' linux/.config; grep -E '# CONFIG_STRICT_DEVMEM is not set' linux/.config || true
echo "--- t2s-s2dos05 in Image? (expect >=1)"; grep -c "t2s-s2dos05" artifacts/Image || true
echo "--- t2s-poweroff in Image? (expect >=1)"; grep -c "t2s-poweroff" artifacts/Image || true
echo "--- t2s-s2mps23-keys in Image? (expect >=1)"; grep -c "t2s-s2mps23-pwrkey" artifacts/Image || true
echo "--- s6e3fab backlight in Image? (expect >=1)"; grep -c "s6e3fab-bl" artifacts/Image || true
strings "$DTB" | grep -q 't2s,s2mps23-keys' || { echo "FATAL: s2mps23-keys missing from $DTB"; exit 1; }
strings "$DTB" | grep -q 't2s,s6e3fab-backlight' || { echo "FATAL: s6e3fab-backlight missing from $DTB"; exit 1; }
echo "--- init"; file artifacts/init 2>/dev/null || ls -l artifacts/init
echo "--- t2s_usbphy in Image? (expect >=1)"; grep -c "Exynos2100 USB2 PHY" artifacts/Image || true
echo "--- init v5.0 string embedded in Image? (expect >=1)"; grep -c 'S21+ initramfs init v5.0' artifacts/Image || true
echo "--- scanout driver in Image? (expect >=1)"; grep -c "scanout driver registered" artifacts/Image || true
echo "--- panfrost/drm strings in Image? (expect >=1)"; grep -c -E 'panfrost|drm_get|scanout driver registered' artifacts/Image || true
grep -c "t2s_smc" artifacts/Image || true; ls -l artifacts/Image "$DTB"
strings "$DTB" | grep -q 'maxcpus=1' && { echo "FATAL: maxcpus=1 is still in $DTB (v89 must boot all CPUs)"; exit 1; }
strings "$DTB" | grep -q 'rsv@880000000' || { echo "FATAL: kexec initrd carve-out rsv@880000000 missing from $DTB"; exit 1; }
grep -q 'PSCI CPU_OFF returned' artifacts/Image || { echo "FATAL: cpu_die() park patch missing from artifacts/Image (dormant safety net for hotplug)"; exit 1; }
[ -f bootloader/stub.bin ] || bootloader/build.sh
python3 bootloader/pack.py "$STOCK" "$OUT" --image artifacts/Image --dtb "$DTB" --delay-ms 3000
sha256sum artifacts/Image "$DTB" "$OUT"
ls -l "$STOCK" "$OUT"
echo "== built $OUT. Flash it, then:  ./tools/pushroot.sh  (needs ArchLinuxARM-aarch64-latest.tar.gz)"

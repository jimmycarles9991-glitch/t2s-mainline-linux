# Fingerprint on t2s (mainline) - TEE investigation notes

Status 2026-12-18: **not working**; the whole chain is mapped and the current
blocker is the secure-world trusted storage service (TSS).

Sensor: Egis/QBT qbt2000 on SPI2 (USI2), TZ-owned. The AP kernel driver
stage-1a is ported (power/GPIO/events, /dev/qbt2000_fd); the actual
sensor traffic and matching run in the FINGER trusted application inside
TEEgris.

## The chain

    fingerprint HAL / libfprint
      -> FINGER TA (00000000-0000-0000-0000-46494e474502)
        -> ACSD driver (/dev/acsd_driver, TA 00000007-0007-0007-0707-070707070707)
          -> samsung_drv = TSS (00000005-0005-0005-0505-050505050505)
            -> mq://totss mqueue + /tss/shmem-iwd-%04d channel
              -> RPM proxy (EL3 SMC 0x82003811) -> UFS RPMB LUN (scsi 0xc144)

## Facts established (each cost real hardware time)

- The AP cannot own SPI2: the USI2 sysreg slice write stalls the fabric,
  TZASC guards it, and no AP SMC can reprogram TZASC (only fail-info
  queries exist). Stock sets CONFIG_FINGERPRINT_SECURE=y and disables
  qbtspi.
- tzdev is ported and works for resident TAs (TEEC client: init context,
  prepare, open, invoke). File-based TAs (FINGER, GATEKEEPER, driver TAs)
  are rejected at PREPARE.
- The EL3 log oracle (TZLOG) shows root_task's acsd_api opening
  /dev/acsd_driver. "Driver [2]" in its log is **errno 2 (ENOENT)**, not
  a driver index.
- ACSD_DRV can be opened from our client, but PREPARE returns
  0xffff000d and EL3 logs "Trusted storage is not ready".
- The TSS is samsung_drv: its TA_OpenSessionEntryPoint does
  mq_open("mq://totss"), close does mq_close + mq_unlink
  (src/tsserv/tsserv.c). Clients create mq://fts_<pid>, then open
  mq://totss (libteesl handle_message_queue, TEESL error 0xf0100003 on
  ENOENT). root_task waits only **1 s** for mq://totss after handing the
  TA its socket; on timeout it panics, tzinitd gives up, userboot panics
  (tzinitd.c:52) and the SWd kernel panics.
- Opening samsung_drv from the AP crashes the SWd every time (3/3,
  with and without an inline TA image, with 28 KB and padded shmem).
  Do not repeat without a new idea. A reboot restores the SWd.
- The secure RPMB proxy is implemented (kernel/drivers/misc/t2s_srpmb.c)
  and the EL3 handshake works: SMC 0x82003811 accepts the coherent
  buffer and the GIC hwirq as irqd_to_hwirq reports it (DT SPI + 32 =
  257, not 193). Without it EL3 returns 0x1011e. No RPMB request has
  arrived yet (IRQ count 0) because the TSS never gets far enough.
- Possible cause of the slow TSS start: the SWd gets no DVFS from the AP.
  tzdev has an iwservice channel for SWd CPU frequency requests and
  mainline serves none of it.

## Artifacts

- modem_full / main.bin: CP firmware (docs/MODEM.md)
- startup container (TZAR) with 44 records: /home/tom/fw-work/keep/startup.tzar
  (extracted: /tmp/opencode/tzar_records; not all preserved between boots)
- FINGER TA image: /vendor/tee/00000000-0000-0000-0000-46494e474502 (phone)
- SWd image: /dev/sde on the phone; local copy artifacts/sde-secure-world.bin
- tee runtime bundle (tzdaemon, libteecl, linker64): tools/tee-runtime.tgz
- stock tzts_daemon / tzdaemon / taadaemon: /mnt/android-data/vendor-files/bin
- RPMB proxy source: kernel/drivers/misc/t2s_srpmb.c

## Next steps that could matter

1. Serve the SWd's CPU frequency requests (tzdev iwservice channel +
   t2s cpufreq) so the TSS startup fits in root_task's 1 s window.
   Needs a kernel rebuild/flash.
2. RE how mq://totss is meant to exist before anyone opens samsung_drv
   (maybe an early boot client in Android opens it and keeps it alive).
3. Deeper SWd RE of the mqueue/TSS init from the sde image.

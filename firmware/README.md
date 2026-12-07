# Firmware

No blobs are shipped in this repo (see the root `.gitignore`). You need to
supply these from your own stock device / stock firmware extraction:

| File(s) | Needed for | Where the build expects it |
| --- | --- | --- |
| `firmware/cs40l25a/*` (`cs40l20.bin`, `cs40l20.wmfw`, `cs40l25a.wmfw`, `cs40l25a_cal.wmfw`, `cs40l25a_clab.*`, `cs40l25a_exc.bin`, `cs40l25a_f0.bin`) | CS35L41/CS40L25A haptics + speaker amps | packed into the initramfs by `rootfs/initramfs.list` |
| `firmware/abox_tplg.bin` (+ `txse*.bin`, `rxse.bin`, `AP_AUDIO_SLSI.bin`, `calliope_*.bin`) | ABOX/Calliope DSP audio firmware and topology | `/lib/firmware` on the device |
| `firmware/bcmdhd_sta.bin_b1`, `bcmdhd_clm.blob`, `nvram.txt_*` | BCM4375 Wi-Fi | `/lib/firmware/brcm` on the device |
| `firmware/bcm4375B1_semco_sem.hcd` | BCM4375 Bluetooth | `/lib/firmware/brcm` on the device |

Extract them from a stock firmware dump of your own SM-G996B (system/vendor
partition `lib/firmware`, or a Samsung firmware package for your exact model)
and drop them in place. Do not commit them: they are proprietary, and the
`*.bin`/`*.hcd`/`bcmdhd_*`/`nvram*.txt` patterns in `.gitignore` exist so they
cannot land in the repo by accident.

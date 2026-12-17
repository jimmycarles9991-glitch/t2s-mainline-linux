# t2s (SM-G996B) partition map - WHAT NOT TO TOUCH

Authoritative listing (2026-12-17, from the phone):

```
lsblk -o NAME,SIZE,PARTLABEL          # always run this before ANY write
```

```
NAME    SIZE  PARTLABEL     NAME    SIZE  PARTLABEL
sda1     20M  efs           sda24   64K  vbmeta_system
sda2     20M  sec_efs       sda25   32M  metadata
sda3      4M  steady        sda26    4K  fmp_selftest
sda4      8M  param         sda27  316K  reserved
sda5      8M  up_param      sda28 10.6G  super           (Android system/vendor)
sda6    512K  keystorage    sda29  1.1G  prism
sda7     40M  bota          sda30   30M  optics
sda8      3M  harx          sda31  600M  cache           (boot-image store, ok)
sda9      2M  uh            sda32   50M  omr
sda10     4M  uhcfg         sda33   50M  spu
sda11     8M  dtbo          sda34 106.2G userdata        (Android data + rootfs loop file)
sda12    64K  blcmd
sda13    64M  boot          <- THE ONLY RAW FLASH TARGET
sda14    64M  vendor_boot
sda15    64M  recovery
sda16    70M  radio         (modem)
sda17   7.5M  cp_debug
sda18     1M  nad_refer
sda19   512K persistent
sda20     1M  misc
sda21    52M  keyrefuge
sda22    16M  dqmdbg
sda23    64K  vbmeta
```

Other UFS LUNs (boot chain / firmware):

| dev  | contents (observed)                                      |
|------|----------------------------------------------------------|
| sdb  | LK bootloader (BL2, dumped + analyzed in Ghidra)          |
| sdc  | bootloader data (VDDCALFW clock-name DB seen)             |
| sdd  | CP/secure boot chain, has `cpefs` (CP EFS) on sdd1        |
| sde  | boot chain LUN (unknown contents)                         |

## ALLOWED

- `/dev/sda13` (boot): the only partition we raw-flash (dd a 64 MiB boot image).
- `/dev/sda31` (cache): boot-image store; mount -> `ls` -> single-file
  `rm`/`cp` -> `sync` -> `umount`.
- `/dev/sda34` (userdata): mounted at /mnt/android-data; the rootfs loop
  image lives here. Harmless to work with **through mounted files**
  (normal file ops on the rootfs); never raw-write the partition.

## DO NOT TOUCH (raw writes / mkfs / dd)

- `efs`, `sec_efs` - IMEI + radio NV. Loss = no cellular, unrecoverable.
- `keystorage`, `keyrefuge`, `vbmeta*`, `harx`, `bota`, `uh`, `uhcfg`,
  `blcmd`, `steady`, `param`, `up_param` - boot chain / keys / attestation.
- `optics` - camera calibration.
- `super`, `prism`, `omr`, `spu`, `radio`, `dtbo`, `vendor_boot`, `recovery`,
  `metadata` - Android system side; we don't touch them from Linux.
- `sdb`-`sde` - the bootloader LUNs.

## RULES

1. GPT entries are 0-based, `/dev/sdaN` is 1-based. Never map indexes in
   your head: read `PARTLABEL` from the device itself.
2. Before any `mkfs`/`dd`/`rm`: `lsblk -o NAME,SIZE,PARTLABEL`, check the
   label AND the size. A size mismatch is a stop sign.
3. Prefer the smallest blast radius: mount -> list -> single-file op ->
   `sync` -> verify -> `umount`. No wildcards, no recursive deletes.
4. Reading `/dev/sda` GPT is safe; writing anywhere except sda13/sda31
   (and files on mounted sda34) is not.

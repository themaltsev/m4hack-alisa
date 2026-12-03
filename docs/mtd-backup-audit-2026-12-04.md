# MTD backup audit — 2026-12-04

Incomplete backup: six of seven partitions transferred to Ubuntu; mtd0 bootloader failed with ENODEV at eraseblock 1 offset 129024 (absolute 260096). A separate read at that address also failed. The partial file is not a valid complete image. Do not treat this set as disaster recovery.

Private storage: `/root/backups/m4hack-alisa/mtd-20261204-021954`, directory 0700, files 0600, outside Git. Metadata, mount state, `/proc/mtd`, geometry, sysfs ECC/bad-block counts, nanddump help, parameters, logs and SHA256SUMS stored there. The image stream was `nanddump --bb=padbad --oob /dev/mtdN` over SSH, ECC default (not raw/noecc). `mtdNro` was not accepted by nanddump's device lookup. `padbad` substitutes data for bad blocks, so contents of bad blocks are not preserved. Page 2048 bytes, OOB 64 bytes, eraseblock 131072 bytes; sysfs reported ECC strength 0, corrected and failed counters 0, which does not establish actual ECC protection or forensic completeness. Bad blocks: mtd5 has 2; others report 0. Exact bad-block locations were not independently recorded.

| MTD | Role | Bytes including OOB | SHA256 | Result |
|---|---|---:|---|---|
| 0 | bootloader | partial only | — | ENODEV; incomplete |
| 1 | tpl | 2162688 | bbd8ba4e525e42aadd5656ff21b8e75b794aca2e8b6e1261cab99544f40240d2 | size/hash OK |
| 2 | boot | 10813440 | 64b2536a6d37aba49e473d3adfc534964d6411b86be9f0680f6fd13356a9e5cf | size/hash OK |
| 3 | system | 86507520 | 86e570b8a2c4aea68e3289dc96c2fcff047989c78142a0be5e378ecaa8333426 | size/hash OK |
| 4 | nv | 1081344 | 2b936df82ff3c00e26faefee40d3fa58c433e3ab800c869a050efbd20b5d83b2 | size/hash OK |
| 5 | bkupgrade | 113811456 | 4c272e5e8a32ec0f4dfc66e27874493878f5f1719fd3b6b86f07636498079e9c | size/hash OK, two bad blocks |
| 6 | recovery | 53796864 | 9de1549eef06e54a5185b41dda626a84a20131fa350836e9ddd23aa3d75bee67 | size/hash OK |

Sizes checked against partition size × 2112/2048, and local SHA256SUMS rechecked. This verifies received files, not source identity or restorability. During acquisition mtd3 (UBIFS rootfs) and mtd5 (UBIFS /bkupgrade) were mounted rw and actively changing; mtd4 was mounted ro at /tee. The copies are not atomic snapshots or mutually consistent. UBI wear levelling, journal activity and bad-block substitution further limit restoration. No restore was attempted. Any recovery procedure must separately establish compatible NAND/OOB/ECC handling, bootloader acquisition and external recovery access; never blindly flash these files.

Isolation remained active; no reboot or process termination. The source partitions were accessed with the read-oriented nanddump tool; no flash writes requested.

## Follow-up: read-only investigation

- `mtdinfo -M` on all seven devices produced an eraseblock map, saved privately as `mtd-map.txt` (SHA256 `4dea5fe345474e2fafc86947f9c49c69956c0933ed9191fefaa21ed71e4ccae2`). Only mtd5 has bad blocks: eraseblocks 728 and 729, partition offsets `0x05b00000` and `0x05b20000`. Other partitions show no marked bad blocks. This supersedes the earlier missing-map note.
- mtd0 geometry 2 MiB, 16 eraseblocks of 128 KiB, 2048-byte pages, 64-byte OOB. ENODEV at `0x3f800` is inside the partition, not an end boundary. Reads at `0x3f000`, `0x40000`, `0x1ff800` succeed; `0x7f800`, `0xbf800`, `0xff800`, `0x13f800`, `0x17f800`, `0x1bf800` fail, while `0x1f800` and `0x5f800` succeed. The platform driver identifies as `aml_mtd_nand`; no relevant NAND error appeared in the available current kernel ring excerpt. The repeating positions indicate a driver/device-specific read behavior, but the exact cause, driver implementation and whether protection is involved remain unproved. No bypass attempted. Partial mtd0 is still not a complete image.
- On Ubuntu, inspecting data pages without modifying images: mtd2 and mtd6 start with `ANDROID!` boot image headers (2048-byte page size). Header values: mtd2 kernel 5,775,360 bytes, ramdisk 0; mtd6 kernel 5,773,312 bytes, ramdisk 18,270,208 bytes, second 51,200 bytes. mtd3 has `UBI#` at the start of all 640 eraseblocks; EC headers report VID offset 2048 and data offset 4096. Header signatures are structural indicators, not full CRC, bootability or restore validation. Dumps include OOB interleaved every 2048 bytes and must not be blindly flashed as conventional images.
- Official Yandex Mini 2 factory-reset guidance requires power cycling and reactivation/update: https://alice.yandex.ru/support/ru/station/settings/reset-mini2.html . This is not evidence that reset repairs a corrupted rootfs, and it may erase data, remove access or update firmware. The recovery partition has an Android boot header, but its actual recovery functionality or invocation was not established. For corruption, vendor support/service is the only identified official escalation; no proven offline reflash method found. Reset, reboot, writes and recovery were not performed.

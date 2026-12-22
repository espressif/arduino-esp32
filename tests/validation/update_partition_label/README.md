# Update Partition Label Validation Test

Validates that `Update.begin()` writes a file system update to the partition named by its `label` argument, keeps the first-match search when no label is given, and rejects a label that names no partition eligible for the command with `UPDATE_ERROR_NO_PARTITION`. No network is needed.

The suite has its own `partitions.csv` with two FAT, two LittleFS and two SPIFFS partitions, so that a label can select a partition that is not the first of its type, plus one data partition (`other`) that no file system command may select. FAT and LittleFS come before SPIFFS, so `U_FLASHFS` without a label has to skip them.

**Destructive:** the test erases and writes every partition from `fat_a` to `other`. Before erasing anything it checks that the running partition table is exactly `partitions.csv` (number of entries, order, label, type, subtype, offset and size, none encrypted or read-only). If it is not, only `test_partition_table_is_partitions_csv` runs, and it fails.

Before each 4 KiB update, the test erases the target partition and fills every other test partition with a marker byte. Afterwards it reads back every test partition in full: the target must hold exactly the written data followed by erased bytes, and every other test partition must still hold the marker, so an unwanted erase is detected too. A rejected update must leave every test partition holding the marker.

## Test Cases

| Test Function | Description |
|---|---|
| `test_partition_table_is_partitions_csv` | The running partition table is exactly `partitions.csv` |
| `test_spiffs_without_label_writes_first_spiffs` | `U_SPIFFS` without a label writes `spiffs_a` |
| `test_fatfs_without_label_writes_first_fat` | `U_FATFS` without a label writes `fat_a` |
| `test_littlefs_without_label_writes_first_littlefs` | `U_LITTLEFS` without a label writes `littlefs_a` |
| `test_flashfs_without_label_writes_first_spiffs` | `U_FLASHFS` without a label writes `spiffs_a`, although FAT and LittleFS partitions come first in the table |
| `test_spiffs_label_selects_second_spiffs` | `U_SPIFFS` with label `spiffs_b` writes `spiffs_b` |
| `test_fatfs_label_selects_second_fat` | `U_FATFS` with label `fat_b` writes `fat_b` |
| `test_littlefs_label_selects_second_littlefs` | `U_LITTLEFS` with label `littlefs_b` writes `littlefs_b` |
| `test_flashfs_label_selects_spiffs` | `U_FLASHFS` with label `spiffs_b` writes `spiffs_b` |
| `test_flashfs_label_selects_fat` | `U_FLASHFS` with label `fat_b` writes `fat_b` |
| `test_flashfs_label_selects_littlefs` | `U_FLASHFS` with label `littlefs_b` writes `littlefs_b` |
| `test_unknown_label_is_rejected` | Each file system command with a label that matches no partition is rejected by `begin()` with `UPDATE_ERROR_NO_PARTITION` and writes nothing |
| `test_label_of_another_file_system_is_rejected` | `U_SPIFFS`, `U_FATFS` and `U_LITTLEFS` with the label of another file system's partition are rejected by `begin()` with `UPDATE_ERROR_NO_PARTITION` and write nothing |
| `test_label_of_non_file_system_partition_is_rejected` | Each file system command with the label `other` is rejected by `begin()` with `UPDATE_ERROR_NO_PARTITION` and writes nothing |

## Requirements

- **Hardware**: Any ESP32 variant with a configured flash size of at least 4 MB (the partition table ends at 0x21E000)

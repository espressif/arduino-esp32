/*
 * Update Partition Label Validation Test
 *
 * Checks that Update.begin() writes a file system update to the partition named by its
 * label argument, keeps the first-match search when no label is given, and rejects a
 * label that names no partition eligible for the command.
 *
 * Destructive: the test erases and writes the test partitions of its own partitions.csv
 * (fat_a to other). Before erasing anything it checks that the running partition table
 * is exactly partitions.csv. If it is not, only the table test runs, and it fails.
 */

#include <Arduino.h>
#include <Update.h>
#include <esp_partition.h>
#include <unity.h>

// Bytes written by each update. Every test partition is twice as large, so the rest of
// the target partition must stay erased.
static const size_t kUpdateSize = 4096;

// Fills every test partition that an update must leave alone, so that erasing it is detected too.
static const uint8_t kKeep = 0x3C;

struct TableEntry {
  const char *label;
  esp_partition_type_t type;
  esp_partition_subtype_t subtype;
  uint32_t offset;
  uint32_t size;
};

// partitions.csv, entry for entry and in order.
static const TableEntry kTable[] = {
  {"nvs", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, 0x9000, 0x5000},
  {"factory", ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, 0x10000, 0x1F0000},
  {"fat_a", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, 0x200000, 0x2000},
  {"fat_b", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, 0x202000, 0x2000},
  {"littlefs_a", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, 0x204000, 0x2000},
  {"littlefs_b", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, 0x206000, 0x2000},
  {"spiffs_a", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, 0x208000, 0x2000},
  {"spiffs_b", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, 0x20A000, 0x2000},
  {"other", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_UNDEFINED, 0x20C000, 0x2000},
  {"coredump", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, 0x20E000, 0x10000},
};
static const size_t kTableSize = sizeof(kTable) / sizeof(kTable[0]);

// The partitions the test erases and writes. "other" is a data partition that no file system command may select.
static const char *const kTestPartitions[] = {"fat_a", "fat_b", "littlefs_a", "littlefs_b", "spiffs_a", "spiffs_b", "other"};

static const char *const kTableMessage = "the running partition table is not partitions.csv; nothing was erased";
static bool tableMatches = false;
static uint8_t buffer[kUpdateSize];

enum Content {
  ERASED,  // 0xFF in every byte
  UPDATE,  // the update pattern in the first kUpdateSize bytes, then 0xFF
  KEEP,    // kKeep in every byte
};

struct UpdateResult {
  bool begun;     // Update.begin() accepted the update
  bool finished;  // begin(), write() and end() all succeeded
};

static uint8_t pattern(size_t i) {
  return (uint8_t)(i * 7 + 0x5A);
}

static const char *labelName(const char *label) {
  return label ? label : "NULL";
}

// Prints the running partition table and compares it with kTable: number of entries, order,
// label, type, subtype, offset and size. No entry may be encrypted or read-only.
static bool checkPartitionTable() {
  bool ok = true;
  size_t i = 0;
  // esp_partition_next() releases the iterator when it reaches the end of the list.
  for (esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL); it != NULL;
       it = esp_partition_next(it), i++) {
    const esp_partition_t *p = esp_partition_get(it);
    bool same = i < kTableSize && strcmp(p->label, kTable[i].label) == 0 && p->type == kTable[i].type && p->subtype == kTable[i].subtype
                && p->address == kTable[i].offset && p->size == kTable[i].size && !p->encrypted && !p->readonly;
    Serial.printf(
      "%-9s %-16s type 0x%02x subtype 0x%02x offset 0x%06lx size 0x%06lx%s%s\n", same ? "ok" : "DIFFERENT", p->label, (unsigned)p->type, (unsigned)p->subtype,
      (unsigned long)p->address, (unsigned long)p->size, p->encrypted ? " encrypted" : "", p->readonly ? " readonly" : ""
    );
    ok = ok && same;
  }
  if (i != kTableSize) {
    Serial.printf("expected %u partitions, found %u\n", (unsigned)kTableSize, (unsigned)i);
    ok = false;
  }
  return ok;
}

static const esp_partition_t *testPartition(const char *label) {
  return esp_partition_find_first(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, label);
}

static bool partitionHolds(const char *label, Content content) {
  const esp_partition_t *p = testPartition(label);
  if (p == NULL) {
    return false;
  }
  for (size_t offset = 0; offset < p->size; offset += sizeof(buffer)) {
    if (esp_partition_read(p, offset, buffer, sizeof(buffer)) != ESP_OK) {
      return false;
    }
    for (size_t i = 0; i < sizeof(buffer); i++) {
      size_t position = offset + i;
      uint8_t expected = content == KEEP ? kKeep : (content == UPDATE && position < kUpdateSize) ? pattern(position) : 0xFF;
      if (buffer[i] != expected) {
        return false;
      }
    }
  }
  return true;
}

// Checks every test partition: `target` holds `content`, every other one still holds kKeep.
static void assertPartitions(const char *target, Content content) {
  char message[64];
  for (const char *label : kTestPartitions) {
    Content expected = (target != NULL && strcmp(label, target) == 0) ? content : KEEP;
    snprintf(message, sizeof(message), "%s does not hold %s", label, expected == UPDATE ? "the update" : expected == KEEP ? "its fill" : "erased bytes");
    TEST_ASSERT_TRUE_MESSAGE(partitionHolds(label, expected), message);
  }
}

// Erases every test partition and fills all but `target` with kKeep. A NULL target fills them all.
static void prepare(const char *target) {
  // Never erase or write anything unless the running table is partitions.csv.
  TEST_ASSERT_TRUE_MESSAGE(tableMatches, kTableMessage);
  for (const char *label : kTestPartitions) {
    const esp_partition_t *p = testPartition(label);
    TEST_ASSERT_NOT_NULL_MESSAGE(p, label);
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, esp_partition_erase_range(p, 0, p->size), label);
    if (target == NULL || strcmp(label, target) != 0) {
      memset(buffer, kKeep, sizeof(buffer));
      for (size_t offset = 0; offset < p->size; offset += sizeof(buffer)) {
        TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, esp_partition_write(p, offset, buffer, sizeof(buffer)), label);
      }
    }
  }
  assertPartitions(target, ERASED);
}

// Goes on to write() and end() whenever begin() accepts, also where a rejection is expected, so that the partition written can be read back.
static UpdateResult runUpdate(int command, const char *label) {
  TEST_ASSERT_TRUE_MESSAGE(tableMatches, kTableMessage);
  for (size_t i = 0; i < kUpdateSize; i++) {
    buffer[i] = pattern(i);
  }
  UpdateResult result = {false, false};
  result.begun = Update.begin(kUpdateSize, command, -1, LOW, label);
  if (!result.begun) {
    return result;
  }
  if (Update.write(buffer, kUpdateSize) != kUpdateSize) {
    Update.abort();
    return result;
  }
  result.finished = Update.end();
  return result;
}

static void expectWritten(int command, const char *label, const char *target) {
  char message[96];
  prepare(target);
  UpdateResult result = runUpdate(command, label);
  snprintf(message, sizeof(message), "command %d, label %s: update failed, error %u", command, labelName(label), (unsigned)Update.getError());
  TEST_ASSERT_TRUE_MESSAGE(result.finished, message);
  assertPartitions(target, UPDATE);
}

static void expectRejected(int command, const char *label) {
  char message[96];
  prepare(NULL);
  UpdateResult result = runUpdate(command, label);
  snprintf(message, sizeof(message), "command %d, label %s: begin() accepted the label", command, labelName(label));
  TEST_ASSERT_FALSE_MESSAGE(result.begun, message);
  snprintf(message, sizeof(message), "command %d, label %s", command, labelName(label));
  TEST_ASSERT_EQUAL_MESSAGE(UPDATE_ERROR_NO_PARTITION, Update.getError(), message);
  TEST_ASSERT_FALSE_MESSAGE(Update.isRunning(), message);
  assertPartitions(NULL, KEEP);
}

void setUp(void) {}

void tearDown(void) {
  if (Update.isRunning()) {
    Update.abort();
  }
}

void test_partition_table_is_partitions_csv(void) {
  TEST_ASSERT_TRUE_MESSAGE(tableMatches, kTableMessage);
}

// Without a label, each command keeps writing the first partition it finds.

void test_spiffs_without_label_writes_first_spiffs(void) {
  expectWritten(U_SPIFFS, NULL, "spiffs_a");
}

void test_fatfs_without_label_writes_first_fat(void) {
  expectWritten(U_FATFS, NULL, "fat_a");
}

void test_littlefs_without_label_writes_first_littlefs(void) {
  expectWritten(U_LITTLEFS, NULL, "littlefs_a");
}

// U_FLASHFS prefers SPIFFS, even though FAT and LittleFS partitions come first in the table.
void test_flashfs_without_label_writes_first_spiffs(void) {
  expectWritten(U_FLASHFS, NULL, "spiffs_a");
}

// A label selects that partition, also when it is not the first of its type.

void test_spiffs_label_selects_second_spiffs(void) {
  expectWritten(U_SPIFFS, "spiffs_b", "spiffs_b");
}

void test_fatfs_label_selects_second_fat(void) {
  expectWritten(U_FATFS, "fat_b", "fat_b");
}

void test_littlefs_label_selects_second_littlefs(void) {
  expectWritten(U_LITTLEFS, "littlefs_b", "littlefs_b");
}

void test_flashfs_label_selects_spiffs(void) {
  expectWritten(U_FLASHFS, "spiffs_b", "spiffs_b");
}

void test_flashfs_label_selects_fat(void) {
  expectWritten(U_FLASHFS, "fat_b", "fat_b");
}

void test_flashfs_label_selects_littlefs(void) {
  expectWritten(U_FLASHFS, "littlefs_b", "littlefs_b");
}

// A label that names no eligible partition fails before anything is written.

void test_unknown_label_is_rejected(void) {
  expectRejected(U_SPIFFS, "missing");
  expectRejected(U_FATFS, "missing");
  expectRejected(U_LITTLEFS, "missing");
  expectRejected(U_FLASHFS, "missing");
}

void test_label_of_another_file_system_is_rejected(void) {
  expectRejected(U_SPIFFS, "fat_a");
  expectRejected(U_SPIFFS, "littlefs_a");
  expectRejected(U_FATFS, "spiffs_a");
  expectRejected(U_FATFS, "littlefs_a");
  expectRejected(U_LITTLEFS, "spiffs_a");
  expectRejected(U_LITTLEFS, "fat_a");
}

void test_label_of_non_file_system_partition_is_rejected(void) {
  expectRejected(U_FLASHFS, "other");
  expectRejected(U_SPIFFS, "other");
  expectRejected(U_FATFS, "other");
  expectRejected(U_LITTLEFS, "other");
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(10);
  }

  tableMatches = checkPartitionTable();

  UNITY_BEGIN();
  RUN_TEST(test_partition_table_is_partitions_csv);
  if (tableMatches) {
    RUN_TEST(test_spiffs_without_label_writes_first_spiffs);
    RUN_TEST(test_fatfs_without_label_writes_first_fat);
    RUN_TEST(test_littlefs_without_label_writes_first_littlefs);
    RUN_TEST(test_flashfs_without_label_writes_first_spiffs);
    RUN_TEST(test_spiffs_label_selects_second_spiffs);
    RUN_TEST(test_fatfs_label_selects_second_fat);
    RUN_TEST(test_littlefs_label_selects_second_littlefs);
    RUN_TEST(test_flashfs_label_selects_spiffs);
    RUN_TEST(test_flashfs_label_selects_fat);
    RUN_TEST(test_flashfs_label_selects_littlefs);
    RUN_TEST(test_unknown_label_is_rejected);
    RUN_TEST(test_label_of_another_file_system_is_rejected);
    RUN_TEST(test_label_of_non_file_system_partition_is_rejected);
  }
  UNITY_END();
}

void loop() {}

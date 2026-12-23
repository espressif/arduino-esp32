// Combined BLE validation test: CLIENT
// Cases: basic lifecycle, BLE5 ext+periodic scan, GATT client, notifications,
//         large writes, descriptors, write-no-response, server disconnect,
//         security, PHY/DLE, reconnect

#include <Arduino.h>
#include <BLE.h>
#include "core/BLEValidationHooks.h"
#include <atomic>

static_assert(BLE_VALIDATION_HOOKS, "validation sketches require -DBLE_VALIDATION_HOOKS");
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "../../common/test_selector.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>
#include <vector>

static const BLEUUID serviceUUID("4fafc201-1fb5-459e-8fcc-c5c9c331914b");
static const BLEUUID rwCharUUID("beb5483e-36e1-4688-b7f5-ea07361b26a8");
static const BLEUUID notifyCharUUID("cba1d466-344c-4be3-ab3f-189f80dd7518");
static const BLEUUID indicateCharUUID("d5f782b2-a36e-4d68-947c-0e9a5f2c78e1");
static const BLEUUID secureCharUUID("ff1d2614-e2d6-4c87-9154-6625d39ca7f8");
static const BLEUUID descCharUUID("a3c87501-8ed3-4bdf-8a39-a01bebede295");
static const BLEUUID writeNrCharUUID("1c95d5e3-d8f7-413a-bf3d-7a2e5d7be87e");
// Case 4 / Case 7: the server's onRead handlers produce a fresh value per read.
static const BLEUUID dynamicReadCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a35");
static const BLEUUID dynamicReadDescUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a36");
// Case 4 / Case 7: 512-byte values produced per read by the server's onRead.
static const BLEUUID longReadCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a37");
static const BLEUUID longReadDescUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a38");
static const BLEUUID snapshotCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a3a");
static const BLEUUID dualCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a3b");
static const BLEUUID tmpSvcUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a3c");
static const BLEUUID tmpCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a3d");
static const BLEUUID busySvcUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a3e");
static const BLEUUID busyCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a3f");
static const BLEUUID edgeSvcUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a40");
static const BLEUUID peerCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a41");
static const BLEUUID queueSvcUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a42");
static const BLEUUID queueCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a43");
static const BLEUUID timeoutCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a44");
static const BLEUUID writableDescUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a45");
static const BLEUUID bondCccdSvcUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a50");
static const BLEUUID bondCccdNotifyUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a51");
static const BLEUUID bondCccdBothUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a52");
// Defined before any function so the Arduino preprocessor's injected prototypes
// can name this type (it inserts them above the first function).
struct LongReadJob {
  BLERemoteCharacteristic chr;
  String values[8];
  size_t lengths[8] = {};
  char gens[8] = {};
  bool uniform[8] = {};
  int count = 0;
  uint32_t timeoutMs = 3000;
  std::atomic<bool> *go = nullptr;
  std::atomic<bool> done{false};
};
struct GattWriteJob {
  BLERemoteCharacteristic chr;
  const char *value = nullptr;
  int count = 0;
  bool withResponse = true;
  std::atomic<bool> *go = nullptr;
  std::atomic<int> failures{0};
  std::atomic<int> busyRetries{0};
  std::atomic<bool> done{false};
};
struct ServiceDiscoveryRaceJob {
  BLERemoteService service;
  BLEUUID uuid;
  bool aggregate = false;
  std::atomic<bool> *go = nullptr;
  std::atomic<bool> entered{false};
  std::atomic<bool> done{false};
  std::atomic<size_t> resultCount{0};
  BLERemoteCharacteristic result;
};
struct DescriptorDiscoveryRaceJob {
  BLERemoteCharacteristic chr;
  BLEUUID uuid;
  bool aggregate = false;
  std::atomic<bool> *go = nullptr;
  std::atomic<bool> entered{false};
  std::atomic<bool> done{false};
  std::atomic<size_t> resultCount{0};
  BLERemoteDescriptor result;
};
struct BLEStreamShutdownRaceJob {
  BLEStream *stream = nullptr;
  std::atomic<bool> streamEndDone{false};
  std::atomic<bool> hostEndDone{false};
};
struct ScanShutdownJob {
  std::atomic<bool> started{false};
  std::atomic<bool> done{false};
};
struct ScanHostShutdownJob {
  std::atomic<bool> done{false};
};
#if BLE_L2CAP_SUPPORTED
struct L2CAPRaceJob {
  BLEL2CAPChannel channel;
  const uint8_t *data = nullptr;
  size_t len = 0;
  BTStatus status = BTStatus::Fail;
  uint16_t mtu = 0;
  volatile bool started = false;
  volatile bool done = false;
};
struct L2CAPFullMtuJob {
  BLEL2CAPChannel channel;
  uint8_t index = 0;
  volatile uint32_t sent = 0;
  volatile uint32_t writeOk = 0;
  volatile bool done = false;
};
#endif
// Case 4: value the server set through a handle from a const lookup.
static const BLEUUID constLookupCharUUID("7f3a9c2e-5b1d-4e8f-a6c4-2d9b8e1f0a39");
static const BLEUUID permFailClosedCharUUID("e8b1d3a1-6b3e-4a5d-9f1d-9b7e5c3a2f41");
// Case 15: custom-UUID descriptor on DESC_CHAR declared as read-only. The
// client reads it (should succeed) and then writes to it (should be rejected
// at the ATT layer), exercising runtime enforcement of the descriptor
// permissions on both NimBLE and Bluedroid.
static const BLEUUID descReadOnlyUUID("b5f3e2c1-8a9e-4b7c-9f3d-2e8a5b7c3f91");
// Case 18 (authorization) + Case 19 (encrypted).
static const BLEUUID authzCharUUID("ca11aaaa-1111-4222-8333-444455556666");
static const BLEUUID encryptedCharUUID("ca11bbbb-1111-4222-8333-444455556666");
// Case 23 (error paths): these UUIDs are advertised as absent.
static const BLEUUID unknownSvcUUID("deadbeef-0000-0000-0000-000000000001");
static const BLEUUID unknownCharUUID("deadbeef-0000-0000-0000-000000000002");

String targetName;

// Shared by the GATT cases (cases 3 to 12). They used to live in setup(),
// where later cases reused the link and handles created by gatt_setup_connect.
BTStatus status;
BLEClient client;
BLERemoteService svc;
BLERemoteCharacteristic rwChr;
String val;

// True once BLE.end(true) ran in memory_release. The stack cannot come back until reboot.
bool memoryReleased = false;
BTAddress targetAddr;

// Case 16: client-side MTU + conn-params callback state. Set from the BLE
// stack task. Logged from the Arduino task after the case start marker.
volatile bool clientMtuChanged = false;
volatile uint16_t clientMtuLast = 0;
volatile bool clientConnParamsUpdated = false;
// Case 16: event-ordering guard: onMtuChanged must fire AFTER onConnect on
// both backends (see DESIGN.md backend contract: Client MTU exchange). clientConnectFired
// is set in onConnect. clientMtuAfterConnect snapshots it inside onMtuChanged so
// the harness can catch a regression where the MTU request precedes onConnect
// (the historical Bluedroid CONNECT_EVT behavior).
volatile bool clientConnectFired = false;
volatile bool clientMtuAfterConnect = false;
// Ordering guards: set inside onResult if the device is already in
// getResults() (cache-before-callback), and inside onDisconnect if the
// link state is already torn down (teardown-before-callback).
volatile bool scanCacheInCallbackOk = false;
volatile bool clientDisconnectTornDown = false;
// Case 10: onIdentity must fire exactly once per connection on both backends
// (NimBLE surfaces identity on both IDENTITY_RESOLVED and ENC_CHANGE and is
// deduped in the library. Bluedroid fires it once from AUTH_CMPL). Reset before
// the case-10 pairing connect. Asserted == 1 after pairing.
volatile int clientIdentityCount = 0;
volatile uint16_t clientConnParamsReqInterval = 0;
volatile uint16_t clientConnParamsReqLatency = 0;
volatile uint16_t clientConnParamsReqTimeout = 0;
// Case 29: when armed, the onConnParamsUpdateRequest pre-accept hook rejects
// the peripheral's request (returns false) instead of accepting it. Also latches
// whether the hook fired at all so the case can self-skip on Bluedroid, which
// has no pre-accept hook.
volatile bool clientRejectConnParams = false;
volatile bool clientConnParamsReqFired = false;
// Case 31 (NC reject) / Case 32 (passkey entry). When clientRejectPairing is
// armed the numeric-comparison confirm handler returns false to reject the
// pairing. clientLastAuthSuccess latches the success flag reported by
// onAuthenticationComplete so the cases can assert failure/success.
volatile bool clientRejectPairing = false;
volatile bool clientAuthCompleteFired = false;
volatile bool clientLastAuthSuccess = false;
// Case 32: the central is KeyboardOnly and supplies this fixed passkey (shown
// by the DisplayOnly peripheral via a matching static passkey) so passkey-entry
// pairing succeeds deterministically without a human in the loop.
static const uint32_t PASSKEY_ENTRY_STATIC = 398215;

// Cross-stack event-order parity trace. Each client lifecycle callback appends a
// short tag to a fixed-size in-RAM sequence. The case-10 pairing lifecycle emits
// it as "ORDER=<tag,tag,...>" so test_ble.py can assert the same golden order on
// NimBLE (esp32s3) and Bluedroid (esp32). Allocation-free and callback-safe: tags
// are string literals and appends happen on the single BLE host task. The trace is
// reset from the Arduino task before the case-10 connect (no callback in flight).
static const char *clientOrderTags[16];
volatile int clientOrderN = 0;
static void recordClientEvent(const char *tag) {
  int n = clientOrderN;
  if (n < (int)(sizeof(clientOrderTags) / sizeof(clientOrderTags[0]))) {
    clientOrderTags[n] = tag;
    clientOrderN = n + 1;
  }
}
static void reportClientOrder(const char *label) {
  String seq;
  int n = clientOrderN;
  for (int i = 0; i < n; i++) {
    if (i) {
      seq += ",";
    }
    seq += clientOrderTags[i];
  }
  Serial.printf("[CLIENT] %s ORDER=%s\n", label, seq.c_str());
}

// ========================= Host line handling ===============================

// Reads queued host lines. Sets doneSeen when CASE_DONE arrives. When token is
// not null, sets *tokenSeen when that exact line arrives. Other lines are dropped.
static void readHostLines(const char *token, bool *tokenSeen, bool &doneSeen) {
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  while (testSelectorReadLine(line, sizeof(line))) {
    if (strcmp(line, "CASE_DONE") == 0) {
      doneSeen = true;
    } else if (token != nullptr && tokenSeen != nullptr && strcmp(line, token) == 0) {
      *tokenSeen = true;
    }
  }
}

// Drops host lines left over from the previous case.
static void dropPendingHostLines() {
  bool ignored = false;
  readHostLines(nullptr, nullptr, ignored);
}

// Waits up to timeoutMs for one exact host token. CASE_DONE ends the wait early
// and is reported through doneSeen, so finishCase() does not wait for it again.
static bool waitHostToken(const char *token, uint32_t timeoutMs, bool &doneSeen) {
  bool seen = false;
  unsigned long deadline = millis() + timeoutMs;
  while (!seen && !doneSeen && (int32_t)(deadline - millis()) > 0) {
    readHostLines(token, &seen, doneSeen);
    delay(5);
  }
  return seen;
}

// Callback helpers installed on every BLEClient we create so conninfo_and_params
// can assert MTU + conn-params events fired on the client side too.
static void installClientCallbacks(BLEClient c) {
  c.onConnect([](BLEClient, const BLEConnInfo &) {
    clientConnectFired = true;
    recordClientEvent("CONNECT");
  });
  c.onMtuChanged([](BLEClient, const BLEConnInfo &, uint16_t mtu) {
    // Snapshot connect-fired state to enforce onConnect-before-onMtuChanged.
    clientMtuAfterConnect = clientConnectFired;
    clientMtuLast = mtu;
    clientMtuChanged = true;
    recordClientEvent("MTU");
  });
  c.onConnParamsUpdateRequest([](BLEClient, const BLEConnParams &p) -> bool {
    clientConnParamsReqInterval = p.maxInterval;
    clientConnParamsReqLatency = p.latency;
    clientConnParamsReqTimeout = p.timeout;
    clientConnParamsUpdated = true;
    clientConnParamsReqFired = true;
    // Case 29 arms a rejection. Every other case accepts.
    return !clientRejectConnParams;
  });
  c.onIdentity([](const BLEClient &, const BLEConnInfo &) {
    clientIdentityCount = clientIdentityCount + 1;
    recordClientEvent("IDENTITY");
  });
  c.onDisconnect([](BLEClient &cl, const BLEConnInfo &, uint8_t) {
    // DESIGN ordering: connection state and the discovered tree are
    // torn down before onDisconnect is delivered.
    clientDisconnectTornDown = !cl.isConnected() && cl.getServices().empty();
  });
}

// The server fills each long value with a single letter that advances per
// onRead call, so a read assembled from more than one onRead is not uniform.
static void reportLongRead(const char *label, int index, const String &v) {
  bool uniform = v.length() > 0;
  for (size_t i = 1; uniform && i < v.length(); i++) {
    uniform = (v[i] == v[0]);
  }
  Serial.printf("[CLIENT] %s %d: len=%u gen=%c uniform=%d\n", label, index, (unsigned)v.length(), v.length() ? v[0] : '?', (int)uniform);
}

static bool valueIsUniform(const String &v) {
  if (v.length() == 0) {
    return false;
  }
  for (size_t i = 1; i < v.length(); i++) {
    if (v[i] != v[0]) {
      return false;
    }
  }
  return true;
}

static void fillLongReadJob(LongReadJob *job, int index, const String &v) {
  job->values[index] = v;
  job->lengths[index] = v.length();
  job->gens[index] = v.length() ? v[0] : '?';
  job->uniform[index] = valueIsUniform(v);
}

static void longReadJobTask(void *arg) {
  auto *job = static_cast<LongReadJob *>(arg);
  while (job->go && !job->go->load(std::memory_order_acquire)) {
    taskYIELD();
  }
  for (int i = 0; i < job->count; i++) {
    fillLongReadJob(job, i, job->chr.readValue(job->timeoutMs));
  }
  job->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void gattWriteJobTask(void *arg) {
  auto *job = static_cast<GattWriteJob *>(arg);
  while (job->go && !job->go->load(std::memory_order_acquire)) {
    taskYIELD();
  }
  for (int i = 0; i < job->count; i++) {
    BTStatus status = BTStatus::Busy;
    for (int retry = 0; retry < 100 && status == BTStatus::Busy; retry++) {
      status = job->chr.writeValue(String(job->value), job->withResponse);
      if (status == BTStatus::Busy) {
        job->busyRetries.fetch_add(1, std::memory_order_relaxed);
        delay(1);
      }
    }
    if (!status) {
      job->failures.fetch_add(1, std::memory_order_relaxed);
    }
  }
  job->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void serviceDiscoveryRaceTask(void *arg) {
  auto *job = static_cast<ServiceDiscoveryRaceJob *>(arg);
  while (job->go && !job->go->load(std::memory_order_acquire)) {
    taskYIELD();
  }
  job->entered.store(true, std::memory_order_release);
  size_t count = 0;
  if (job->aggregate) {
    auto results = job->service.getCharacteristics();
    count = results.size();
    if (!results.empty()) {
      job->result = results.front();
    }
  } else {
    job->result = job->service.getCharacteristic(job->uuid);
    count = job->result ? 1 : 0;
  }
  job->resultCount.store(count, std::memory_order_relaxed);
  job->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void descriptorDiscoveryRaceTask(void *arg) {
  auto *job = static_cast<DescriptorDiscoveryRaceJob *>(arg);
  while (job->go && !job->go->load(std::memory_order_acquire)) {
    taskYIELD();
  }
  job->entered.store(true, std::memory_order_release);
  size_t count = 0;
  if (job->aggregate) {
    auto results = job->chr.getDescriptors();
    count = results.size();
    if (!results.empty()) {
      job->result = results.front();
    }
  } else {
    job->result = job->chr.getDescriptor(job->uuid);
    count = job->result ? 1 : 0;
  }
  job->resultCount.store(count, std::memory_order_relaxed);
  job->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void bleStreamShutdownRaceEndTask(void *arg) {
  auto *job = static_cast<BLEStreamShutdownRaceJob *>(arg);
  job->stream->end();
  job->streamEndDone.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void bleStreamShutdownRaceHostTask(void *arg) {
  auto *job = static_cast<BLEStreamShutdownRaceJob *>(arg);
  BLE.end(false);
  job->hostEndDone.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void scanShutdownTask(void *arg) {
  auto *job = static_cast<ScanShutdownJob *>(arg);
  job->started.store(true, std::memory_order_release);
  (void)BLE.getScan().startBlocking(0);
  job->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static void scanHostShutdownTask(void *arg) {
  auto *job = static_cast<ScanHostShutdownJob *>(arg);
  BLE.end(false);
  job->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

#if BLE_L2CAP_SUPPORTED
static uint8_t case28RacePayload[4096];
static uint8_t l2capShutdownPayload[8192];
static uint8_t l2capFullMtuPayload[2][512];
static const uint16_t L2CAP_FULL_MTU = 512;
static const uint16_t L2CAP_FULL_PSM = 0x0084;
static const int L2CAP_FULL_SDUS = 8;

static void l2capRaceWriteTask(void *arg) {
  auto *job = static_cast<L2CAPRaceJob *>(arg);
  job->started = true;
  job->status = job->channel.write(job->data, job->len);
  job->done = true;
  vTaskDelete(nullptr);
}

static void l2capRaceMtuTask(void *arg) {
  auto *job = static_cast<L2CAPRaceJob *>(arg);
  job->started = true;
  job->mtu = job->channel.getMTU();
  job->done = true;
  vTaskDelete(nullptr);
}

static void l2capRaceDisconnectTask(void *arg) {
  auto *job = static_cast<L2CAPRaceJob *>(arg);
  job->started = true;
  job->status = job->channel.disconnect();
  job->done = true;
  vTaskDelete(nullptr);
}

static void l2capFullMtuWriteTask(void *arg) {
  auto *job = static_cast<L2CAPFullMtuJob *>(arg);
  uint8_t *buf = l2capFullMtuPayload[job->index];
  for (int seq = 0; seq < L2CAP_FULL_SDUS; seq++) {
    buf[0] = job->index;
    buf[1] = (uint8_t)seq;
    for (int i = 2; i < (int)L2CAP_FULL_MTU; i++) {
      buf[i] = (uint8_t)(job->index * 31u + seq + i);
    }
    BTStatus status = job->channel.write(buf, L2CAP_FULL_MTU);
    job->sent = job->sent + 1;
    if (status) {
      job->writeOk = job->writeOk + 1;
    }
  }
  job->done = true;
  vTaskDelete(nullptr);
}

static bool l2capRaceStatusClean(BTStatus status) {
  return status == BTStatus::OK || status == BTStatus::Busy || status == BTStatus::NotConnected || status == BTStatus::InvalidState;
}
#endif

// Scan onComplete runs on BTC / the NimBLE host task. BLE.end() from that
// callback must reject a same-callback begin() with InvalidState, then recover.
static bool lifecycleDeferredEndCycle(const String &rebeginName, bool injectWorkerFail) {
  std::atomic<bool> completed{false};
  std::atomic<int> during{static_cast<int>(BTStatus::Fail)};
  BLEScan scan = BLE.getScan();
  scan.resetCallbacks();
  scan.onComplete([&](BLEScan::Results &) {
    scan.resetCallbacks();
    if (injectWorkerFail) {
      BLEHooks.lifecycle.endWorkerStartFailures.store(1);
    }
    BLE.end(false);
    during.store(static_cast<int>(BLE.begin(rebeginName + "_during")), std::memory_order_relaxed);
    completed.store(true, std::memory_order_release);
  });
  BTStatus started = scan.start(200);
  unsigned long deadline = millis() + 5000;
  while (started && !completed.load(std::memory_order_acquire) && millis() < deadline) {
    delay(1);
  }
  int beginDuring = during.load(std::memory_order_relaxed);
  scan.resetCallbacks();
  BLE.end(false);
  BTStatus recovered = BTStatus::Fail;
  unsigned long rebeginDeadline = millis() + 8000;
  while (millis() < rebeginDeadline) {
    recovered = BLE.begin(rebeginName);
    if (recovered) {
      break;
    }
    delay(20);
  }
  return started && completed.load(std::memory_order_acquire) && beginDuring == static_cast<int>(BTStatus::InvalidState) && recovered;
}

// ========================= Case 1: Basic Lifecycle =========================

bool runBasicLifecycle() {
  // Stack init has previously overrun a heap block and smashed the tail canary,
  // which only surfaced as a corruption panic much later, in unrelated code.
  // Walk every heap region on both sides of the first begin() to catch it here.
  bool heapCleanBefore = heap_caps_check_integrity_all(true);
  BTStatus status = BLE.begin(targetName + "_client");
  bool heapCleanAfter = heap_caps_check_integrity_all(true);
  Serial.printf("[CLIENT] basic_lifecycle heapIntegrity before=%d after=%d\n", (int)heapCleanBefore, (int)heapCleanAfter);
  if (!status) {
    Serial.printf("[CLIENT] Init FAILED: %s\n", status.toString());
    return false;
  }
  Serial.printf("[CLIENT] Stack: %s\n", BLE.getStackName());
  Serial.println("[CLIENT] Init OK");
  Serial.printf("[CLIENT] Device name: %s\n", BLE.getDeviceName().c_str());
  Serial.printf("[CLIENT] Address: %s\n", BLE.getAddress().toString().c_str());

  // Exercise end()/begin() before any scan, client, security, or L2CAP role
  // installs its lazy hooks, then prove roles can be installed in the new
  // session.
  BLE.end(false);
  status = BLE.begin(targetName + "_client_bare_reinit");
  if (!status) {
    Serial.printf("[CLIENT] Bare reinit FAILED: %s\n", status.toString());
    return false;
  }
  Serial.println("[CLIENT] Bare lifecycle OK");

  bool deferredDuring = lifecycleDeferredEndCycle(targetName + "_client_deferred", false);
  bool deferredFailSpawn = lifecycleDeferredEndCycle(targetName + "_client_deferred_fail", true);
  BLE.end(false);
  BLE.end(true);
  BTStatus afterIdleTrue = BLE.begin(targetName + "_client_idle_true");
  BLE.end(false);
  BTStatus afterIdleTrueEnd = BLE.begin(targetName + "_client_idle_true_end");
  Serial.printf(
    "[CLIENT] basic_lifecycle deferredEnd during=%d failSpawn=%d idleTrue=%d afterIdle=%d heap=%d\n", (int)deferredDuring, (int)deferredFailSpawn,
    (int)(bool)afterIdleTrue, (int)(bool)afterIdleTrueEnd, (int)heap_caps_check_integrity_all(true)
  );
  if (!deferredDuring || !deferredFailSpawn || !afterIdleTrue || !afterIdleTrueEnd) {
    return false;
  }

  // An unlimited blocking scan must be released by BLE.end(). Wait for the
  // public scan state rather than a delay so shutdown overlaps a known active
  // native session on both backends.
  static ScanShutdownJob scanShutdown;
  bool scanTaskStarted = xTaskCreate(scanShutdownTask, "scan-shutdown", 4096, &scanShutdown, 1, nullptr) == pdPASS;
  BLEScan shutdownScan = BLE.getScan();
  unsigned long scanStartDeadline = millis() + 5000;
  while (scanTaskStarted && !shutdownScan.isScanning() && millis() < scanStartDeadline) {
    delay(1);
  }
  bool scanWasActive = shutdownScan.isScanning();
  bool bluedroidScan = strcmp(BLE.getStackName(), "Bluedroid") == 0;
  bool injectCancelFailure = true;
  BLEHooks.scan.cancelFailures.store(1);
  bool shutdownAdmissionClean = true;
  if (bluedroidScan) {
    static ScanHostShutdownJob hostShutdown;
    hostShutdown.done.store(false, std::memory_order_relaxed);
    BLEHooks.scan.bluedroidShutdownEntered.store(false, std::memory_order_relaxed);
    BLEHooks.scan.holdBluedroidShutdown.store(true, std::memory_order_relaxed);
    bool hostTaskStarted = xTaskCreate(scanHostShutdownTask, "scan-host-end", 4096, &hostShutdown, 1, nullptr) == pdPASS;
    unsigned long gateDeadline = millis() + 5000;
    while (hostTaskStarted && !BLEHooks.scan.bluedroidShutdownEntered.load(std::memory_order_acquire) && millis() < gateDeadline) {
      delay(1);
    }
    bool gateClosed = BLEHooks.scan.bluedroidShutdownEntered.load(std::memory_order_acquire);
    BTStatus duringShutdown = gateClosed ? shutdownScan.start(100) : BTStatus::Fail;
    BTStatus stopDuringShutdown = gateClosed ? shutdownScan.stop() : BTStatus::Fail;
    BLEHooks.scan.holdBluedroidShutdown.store(false, std::memory_order_release);
    while (hostTaskStarted && !hostShutdown.done.load(std::memory_order_acquire)) {
      delay(1);
    }
    if (!hostTaskStarted) {
      BLE.end(false);
    }
    BTStatus afterShutdown = shutdownScan.start(100);
    BTStatus stopAfterShutdown = shutdownScan.stop();
    shutdownAdmissionClean = hostTaskStarted && gateClosed && duringShutdown == BTStatus::InvalidState && stopDuringShutdown == BTStatus::OK
                             && afterShutdown == BTStatus::InvalidState && stopAfterShutdown == BTStatus::OK;
  } else {
    BLE.end(false);
    shutdownAdmissionClean = shutdownScan.start(100) == BTStatus::InvalidState && shutdownScan.stop() == BTStatus::OK;
  }
  unsigned long scanEndDeadline = millis() + 5000;
  while (scanTaskStarted && !scanShutdown.done.load() && millis() < scanEndDeadline) {
    delay(1);
  }
  bool scanReleased = scanShutdown.done.load();
  bool cancelFallbackClean = !injectCancelFailure || BLEHooks.scan.cancelFailures.load() == 0;
  Serial.printf(
    "[CLIENT] Blocking scan shutdown task=%d active=%d released=%d cancelFallback=%d admission=%d heap=%d\n", (int)scanTaskStarted, (int)scanWasActive,
    (int)scanReleased, (int)cancelFallbackClean, (int)shutdownAdmissionClean, (int)heap_caps_check_integrity_all(true)
  );
  if (!scanTaskStarted || !scanWasActive || !scanReleased || !cancelFallbackClean || !shutdownAdmissionClean) {
    return false;
  }
  status = BLE.begin(targetName + "_client_scan_reinit");
  if (!status) {
    Serial.printf("[CLIENT] Scan reinit FAILED: %s\n", status.toString());
    return false;
  }

  // NVS outlives reflashing, so bonds from an earlier run would otherwise leak
  // into the pairing cases and make them depend on whatever state the boards
  // were left in. Wipe once here, at boot, before any case pairs.
  {
    BLESecurity sec = BLE.getSecurity();
    size_t stale = sec.getBondedDevices().size();
    (void)sec.deleteAllBonds();
    Serial.printf("[CLIENT] Boot bond wipe: stale=%u bonds=%u\n", (unsigned)stale, (unsigned)sec.getBondedDevices().size());
  }

  BLE.end(false);
  Serial.println("[CLIENT] Deinit OK");
  delay(1000);

  status = BLE.begin(targetName + "_client_reinit");
  if (!status) {
    Serial.printf("[CLIENT] Reinit FAILED: %s\n", status.toString());
    return false;
  }
  Serial.println("[CLIENT] Reinit OK");

  BLE.end(false);
  Serial.println("[CLIENT] Final deinit OK");
  return true;
}

// ============= Case 2: BLE5 Extended Scan + Periodic Sync =================

#if BLE5_SUPPORTED
bool runBle5ExtPeriodicScan() {
  BTStatus status = BLE.begin("BLE_CLT_Ext");
  if (!status) {
    return false;
  }

  volatile bool found = false;
  volatile bool synced = false;
  volatile bool dataReceived = false;

  BLEScan scan = BLE.getScan();

  scan.onResult([&](BLEAdvertisedDevice dev) {
    if (!found && dev.getName() == targetName) {
      Serial.println("[CLIENT] Found target via ext scan!");
      targetAddr = dev.getAddress();
      found = true;
      scan.createPeriodicSync(targetAddr, dev.getAdvSID());
    }
  });

  scan.onPeriodicSync([&](uint16_t handle, uint8_t sid, const BTAddress &addr, BLEPhy phy, uint16_t interval) {
    Serial.println("[CLIENT] Synced to periodic adv!");
    synced = true;
  });

  scan.onPeriodicReport([&](uint16_t syncHandle, int8_t rssi, int8_t txPower, const uint8_t *data, size_t len) {
    if (!dataReceived) {
      Serial.println("[CLIENT] Periodic data received");
      dataReceived = true;
      BLE.getScan().stop();
    }
  });

  Serial.println("[CLIENT] BLE5 init OK");
  Serial.println("[CLIENT] Scanning for periodic adv...");
  scan.startExtended(15000);

  // startExtended() is non-blocking (like start(). Only startBlocking() waits),
  // so spin here while the background ext-scan + periodic-sync/report callbacks
  // fire. Bail out early once periodic data has arrived. Up to ~15 s, which
  // overlaps the server's 20 s BLE5 adv window.
  for (int i = 0; i < 150 && !dataReceived; i++) {
    delay(100);
  }

  if (found) {
    Serial.println("[CLIENT] Extended scan found target");
  }
  if (synced) {
    Serial.println("[CLIENT] Periodic sync confirmed");
  }
  if (dataReceived) {
    Serial.println("[CLIENT] Periodic test complete");
  }

  // No explicit periodic-sync teardown here: BLE.end() terminates any syncs the
  // library is tracking while the host is still enabled (see
  // BLEScan::terminateAllPeriodicSyncs). Leaving one active must NOT produce the
  // "failed to terminate periodic sync ... rc=30" (BLE_HS_EDISABLED) log.
  scan.stop();
  BLE.end(false);
  Serial.println("[CLIENT] BLE5 scan done");
  return true;
}
#endif

// ======================== Case 3+: GATT Client =============================

bool scanForServer() {
  bool found = false;
  BLEScan scan = BLE.getScan();
  scan.onResult([&](BLEAdvertisedDevice dev) {
    if (!found && dev.haveName() && dev.getName().length() > 0) {
      Serial.printf("[CLIENT] Scan saw name=%s\n", dev.getName().c_str());
    }
    if (!found && dev.getName() == targetName) {
      // DESIGN ordering: results are cached before onResult runs, so the
      // device must already be visible through getResults() here.
      for (const auto &cached : scan.getResults()) {
        if (cached.getAddress() == dev.getAddress()) {
          scanCacheInCallbackOk = true;
          break;
        }
      }
      Serial.println("[CLIENT] Found target server!");
      targetAddr = dev.getAddress();
      found = true;
      BLE.getScan().stop();
    }
  });

  for (int attempt = 1; attempt <= 5 && !found; attempt++) {
    Serial.printf("[CLIENT] Scanning (attempt %d)...\n", attempt);
    (void)scan.startBlocking(5000);
    if (!found) {
      delay(200);
    }
  }
  scan.resetCallbacks();
  return found;
}

// ---------------------------------------------------------------------------
// Selector hooks and per-case prerequisites
// ---------------------------------------------------------------------------

void onName(const char *name) {
  targetName = name;
  Serial.printf("[CLIENT] Target: %s\n", targetName.c_str());
}

// Registers the security callbacks that gatt_setup_connect used to install once for every
// later case. Cases that change security settings override what they need.
static void configureClientSecurity() {
  BLESecurity sec = BLE.getSecurity();
  sec.setIOCapability(BLEIOCapability::DisplayYesNo);
  sec.setAuthenticationMode(true, true, true);
  sec.onPassKeyDisplay([](const BLEConnInfo &conn, uint32_t passkey) {
    Serial.printf("[CLIENT] Passkey: %06lu\n", (unsigned long)passkey);
  });
  sec.onConfirmPassKey([](const BLEConnInfo &conn, uint32_t passkey) -> bool {
    Serial.printf("[CLIENT] Passkey: %06lu\n", (unsigned long)passkey);
    // Case 31 arms a numeric-comparison reject, every other case confirms.
    return !clientRejectPairing;
  });
  // Passkey-entry (passkey_entry): as the KeyboardOnly central, supply the same fixed
  // passkey the DisplayOnly peripheral shows. Harmless in other cases (only
  // invoked when the negotiated method is Passkey Entry).
  sec.onPassKeyRequest([](const BLEConnInfo &conn) -> uint32_t {
    Serial.printf("[CLIENT] PassKeyRequest -> %06lu\n", (unsigned long)PASSKEY_ENTRY_STATIC);
    return PASSKEY_ENTRY_STATIC;
  });
  sec.onAuthenticationComplete([](const BLEConnInfo &conn, bool success) {
    Serial.printf("[CLIENT] Authentication complete success=%d\n", (int)success);
    clientAuthCompleteFired = true;
    clientLastAuthSuccess = success;
  });
}

// Clears every flag and counter shared between cases, so a case that runs after
// another one in the same boot sees its initial state.
static void resetCaseState() {
  clientMtuChanged = false;
  clientMtuLast = 0;
  clientConnParamsUpdated = false;
  clientConnectFired = false;
  clientMtuAfterConnect = false;
  scanCacheInCallbackOk = false;
  clientDisconnectTornDown = false;
  clientIdentityCount = 0;
  clientConnParamsReqInterval = 0;
  clientConnParamsReqLatency = 0;
  clientConnParamsReqTimeout = 0;
  clientRejectConnParams = false;
  clientConnParamsReqFired = false;
  clientRejectPairing = false;
  clientAuthCompleteFired = false;
  clientLastAuthSuccess = false;
  clientOrderN = 0;
  client = BLEClient();
  svc = BLERemoteService();
  rwChr = BLERemoteCharacteristic();
  val = String();
  status = BTStatus::OK;
  targetAddr = BTAddress();
}

// Calls BLE.end(false) and waits until the deferred teardown finished, so the
// following BLE.begin() does not fail with InvalidState.
// Waits until a BLE.end() that already ran finished its deferred teardown.
static void waitBleEnded() {
  unsigned long deadline = millis() + 10000;
  while ((BLE.isInitialized() || BLE.isEnding()) && millis() < deadline) {
    delay(20);
  }
}

static void endBleAndWait() {
  BLE.end(false);
  waitBleEnded();
}

// Drops bonded peers from the Filter Accept List. The library has no clear call,
// and bond_and_whitelist removes what it adds unless it fails in between.
static void clearAcceptList() {
  for (const auto &bond : BLE.getSecurity().getBondedDevices()) {
    if (BLE.isOnWhiteList(bond)) {
      (void)BLE.whiteListRemove(bond);
    }
  }
  BTAddress fake("AA:BB:CC:DD:EE:FF");
  if (BLE.isOnWhiteList(fake)) {
    (void)BLE.whiteListRemove(fake);
  }
  if (targetAddr && BLE.isOnWhiteList(targetAddr)) {
    (void)BLE.whiteListRemove(targetAddr);
  }
}

// Restores every validation fault-injection hook to its default, so a case that
// fails midway cannot leave a hold or injected failure armed for the next case.
static void resetValidationHooks() {
  BLEHooks.lifecycle.endWorkerStartFailures.store(0, std::memory_order_relaxed);
  BLEHooks.lifecycle.preEndAbortFailures.store(0, std::memory_order_relaxed);
  BLEHooks.lifecycle.holdDeferredEndWorker.store(false, std::memory_order_release);
  BLEHooks.lifecycle.deferredWorkerEntered.store(false, std::memory_order_relaxed);
  BLEHooks.lifecycle.deferredWorkerExited.store(false, std::memory_order_relaxed);
  BLEHooks.lifecycle.holdPreEnd.store(false, std::memory_order_release);
  BLEHooks.lifecycle.preEndEntered.store(false, std::memory_order_relaxed);
  BLEHooks.lifecycle.holdEndWaiter.store(false, std::memory_order_release);
  BLEHooks.lifecycle.endWaiterEntered.store(false, std::memory_order_relaxed);
  BLEHooks.lifecycle.injectNestedEndReleaseMemory.store(false, std::memory_order_relaxed);
  BLEHooks.stream.workerStartFailures.store(0, std::memory_order_relaxed);
  BLEHooks.stream.teardownFailures.store(0, std::memory_order_relaxed);
  BLEHooks.stream.startFailures.store(0, std::memory_order_relaxed);
  BLEHooks.stream.removeFailures.store(0, std::memory_order_relaxed);
  BLEHooks.stream.disconnectRaces.store(0, std::memory_order_relaxed);
  BLEHooks.stream.holdFinalRoleRelease.store(false, std::memory_order_release);
  BLEHooks.stream.finalRoleReleaseReached.store(false, std::memory_order_relaxed);
  BLEHooks.stream.hostShutdownEntered.store(false, std::memory_order_relaxed);
  BLEHooks.stream.holdWriteChunks.store(false, std::memory_order_release);
  BLEHooks.stream.writeChunksEntered.store(false, std::memory_order_relaxed);
  BLEHooks.stream.writeSawClearedHandle.store(false, std::memory_order_relaxed);
  BLEHooks.gatt.holdNotifyCompletions.store(false, std::memory_order_release);
  BLEHooks.gatt.forceTerminalClose.store(false, std::memory_order_relaxed);
  BLEHooks.gatt.holdTerminalWorker.store(false, std::memory_order_release);
  BLEHooks.gatt.terminalWorkerEntered.store(false, std::memory_order_relaxed);
  BLEHooks.gatt.terminalShutdownEntered.store(false, std::memory_order_relaxed);
  BLEHooks.gatt.terminalWorkerStartFailures.store(0, std::memory_order_relaxed);
  BLEHooks.gatt.holdNotifySubmit.store(false, std::memory_order_release);
  BLEHooks.gatt.notifySubmitEntered.store(false, std::memory_order_relaxed);
  BLEHooks.gatt.injectRebuildFails.store(0, std::memory_order_relaxed);
  BLEHooks.scan.forcePreemptedStop.store(false, std::memory_order_relaxed);
  BLEHooks.scan.bluedroidShutdownEntered.store(false, std::memory_order_relaxed);
  BLEHooks.scan.holdBluedroidShutdown.store(false, std::memory_order_release);
  BLEHooks.scan.cancelFailures.store(0, std::memory_order_relaxed);
  BLEHooks.adv.forcePreemptedComplete.store(false, std::memory_order_relaxed);
  BLEHooks.adv.nativeStopKeepingFlag.store(false, std::memory_order_relaxed);
  BLEHooks.adv.holdPreemptResume.store(false, std::memory_order_release);
  BLEHooks.adv.preemptResumeEntered.store(false, std::memory_order_relaxed);
  BLEHooks.adv.resumeDurationMs.store(0, std::memory_order_relaxed);
  BLEHooks.adv.injectStaleExtStopComplete.store(false, std::memory_order_relaxed);
  BLEHooks.adv.injectStaleLegacyStopComplete.store(false, std::memory_order_relaxed);
  BLEHooks.adv.injectStalePeriodicStopComplete.store(false, std::memory_order_relaxed);
  BLEHooks.adv.advertisingAfterStaleStop.store(false, std::memory_order_relaxed);
  BLEHooks.adv.periodicRunningAfterStaleStop.store(false, std::memory_order_relaxed);
  BLEHooks.adv.holdReAdvStart.store(false, std::memory_order_release);
  BLEHooks.adv.reAdvStartEntered.store(false, std::memory_order_relaxed);
  BLEHooks.adv.holdReAdvBeforeMutex.store(false, std::memory_order_release);
  BLEHooks.adv.reAdvBeforeMutexEntered.store(false, std::memory_order_relaxed);
  BLEHooks.adv.injectPreemptedComplete.store(false, std::memory_order_relaxed);
  BLEHooks.adv.injectNativeStopFail.store(false, std::memory_order_relaxed);
  BLEHooks.adv.injectExtStopFail.store(false, std::memory_order_relaxed);
  BLEHooks.client.holdNimbleRefReset.store(false, std::memory_order_release);
  BLEHooks.client.nimbleRefHoldEntered.store(false, std::memory_order_relaxed);
  BLEHooks.client.nimbleRefAssigned.store(false, std::memory_order_relaxed);
  BLEHooks.client.nimbleRefEmptyOnConnect.store(false, std::memory_order_relaxed);
  BLEHooks.client.resetWhileConnected.store(false, std::memory_order_relaxed);
  BLEHooks.client.injectPeerMtuBeforeConnect.store(false, std::memory_order_release);
  BLEHooks.client.injectMtuSendFailure.store(false, std::memory_order_release);
  BLEHooks.client.disconnectTerminateFailures.store(0, std::memory_order_release);
  BLEHooks.client.holdDisconnectFailSlotRelease.store(false, std::memory_order_release);
  BLEHooks.client.disconnectFailHoldEntered.store(false, std::memory_order_relaxed);
  BLEHooks.security.advertiseOob.store(false, std::memory_order_relaxed);
  BLEHooks.security.bondNumQueryFailures.store(0, std::memory_order_relaxed);
  BLEHooks.security.bondListQueryFailures.store(0, std::memory_order_relaxed);
  BLEHooks.security.injectRpaKeyBeforeDisconnect.store(false, std::memory_order_relaxed);
  BLEHooks.security.injectUnmatchedAuthCmplOnDisconnect.store(false, std::memory_order_relaxed);
  BLEHooks.security.injectUnmatchedKeyOnDisconnect.store(false, std::memory_order_relaxed);
  BLEHooks.remote.writeTimeoutMs.store(0, std::memory_order_relaxed);
  BLEHooks.remote.holdWriteCommandCompletion.store(false, std::memory_order_relaxed);
  BLEHooks.remote.releaseWriteCommandCompletion.store(false, std::memory_order_relaxed);
  BLEHooks.remote.holdWriteResponseRetirement.store(false, std::memory_order_relaxed);
  BLEHooks.remote.writeCommandSubmitFailures.store(0, std::memory_order_relaxed);
  BLEHooks.remote.writeCommandCompletionFailures.store(0, std::memory_order_relaxed);
  BLEHooks.remote.injectCccdWriteFail.store(false, std::memory_order_relaxed);
  BLEHooks.l2cap.writeTimeoutMs.store(0, std::memory_order_release);
}

// Tears down any live BLE state and clears bonds without starting BLE.begin(),
// so basic_lifecycle runs on a cold or freshly torn-down stack.
TestSelectorStatus onReset() {
  resetCaseState();
  // Drop any host line left over from the previous case.
  dropPendingHostLines();
  resetCaseState();
  // BLE.end(true) in memory_release cannot be undone without a reboot.
  if (memoryReleased) {
    return TEST_SELECTOR_FAIL;
  }
  resetValidationHooks();
  if (BLE.isInitialized()) {
    clearAcceptList();
    (void)BLE.getSecurity().deleteAllBonds();
  }
  if (BLE.isInitialized() || BLE.isEnding()) {
    endBleAndWait();
  }
  return TEST_SELECTOR_PASS;
}

// Brings up the baseline BLE stack for non-lifecycle cases and wipes any NVS
// bonds restored on a fresh boot.
static bool ensureBleBaseline() {
  if (!BLE.begin("BLE_CLT")) {
    return false;
  }
  clearAcceptList();
  (void)BLE.getSecurity().deleteAllBonds();
  (void)BLE.setOwnAddressType(BTAddress::Public);
  BLE.setMTU(512);
  BLE.getSecurity().resetCallbacks();
  configureClientSecurity();
  return true;
}

template <TestSelectorStatus (*Fn)(const char *)>
static TestSelectorStatus withBleBaseline(const char *args) {
  if (!ensureBleBaseline()) {
    return TEST_SELECTOR_FAIL;
  }
  return Fn(args);
}

// Brings up the client stack the way gatt_setup_connect did, without printing gatt_setup_connect lines.
static bool ensureClientStack() {
  if (!BLE.isInitialized()) {
    if (!BLE.begin("BLE_CLT")) {
      return false;
    }
  }
  BLE.setMTU(512);
  configureClientSecurity();
  return true;
}

// Case 3 bring-up plus a scan for the server, so targetAddr is known.
static bool findGattServer() {
  if (!ensureClientStack()) {
    return false;
  }
  return scanForServer();
}

// Connects the shared client to the server and discovers the GATT service, the
// state cases 4 to 9 used to inherit from gatt_setup_connect.
static bool connectGattClient(bool discoverRw) {
  if (!findGattServer()) {
    return false;
  }
  client = BLE.createClient();
  installClientCallbacks(client);
  status = client.connect(targetAddr);
  if (!status) {
    return false;
  }
  svc = client.getService(serviceUUID);
  if (!svc) {
    return false;
  }
  if (discoverRw) {
    rwChr = svc.getCharacteristic(rwCharUUID);
    if (!rwChr) {
      return false;
    }
  }
  return true;
}

// Pairs and bonds with the server the way security did, by reading the secure
// characteristic on a fresh link. Cases 22 and 30 used to rely on that bond.
static bool establishBondClient() {
  if (!findGattServer()) {
    return false;
  }
  BLESecurity sec = BLE.getSecurity();
  (void)sec.deleteAllBonds();
  BLEClient bc = BLE.createClient();
  installClientCallbacks(bc);
  if (!bc.connect(targetAddr)) {
    return false;
  }
  BLERemoteService bs = bc.getService(serviceUUID);
  if (bs) {
    BLERemoteCharacteristic secureChr = bs.getCharacteristic(secureCharUUID);
    if (secureChr) {
      (void)secureChr.readValue();
    }
  }
  unsigned long deadline = millis() + 15000;
  while (!bc.getConnInfo().isBonded() && millis() < deadline) {
    delay(50);
  }
  bool bonded = bc.getConnInfo().isBonded();
  (void)bc.disconnect();
  delay(500);
  return bonded;
}

// Every case ends here. It waits for the host CASE_DONE teardown token, which
// the host sends to both DUTs after the test body, so RESULT is printed only
// after every expected log line. A missing CASE_DONE turns a PASS into a FAIL.
// doneSeen is true when the case already consumed CASE_DONE in its own wait.
static TestSelectorStatus finishCase(TestSelectorStatus result, bool doneSeen = false) {
  if (!doneSeen && !testSelectorWaitDone(120000) && result == TEST_SELECTOR_PASS) {
    return TEST_SELECTOR_FAIL;
  }
  return result;
}

static void printBootReady() {
  uint8_t mac[6] = {0};
  char addrStr[18];
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(addrStr, sizeof(addrStr), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
#if BLE_NIMBLE
  const char *stack = "nimble";
#else
  const char *stack = "bluedroid";
#endif
  char caps[64];
  snprintf(
    caps, sizeof(caps), "ble5=%d l2cap=%d",
#if BLE5_SUPPORTED
    1,
#else
    0,
#endif
#if BLE_L2CAP_SUPPORTED
    1
#else
    0
#endif
  );
  testSelectorPrintReady("ble_client", CONFIG_IDF_TARGET, stack, addrStr, caps);
}

static TestSelectorStatus caseBasicLifecycle(const char *args) {
  (void)args;
  // Case 1: basic_lifecycle
  Serial.printf("[CLIENT] basic_lifecycle coldStart=%d\n", (int)!BLE.isInitialized());
  if (!runBasicLifecycle()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }

  // ===== Case 2: BLE5 ext adv + periodic =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBle5ExtPeriodicAdv(const char *args) {
  (void)args;
  // Case 2: ble5_ext_periodic_adv
  {
    bool ble5_ok = false;
#if BLE5_SUPPORTED
    ble5_ok = runBle5ExtPeriodicScan();
#endif
    if (!ble5_ok) {
      Serial.println("[CLIENT] BLE5 not supported, skipping");
    }
  }

  // ===== Case 3: Init for GATT tests =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseGattSetupConnect(const char *args) {
  (void)args;
  // Case 3: gatt_setup_connect

  size_t heapBefore = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[CLIENT] Heap before init: %u\n", (unsigned)heapBefore);

  status = BLE.begin("BLE_CLT");
  if (!status) {
    Serial.printf("[CLIENT] GATT init FAILED: %s\n", status.toString());
    return finishCase(TEST_SELECTOR_FAIL);
  }
  Serial.println("[CLIENT] GATT init OK");
  BLE.setMTU(512);

  size_t heapAfterInit = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[CLIENT] Heap after init: %u\n", (unsigned)heapAfterInit);

  BLESecurity sec = BLE.getSecurity();
  sec.setIOCapability(BLEIOCapability::DisplayYesNo);
  sec.setAuthenticationMode(true, true, true);
  sec.onPassKeyDisplay([](const BLEConnInfo &conn, uint32_t passkey) {
    Serial.printf("[CLIENT] Passkey: %06lu\n", (unsigned long)passkey);
  });
  sec.onConfirmPassKey([](const BLEConnInfo &conn, uint32_t passkey) -> bool {
    Serial.printf("[CLIENT] Passkey: %06lu\n", (unsigned long)passkey);
    // Case 31 arms a numeric-comparison reject. Every other case confirms.
    return !clientRejectPairing;
  });
  // Passkey-entry (passkey_entry): as the KeyboardOnly central, supply the same fixed
  // passkey the DisplayOnly peripheral shows. Harmless in other cases (only
  // invoked when the negotiated method is Passkey Entry).
  sec.onPassKeyRequest([](const BLEConnInfo &conn) -> uint32_t {
    Serial.printf("[CLIENT] PassKeyRequest -> %06lu\n", (unsigned long)PASSKEY_ENTRY_STATIC);
    return PASSKEY_ENTRY_STATIC;
  });
  sec.onAuthenticationComplete([](const BLEConnInfo &conn, bool success) {
    Serial.printf("[CLIENT] Authentication complete success=%d\n", (int)success);
    clientAuthCompleteFired = true;
    clientLastAuthSuccess = success;
  });


  if (!scanForServer()) {
    Serial.println("[CLIENT] Server not found");
    return finishCase(TEST_SELECTOR_FAIL);
  }

  uint32_t connectStart = millis();
  client = BLE.createClient();
  installClientCallbacks(client);
  status = client.connect(targetAddr);
  uint32_t connectTime = millis() - connectStart;
  if (!status) {
    Serial.printf("[CLIENT] Connect FAILED: %s\n", status.toString());
    return finishCase(TEST_SELECTOR_FAIL);
  }
  Serial.println("[CLIENT] Connected");
  Serial.printf("[CLIENT] ScanCacheInCallback ok=%d\n", (int)scanCacheInCallbackOk);
  Serial.printf("[CLIENT] ConnectCallbackBeforeReturn ok=%d\n", (int)clientConnectFired);
  Serial.printf("[CLIENT] Connect time: %lu ms\n", (unsigned long)connectTime);

  uint16_t mtu = client.getMTU();
  Serial.printf("[CLIENT] Negotiated MTU: %u\n", mtu);

  size_t heapAfterConnect = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[CLIENT] Heap after connect: %u\n", (unsigned)heapAfterConnect);

  svc = client.getService(serviceUUID);
  if (!svc) {
    Serial.println("[CLIENT] Service not found");
    return finishCase(TEST_SELECTOR_FAIL);
  }
  Serial.println("[CLIENT] Found service");

  // ===== Case 4: GATT read/write =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseGattReadWrite(const char *args) {
  (void)args;
  // Case 4: gatt_read_write
  // Standalone, rebuild the gatt_setup_connect link and service discovery first.
  if (!connectGattClient(false)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }

  rwChr = svc.getCharacteristic(rwCharUUID);
  if (!rwChr) {
    Serial.println("[CLIENT] RW characteristic not found");
    return finishCase(TEST_SELECTOR_FAIL);
  }
  Serial.println("[CLIENT] Found characteristic");

  uint64_t readStart = esp_timer_get_time();
  val = rwChr.readValue();
  uint64_t readEnd = esp_timer_get_time();
  Serial.printf("[CLIENT] Read value: %s\n", val.c_str());
  Serial.printf("[CLIENT] Read latency: %lu us\n", (unsigned long)(readEnd - readStart));

  status = rwChr.writeValue("Hello from client!");
  if (status) {
    Serial.println("[CLIENT] Write OK");
  } else {
    Serial.printf("[CLIENT] Write FAILED: %s\n", status.toString());
  }

  val = rwChr.readValue();
  Serial.printf("[CLIENT] Read-back: %s\n", val.c_str());

  {
    BLERemoteCharacteristic dynamicChr = svc.getCharacteristic(dynamicReadCharUUID);
    if (!dynamicChr) {
      Serial.println("[CLIENT] Dynamic read char not found");
    } else {
      for (int i = 1; i <= 2; i++) {
        Serial.printf("[CLIENT] Dynamic read %d: %s\n", i, dynamicChr.readValue().c_str());
      }
      const BLERemoteCharacteristic &constChr = dynamicChr;
      size_t rawLen = 0;
      const uint8_t *raw = constChr.readRawData(&rawLen);
      Serial.printf("[CLIENT] Dynamic cached: %.*s\n", (int)rawLen, raw ? (const char *)raw : "");
    }

    BLERemoteCharacteristic longChr = svc.getCharacteristic(longReadCharUUID);
    if (!longChr) {
      Serial.println("[CLIENT] Long read char not found");
    } else {
      for (int i = 1; i <= 2; i++) {
        reportLongRead("Long read", i, longChr.readValue());
      }
      String boundaryVal = longChr.readValue();
      uint16_t expectedBoundaryLen = client.getMTU() > 1 ? (client.getMTU() - 1) : 512;
      Serial.printf(
        "[CLIENT] Long read boundary: len=%u expected=%u gen=%c uniform=%d\n", (unsigned)boundaryVal.length(), (unsigned)expectedBoundaryLen,
        boundaryVal.length() ? boundaryVal[0] : '?', (int)valueIsUniform(boundaryVal)
      );
    }

    // The server rewrites this value continuously during Case 4.
    BLERemoteCharacteristic snapshotChr = svc.getCharacteristic(snapshotCharUUID);
    if (!snapshotChr) {
      Serial.println("[CLIENT] Snapshot char not found");
    } else {
      for (int i = 1; i <= 10; i++) {
        reportLongRead("Snapshot read", i, snapshotChr.readValue());
      }
    }

    BLERemoteCharacteristic constLookupChr = svc.getCharacteristic(constLookupCharUUID);
    if (!constLookupChr) {
      Serial.println("[CLIENT] Const lookup char not found");
    } else {
      Serial.printf("[CLIENT] Const lookup read: %s\n", constLookupChr.readValue().c_str());

      // Bluedroid has one read and one write completion slot per client. Run
      // same-client callers together to prove each blocking operation retains
      // its slot through completion instead of replacing another caller's
      // pending handle/synchronizer state.
      static std::atomic<bool> readGo{false};
      static LongReadJob readA;
      static LongReadJob readB;
      readA.chr = rwChr;
      readA.count = 4;
      readA.go = &readGo;
      readB.chr = constLookupChr;
      readB.count = 4;
      readB.go = &readGo;
      bool readCreatedA = xTaskCreate(longReadJobTask, "gatt-read-a", 6144, &readA, 1, nullptr) == pdPASS;
      bool readCreatedB = xTaskCreate(longReadJobTask, "gatt-read-b", 6144, &readB, 1, nullptr) == pdPASS;
      readGo.store(true, std::memory_order_release);
      unsigned long raceWait = millis();
      while (((readCreatedA && !readA.done.load(std::memory_order_acquire)) || (readCreatedB && !readB.done.load(std::memory_order_acquire)))
             && millis() - raceWait < 30000) {
        delay(10);
      }
      bool readsClean = readCreatedA && readCreatedB && readA.done.load(std::memory_order_acquire) && readB.done.load(std::memory_order_acquire);
      for (int i = 0; i < 4 && readsClean; i++) {
        readsClean = readA.values[i] == "Hello from client!" && readB.values[i] == "set_via_const_lookup";
      }

      static std::atomic<bool> writeGo{false};
      static GattWriteJob writeA;
      static GattWriteJob writeB;
      writeA.chr = rwChr;
      writeA.value = "race-a";
      writeA.count = 3;
      writeA.go = &writeGo;
      writeB.chr = rwChr;
      writeB.value = "race-b";
      writeB.count = 3;
      writeB.go = &writeGo;
      bool writeCreatedA = xTaskCreate(gattWriteJobTask, "gatt-write-a", 6144, &writeA, 1, nullptr) == pdPASS;
      bool writeCreatedB = xTaskCreate(gattWriteJobTask, "gatt-write-b", 6144, &writeB, 1, nullptr) == pdPASS;
      writeGo.store(true, std::memory_order_release);
      raceWait = millis();
      while (((writeCreatedA && !writeA.done.load(std::memory_order_acquire)) || (writeCreatedB && !writeB.done.load(std::memory_order_acquire)))
             && millis() - raceWait < 70000) {
        delay(10);
      }
      bool writesClean = writeCreatedA && writeCreatedB && writeA.done.load(std::memory_order_acquire) && writeB.done.load(std::memory_order_acquire)
                         && writeA.failures.load() == 0 && writeB.failures.load() == 0;

      static std::atomic<bool> commandGo{false};
      static GattWriteJob commandA;
      static GattWriteJob commandB;
      commandA.chr = rwChr;
      commandA.value = "cmd-a";
      commandA.count = 3;
      commandA.withResponse = false;
      commandA.go = &commandGo;
      commandB.chr = rwChr;
      commandB.value = "cmd-b";
      commandB.count = 3;
      commandB.withResponse = false;
      commandB.go = &commandGo;
      bool commandCreatedA = xTaskCreate(gattWriteJobTask, "gatt-cmd-a", 6144, &commandA, 1, nullptr) == pdPASS;
      bool commandCreatedB = xTaskCreate(gattWriteJobTask, "gatt-cmd-b", 6144, &commandB, 1, nullptr) == pdPASS;
      commandGo.store(true, std::memory_order_release);
      raceWait = millis();
      while (((commandCreatedA && !commandA.done.load(std::memory_order_acquire)) || (commandCreatedB && !commandB.done.load(std::memory_order_acquire)))
             && millis() - raceWait < 70000) {
        delay(10);
      }
      bool commandsClean = commandCreatedA && commandCreatedB && commandA.done.load(std::memory_order_acquire) && commandB.done.load(std::memory_order_acquire)
                           && commandA.failures.load() == 0 && commandB.failures.load() == 0;
      Serial.printf("[CLIENT] Concurrent GATT reads=%d writes=%d commands=%d\n", (int)readsClean, (int)writesClean, (int)commandsClean);
    }

    // Two BLEClient instances on this board share one ACL with the peripheral
    // (one local address). Abandon the in-flight long read by dropping that
    // link, then reconnect so later cases still have a live svc/rwChr.
    static LongReadJob abandon;
    abandon.chr = snapshotChr;
    abandon.count = 1;
    abandon.timeoutMs = 2000;
    abandon.done.store(false, std::memory_order_relaxed);
    if (snapshotChr && xTaskCreate(longReadJobTask, "abandon", 8192, &abandon, 1, nullptr) == pdPASS) {
      delay(40);
      (void)client.disconnect();
      unsigned long wait = millis();
      while (!abandon.done.load(std::memory_order_acquire) && millis() - wait < 5000) {
        delay(10);
      }
    } else {
      abandon.done.store(true, std::memory_order_release);
    }
    bool abandonDone = abandon.done.load(std::memory_order_acquire);
    Serial.printf("[CLIENT] Snapshot abandon empty=%d\n", (int)(abandonDone && abandon.lengths[0] == 0));
    if (abandonDone) {
      abandon.chr = BLERemoteCharacteristic();
    }
    delay(500);
    bool rec = false;
    for (int attempt = 0; attempt < 6 && !rec; attempt++) {
      BTStatus recStatus = client.connect(targetAddr);
      rec = (bool)recStatus;
      Serial.printf("[CLIENT] Snapshot abandon reconnect attempt=%d status=%s\n", attempt + 1, recStatus.toString());
      if (!rec) {
        delay(500);
      }
    }
    bool recUniform = false;
    if (rec) {
      svc = client.getService(serviceUUID);
      rwChr = svc ? svc.getCharacteristic(rwCharUUID) : BLERemoteCharacteristic();
      BLERemoteCharacteristic sc = svc ? svc.getCharacteristic(snapshotCharUUID) : BLERemoteCharacteristic();
      String v = sc ? sc.readValue() : String();
      recUniform = (v.length() == 512) && valueIsUniform(v);
    }
    Serial.printf("[CLIENT] Snapshot abandon reconnect uniform=%d\n", (int)recUniform);
  }

  // ===== Case 5: Notifications + Indications =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseNotificationsIndications(const char *args) {
  (void)args;
  // Case 5: notifications_indications
  // Standalone, rebuild the gatt_setup_connect link and discover the rw characteristic first.
  if (!connectGattClient(true)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }

  BLERemoteCharacteristic notifyChr = svc.getCharacteristic(notifyCharUUID);
  BLERemoteCharacteristic indicateChr = svc.getCharacteristic(indicateCharUUID);

  // The BLE stack delivers the notification/indication callback from its own
  // task, which can race with the Arduino task that called subscribe(). To
  // keep logs both truthful and deterministically ordered (and identical
  // across NimBLE and Bluedroid), the callback only captures the payload and
  // signals. All logging is driven from this task in the intended sequence.
  volatile bool notifReceived = false;
  volatile bool indicReceived = false;
  String notifPayload;
  String indicPayload;
  // The first indication is followed by a burst of 4 the server sends back to back.
  static const int kIndicMax = 5;
  String indicLog[kIndicMax];
  std::atomic<int> indicCount{0};

  BTStatus subStatus = notifyChr.subscribe(
    BLESubscription::Notify,
    [&notifReceived, &notifPayload](BLERemoteCharacteristic chr, const uint8_t *data, size_t length, BLESubscription) {
      notifPayload = String((const char *)data, length);
      notifReceived = true;
    }
  );
  if (subStatus) {
    Serial.println("[CLIENT] Subscribed to notifications");
  } else {
    Serial.printf("[CLIENT] Subscribe to notifications FAILED: %s\n", subStatus.toString());
  }

  {
    unsigned long start = millis();
    while (!notifReceived && (millis() - start < 30000)) {
      delay(100);
    }
  }
  if (notifReceived) {
    Serial.printf("[CLIENT] Notification received: %s\n", notifPayload.c_str());
  }
  BLERemoteDescriptor notifyCccd = notifyChr.getDescriptor(BLEUUID((uint16_t)0x2902));
  uint8_t malformedCccd = 1;
  BTStatus malformedCccdStatus = notifyCccd ? notifyCccd.writeValue(&malformedCccd, 1, true) : BTStatus::NotFound;
  Serial.printf("[CLIENT] Malformed CCCD rejected: %d\n", (int)!malformedCccdStatus);
  // Idempotent CCCD write (0x0001 while already subscribed to notifications)
  // must succeed without firing onSubscribe a second time on the server.
  if (notifyCccd) {
    const uint8_t idempotentCccd[2] = {0x01, 0x00};
    (void)notifyCccd.writeValue(idempotentCccd, sizeof(idempotentCccd), true);
  }

  subStatus = indicateChr.subscribe(
    BLESubscription::Indicate,
    [&indicReceived, &indicPayload, &indicLog, &indicCount](BLERemoteCharacteristic chr, const uint8_t *data, size_t length, BLESubscription) {
      int n = indicCount;
      if (n == 0) {
        indicPayload = String((const char *)data, length);
        indicReceived = true;
      }
      if (n < kIndicMax) {
        indicLog[n] = String((const char *)data, length);
        indicCount = n + 1;
      }
    }
  );
  if (subStatus) {
    Serial.println("[CLIENT] Subscribed to indications");
  } else {
    Serial.printf("[CLIENT] Subscribe to indications FAILED: %s\n", subStatus.toString());
  }

  {
    unsigned long start = millis();
    while (!indicReceived && (millis() - start < 30000)) {
      delay(100);
    }
  }
  if (indicReceived) {
    Serial.printf("[CLIENT] Indication received: %s\n", indicPayload.c_str());
  }
  {
    unsigned long start = millis();
    while (indicCount < kIndicMax && (millis() - start < 10000)) {
      delay(50);
    }
    String burst;
    for (int i = 1; i < indicCount; i++) {
      burst += (i > 1) ? "," : "";
      burst += indicLog[i];
    }
    Serial.printf("[CLIENT] Indication burst: %s\n", burst.c_str());
  }

  // Enable notifications and indications together on one characteristic. The
  // server then interleaves the two kinds.
  BLERemoteCharacteristic dualChr = svc.getCharacteristic(dualCharUUID);
  {
    static const int kDualMax = 4;
    String dualInd[kDualMax];
    String dualNotif[kDualMax];
    std::atomic<int> dualIndCount{0};
    std::atomic<int> dualNotifCount{0};
    BTStatus ds = dualChr.subscribe(
      BLESubscription::Notify | BLESubscription::Indicate,
      [&dualInd, &dualNotif, &dualIndCount, &dualNotifCount](BLERemoteCharacteristic chr, const uint8_t *data, size_t length, BLESubscription kind) {
        String v((const char *)data, length);
        if (kind == BLESubscription::Notify) {
          int n = dualNotifCount;
          if (n < kDualMax) {
            dualNotif[n] = v;
            dualNotifCount = n + 1;
          }
        } else {
          int n = dualIndCount;
          if (n < kDualMax) {
            dualInd[n] = v;
            dualIndCount = n + 1;
          }
        }
      }
    );
    if (!ds) {
      Serial.printf("[CLIENT] Dual subscribe FAILED: %s\n", ds.toString());
    }
    unsigned long start = millis();
    while ((dualIndCount < kDualMax || dualNotifCount < kDualMax) && millis() - start < 10000) {
      delay(50);
    }
    String ind, notif;
    for (int i = 0; i < dualIndCount; i++) {
      ind += (i > 0) ? "," : "";
      ind += dualInd[i];
    }
    for (int i = 0; i < dualNotifCount; i++) {
      notif += (i > 0) ? "," : "";
      notif += dualNotif[i];
    }
    Serial.printf("[CLIENT] Dual indications: %s\n", ind.c_str());
    Serial.printf("[CLIENT] Dual notifications: %s\n", notif.c_str());
    // Let the server report its statuses before the unsubscribes below.
    delay(500);
    dualChr.unsubscribe();
  }

  BTStatus unsub1 = notifyChr.unsubscribe();
  BTStatus unsub2 = notifyChr.unsubscribe();
  BTStatus unsubInd = indicateChr.unsubscribe();
  Serial.printf("[CLIENT] Unsubscribed ok=%d\n", (int)(unsub1 == BTStatus::OK && unsub2 == BTStatus::OK && unsubInd == BTStatus::OK));

  // ===== Case 6: Large ATT write (>MTU) =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseLargeAttWrite(const char *args) {
  (void)args;
  // Case 6: large_att_write
  // Standalone, rebuild the gatt_setup_connect link and discover the rw characteristic first.
  if (!connectGattClient(true)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  // Case 5 used to subscribe to the notify characteristic and unsubscribe it
  // (twice) before large_att_write. The server counts those onSubscribe events and only
  // runs its no-subscriber check once it has seen both, so repeat them here.
  {
    BLERemoteCharacteristic notifyChr6 = svc.getCharacteristic(notifyCharUUID);
    if (notifyChr6) {
      (void)notifyChr6.subscribe(BLESubscription::Notify, nullptr);
      (void)notifyChr6.unsubscribe();
      (void)notifyChr6.unsubscribe();
    }
  }
  {
    const size_t bigLen = 512;
    uint8_t bigBuf[bigLen];
    for (size_t i = 0; i < bigLen; i++) {
      bigBuf[i] = (uint8_t)(i & 0xFF);
    }

    status = rwChr.writeValue(bigBuf, bigLen);
    if (status) {
      Serial.println("[CLIENT] Large write OK");
    } else {
      Serial.printf("[CLIENT] Large write FAILED: %s\n", status.toString());
    }

    val = rwChr.readValue();
    Serial.printf("[CLIENT] Large read (%u bytes)\n", val.length());

    bool match = (val.length() == bigLen);
    if (match) {
      for (size_t i = 0; i < val.length(); i++) {
        if ((uint8_t)val[i] != (uint8_t)(i & 0xFF)) {
          match = false;
          break;
        }
      }
    }
    if (match) {
      Serial.println("[CLIENT] Large data integrity OK");
    } else {
      Serial.println("[CLIENT] Large data integrity FAILED");
    }

    // Overwrite the 512-byte value with a shorter >MTU Long Write (510 bytes >
    // mtu - 3). Verifies Prepared Write + Execute Write starting at offset 0
    // truncates the previous 512-byte attribute value to 510 bytes.
    const size_t shortLongLen = 510;
    uint8_t shortBuf[shortLongLen];
    for (size_t i = 0; i < shortLongLen; i++) {
      shortBuf[i] = (uint8_t)((i ^ 0xA5) & 0xFF);
    }
    status = rwChr.writeValue(shortBuf, shortLongLen);
    if (status) {
      Serial.println("[CLIENT] Shorter long write OK");
    } else {
      Serial.printf("[CLIENT] Shorter long write FAILED: %s\n", status.toString());
    }
    val = rwChr.readValue();
    Serial.printf("[CLIENT] Shorter long read (%u bytes)\n", val.length());
    bool shortMatch = (val.length() == shortLongLen);
    if (shortMatch) {
      for (size_t i = 0; i < val.length(); i++) {
        if ((uint8_t)val[i] != (uint8_t)((i ^ 0xA5) & 0xFF)) {
          shortMatch = false;
          break;
        }
      }
    }
    if (shortMatch) {
      Serial.println("[CLIENT] Shorter long data integrity OK");
    } else {
      Serial.println("[CLIENT] Shorter long data integrity FAILED");
    }
  }

  // ===== Case 7: Descriptor read/write =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseDescriptorReadWrite(const char *args) {
  (void)args;
  // Case 7: descriptor_read_write
  // Standalone, rebuild the gatt_setup_connect link and discover the rw characteristic first.
  if (!connectGattClient(true)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    BLERemoteCharacteristic descChr = svc.getCharacteristic(descCharUUID);
    if (!descChr) {
      Serial.println("[CLIENT] Descriptor char not found");
    } else {
      Serial.println("[CLIENT] Found descriptor char");
      auto descriptors = descChr.getDescriptors();
      Serial.printf("[CLIENT] Descriptor count: %u\n", (unsigned)descriptors.size());

      // Find User Description (0x2901)
      BLERemoteDescriptor userDesc = descChr.getDescriptor(BLEUUID(static_cast<uint16_t>(0x2901)));
      if (userDesc) {
        String descVal = userDesc.readValue();
        Serial.printf("[CLIENT] User description: %s\n", descVal.c_str());
      } else {
        Serial.println("[CLIENT] User description not found");
      }

      // Find Presentation Format (0x2904)
      BLERemoteDescriptor pfDesc = descChr.getDescriptor(BLEUUID(static_cast<uint16_t>(0x2904)));
      if (pfDesc) {
        String pfVal = pfDesc.readValue();
        if (pfDesc.isPresentationFormat() && pfVal.length() >= 7) {
          uint8_t format = pfDesc.getFormat();
          int8_t exponent = pfDesc.getExponent();
          uint16_t unit = pfDesc.getUnit();
          uint8_t ns = pfDesc.getNamespace();
          uint16_t pfDescVal = pfDesc.getFormatDescription();
          Serial.printf(
            "[CLIENT] Presentation format: %u exp=%d unit=0x%04X ns=%u desc=0x%04X\n", format, (int)exponent, (unsigned)unit, (unsigned)ns, (unsigned)pfDescVal
          );
          if (format == BLEDescriptor::FORMAT_UTF8 && exponent == -2 && unit == 0x2700 && ns == 1 && pfDescVal == 0x0042) {
            Serial.println("[CLIENT] Format matches UTF8");
          }
        }
      } else {
        Serial.println("[CLIENT] Presentation format not found");
      }

      BLERemoteDescriptor dynamicDesc = descChr.getDescriptor(dynamicReadDescUUID);
      if (dynamicDesc) {
        for (int i = 1; i <= 2; i++) {
          Serial.printf("[CLIENT] Dynamic descriptor read %d: %s\n", i, dynamicDesc.readValue().c_str());
        }
      } else {
        Serial.println("[CLIENT] Dynamic descriptor not found");
      }

      BLERemoteDescriptor longDesc = descChr.getDescriptor(longReadDescUUID);
      if (longDesc) {
        for (int i = 1; i <= 2; i++) {
          reportLongRead("Long descriptor read", i, longDesc.readValue());
        }
      } else {
        Serial.println("[CLIENT] Long descriptor not found");
      }

      BLERemoteDescriptor writableDesc = descChr.getDescriptor(writableDescUUID);
      if (!writableDesc) {
        Serial.println("[CLIENT] Writable descriptor not found");
      } else {
        BTStatus ws1 = writableDesc.writeValue("desc_short_ok");
        String rb1 = writableDesc.readValue();
        Serial.printf("[CLIENT] Writable descriptor short write ok=%d readback=%s\n", (int)(bool)ws1, rb1.c_str());

        static uint8_t longDescWriteBuf[510];
        memset(longDescWriteBuf, 'W', sizeof(longDescWriteBuf));
        BTStatus ws2 = writableDesc.writeValue(longDescWriteBuf, sizeof(longDescWriteBuf));
        String rb2 = writableDesc.readValue();
        bool uniformW = (rb2.length() == sizeof(longDescWriteBuf));
        for (size_t i = 0; uniformW && i < rb2.length(); i++) {
          if (rb2[i] != 'W') {
            uniformW = false;
          }
        }
        Serial.printf("[CLIENT] Writable descriptor long write ok=%d len=%u uniform=%d\n", (int)(bool)ws2, (unsigned)rb2.length(), (int)uniformW);

        // Oversize Long Write (512 > maxLen=510): Prepare Write chunks are queued
        // and Execute Write must reject with INVALID_ATTR_VALUE_LEN and roll back
        // without modifying the previous 510-byte 'W' value or firing onWrite.
        static uint8_t oversizeDescBuf[512];
        memset(oversizeDescBuf, 'X', sizeof(oversizeDescBuf));
        BTStatus ws3 = writableDesc.writeValue(oversizeDescBuf, sizeof(oversizeDescBuf));
        String rb3 = writableDesc.readValue();
        bool rollbackOk = (rb3.length() == sizeof(longDescWriteBuf));
        for (size_t i = 0; rollbackOk && i < rb3.length(); i++) {
          if (rb3[i] != 'W') {
            rollbackOk = false;
          }
        }
        Serial.printf("[CLIENT] Writable descriptor oversize rejected=%d rollbackLen=%u rollbackOk=%d\n", (int)(!ws3), (unsigned)rb3.length(), (int)rollbackOk);
      }
    }
  }

  // ===== Case 8: Write without response =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseWriteNoResponse(const char *args) {
  (void)args;
  // Case 8: write_no_response
  // Standalone, rebuild the gatt_setup_connect link and discover the rw characteristic first.
  if (!connectGattClient(true)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    BLERemoteCharacteristic writeNrChr = svc.getCharacteristic(writeNrCharUUID);
    if (!writeNrChr) {
      Serial.println("[CLIENT] WriteNR char not found");
    } else {
      Serial.println("[CLIENT] Found WriteNR char");
      status = writeNrChr.writeValue("WriteNR_OK", false);
      if (status) {
        Serial.println("[CLIENT] WriteNR sent");
      } else {
        Serial.printf("[CLIENT] WriteNR FAILED: %s\n", status.toString());
      }
      delay(500);
      // Read back to verify server received it
      String readBack = writeNrChr.readValue();
      Serial.printf("[CLIENT] WriteNR readback: %s\n", readBack.c_str());

      // Three packets back to back, no delay and no ATT response in between, so
      // they queue up in the stack. The server must see AA/BB/CC and not three
      // copies of the last payload.
      static const uint8_t burst[][3] = {{0xAA, 0xAA, 0xAA}, {0xBB, 0xBB, 0xBB}, {0xCC, 0xCC, 0xCC}};
      bool burstSent = true;
      for (const auto &packet : burst) {
        burstSent = burstSent && (bool)writeNrChr.writeValue(packet, sizeof(packet), false);
      }
      Serial.printf("[CLIENT] write_no_response burst sent=%d\n", (int)burstSent);
      delay(500);
    }
    Serial.println("[CLIENT] Status: write_no_response done");
  }

  // ===== Case 9: Server-initiated disconnect =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseServerDisconnect(const char *args) {
  (void)args;
  // Case 9: server_disconnect
  // Standalone, rebuild the gatt_setup_connect link and service discovery first.
  if (!connectGattClient(false)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    Serial.println("[CLIENT] Waiting for server disconnect...");
    unsigned long start = millis();
    while (client.isConnected() && (millis() - start < 10000)) {
      delay(100);
    }
    if (!client.isConnected()) {
      Serial.println("[CLIENT] Server disconnected us");
    } else {
      Serial.println("[CLIENT] Server disconnect timeout");
    }
    Serial.printf("[CLIENT] DisconnectTornDownInCallback ok=%d\n", (int)clientDisconnectTornDown);

    // Reconnect after server-initiated disconnect
    delay(2000);
    client = BLE.createClient();
    installClientCallbacks(client);
    status = client.connect(targetAddr);
    if (status) {
      Serial.println("[CLIENT] Reconnected after server disconnect");

      // The host waits for rediscovery before advancing to Case 10, which
      // deliberately tears down this link to start fresh pairing.
      svc = client.getService(serviceUUID);
      if (svc) {
        Serial.println("[CLIENT] Services rediscovered after reconnect");
      } else {
        Serial.println("[CLIENT] Service not found after reconnect");
      }
    } else {
      Serial.printf("[CLIENT] Reconnect FAILED: %s\n", status.toString());
    }
  }

  // ===== Case 10: Security: encrypted characteristic =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseSecurity(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 10: security
  // Standalone, bring up the client stack and learn the server address first.
  if (!findGattServer()) {
    return finishCase(TEST_SELECTOR_FAIL, doneSeen);
  }
  {
    // Host can deliver RUN to the client before the server has run
    // loop() to process the same line: give the server time to disconnect +
    // deleteAllBonds() so we do not reuse a bond from an earlier run/case.
    delay(500);
    BLESecurity secWipe = BLE.getSecurity();
    if (secWipe) {
      (void)secWipe.deleteAllBonds();
    }
    if (client.isConnected()) {
      (void)client.disconnect();
    }
    delay(300);
    if (secWipe) {
      (void)secWipe.deleteAllBonds();
    }

    // Fresh connection resets the per-connection onIdentity latch. Count how
    // many times onIdentity fires for this pairing (must be exactly 1). The
    // event-order trace is reset here too so ORDER captures exactly this
    // pairing lifecycle (CONNECT -> MTU -> IDENTITY) for cross-stack parity.
    clientIdentityCount = 0;
    clientMtuChanged = false;
    clientOrderN = 0;
    client = BLE.createClient();
    installClientCallbacks(client);
    status = client.connect(targetAddr);
    if (!status) {
      Serial.printf("[CLIENT] security reconnect FAILED: %s\n", status.toString());
    } else {
      Serial.println("[CLIENT] security reconnected for pairing");
    }
    // Exercise the explicit security procedure rather than relying on the
    // encrypted characteristic to trigger pairing. Wait for the MTU exchange
    // first so the CONNECT -> MTU -> IDENTITY order assertion stays valid.
    unsigned long case10MtuWait = millis() + 5000;
    while (!clientMtuChanged && millis() < case10MtuWait) {
      delay(20);
    }
    BLESecurity secStart = BLE.getSecurity();
    BLEConnInfo secInfo = client.getConnInfo();
    BTStatus secLive = secStart.startSecurity(secInfo);
    unsigned long encWait = millis() + 15000;
    while (!client.getConnInfo().isEncrypted() && millis() < encWait) {
      delay(50);
    }
    bool secEncrypted = client.getConnInfo().isEncrypted();
    BTStatus secBogus = secStart.startSecurity(0xFFFF);
    svc = client.getService(serviceUUID);
    if (!svc) {
      Serial.println("[CLIENT] Service not found after case10 reconnect");
    } else {
      BLERemoteCharacteristic secureChr = svc.getCharacteristic(secureCharUUID);
      if (!secureChr) {
        Serial.println("[CLIENT] Secure characteristic not found");
      } else {
        delay(1000);
        String sval = secureChr.readValue();
        Serial.printf("[CLIENT] Secure read: %s\n", sval.c_str());
      }
    }
    // Let any trailing identity callbacks settle, then report the dedupe count
    // and the recorded event order for cross-stack parity assertions.
    delay(500);
    Serial.printf("[CLIENT] security startSecurity live=%d enc=%d bogus=%d\n", (int)(bool)secLive, (int)secEncrypted, (int)(secBogus == BTStatus::NotConnected));
    Serial.printf("[CLIENT] security onIdentity count=%d\n", clientIdentityCount);
    reportClientOrder("security");

    // Leg 2 (no-MITM regression for startSecurity): drop to mitm=false with
    // MITM-capable IO on both peers (the server switched on SEC_MITM_GO
    // below), re-pair explicitly, and report the negotiated key. Just Works
    // must yield an unauthenticated key. A startSecurity() that forces MITM
    // pairs authenticated here and fails the pytest assertion.
    (void)waitHostToken("SEC_MITM_CLIENT_GO", 30000, doneSeen);
    {
      BLESecurity secNoMitm = BLE.getSecurity();
      secNoMitm.setAuthenticationMode(true, false, true);
      (void)secNoMitm.deleteAllBonds();
      client.disconnect();
      delay(500);
      clientMtuChanged = false;
      client = BLE.createClient();
      installClientCallbacks(client);
      BTStatus rs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6 && !rs; attempt++) {
        rs = client.connect(targetAddr);
        if (!rs) {
          delay(500);
        }
      }
      bool noMitmEnc = false;
      bool noMitmAuth = true;
      if (rs) {
        unsigned long mtuWait2 = millis() + 5000;
        while (!clientMtuChanged && millis() < mtuWait2) {
          delay(20);
        }
        (void)secNoMitm.startSecurity(client.getConnInfo());
        unsigned long encWait2 = millis() + 15000;
        while (!client.getConnInfo().isEncrypted() && millis() < encWait2) {
          delay(50);
        }
        BLEConnInfo ci2 = client.getConnInfo();
        noMitmEnc = ci2.isEncrypted();
        noMitmAuth = ci2.isAuthenticated();
      }
      // Strictness gate: the S31 split-controller Bluedroid stack ignores
      // the runtime AUTHEN_REQ update (leg 2 still pairs with MITM), so the
      // auth==0 assertion cannot hold there yet. Everywhere else an
      // authenticated key here proves startSecurity() forced MITM.
      // TODO(s31-bt): drop the carve-out once the S31 BTA honors runtime
      // authreq updates. The assert will then cover it too.
      bool mitmStrict = true;
#if defined(CONFIG_IDF_TARGET_ESP32S31)
      mitmStrict = strcmp(BLE.getStackName(), "Bluedroid") != 0;
#endif
      Serial.printf("[CLIENT] security noMitm enc=%d auth=%d strict=%d\n", (int)noMitmEnc, (int)noMitmAuth, (int)mitmStrict);
      // Restore the authenticated default and a live link for ble5_phy_dle.
      secNoMitm.setAuthenticationMode(true, true, true);
      (void)secNoMitm.deleteAllBonds();
      client.disconnect();
      delay(500);
      client = BLE.createClient();
      installClientCallbacks(client);
      if (!client.connect(targetAddr)) {
        Serial.println("[CLIENT] security post-mitM reconnect FAILED");
      }
    }
  }

  // ===== Case 11: BLE5 PHY + DLE =====
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseBle5PhyDle(const char *args) {
  (void)args;
  // Case 11: ble5_phy_dle
  // Standalone, rebuild the gatt_setup_connect link that this case used to inherit.
  if (!connectGattClient(false)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    bool phy_ok = false;
#if BLE5_SUPPORTED
    status = client.setPhy(BLEPhy::PHY_2M, BLEPhy::PHY_2M);
    if (status) {
      Serial.println("[CLIENT] PHY update OK");
      phy_ok = true;
    }
    if (phy_ok) {
      status = client.setDataLen(251, 2120);
      if (status) {
        Serial.println("[CLIENT] DLE set OK");
      } else {
        Serial.printf("[CLIENT] DLE failed: %s\n", status.toString());
      }
    }
#endif
    if (!phy_ok) {
      Serial.println("[CLIENT] BLE5 PHY/DLE not supported, skipping");
    }
  }

  // ===== Case 12: Reconnect (3 cycles) =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseReconnect(const char *args) {
  (void)args;
  // Case 12: reconnect
  // Standalone, rebuild the gatt_setup_connect link that this case used to inherit.
  if (!connectGattClient(false)) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  client.disconnect();
  Serial.println("[CLIENT] Disconnected for reconnect test");
  delay(2000);

  for (int i = 0; i < 3; i++) {
    Serial.printf("[CLIENT] Connect cycle %d\n", i + 1);
    BLEClient rc = BLE.createClient();
    installClientCallbacks(rc);
    status = rc.connect(targetAddr);
    if (status) {
      Serial.println("[CLIENT] Connected");
      delay(2000);
      rc.disconnect();
      Serial.println("[CLIENT] Disconnected");
      delay(2000);
    } else {
      Serial.printf("[CLIENT] Connect FAILED cycle %d\n", i + 1);
    }
  }

  Serial.println("[CLIENT] All cycles complete");

  // --- Repeated client create/connect stress (public API only) ---
  // Exercises allocator reuse through the public contract. Internal
  // app-ID wrap-around is a library-internal concern covered by unit
  // tests, not by poking backend Impl state from a sketch.
  {
    static const int STRESS_CYCLES = 15;
    Serial.printf("[CLIENT] AppId stress: cycles=%d\n", STRESS_CYCLES);

    for (int i = 0; i < STRESS_CYCLES; i++) {
      BLEClient sc = BLE.createClient();
      if (!sc) {
        Serial.printf("[CLIENT] AppId stress FAILED cycle %d: createClient\n", i + 1);
        break;
      }
      installClientCallbacks(sc);
      status = sc.connect(targetAddr);
      if (!status) {
        Serial.printf("[CLIENT] AppId stress FAILED cycle %d: connect %s\n", i + 1, status.toString());
        break;
      }
      sc.disconnect();
      delay(500);
      if (i == STRESS_CYCLES - 1) {
        Serial.println("[CLIENT] AppId stress PASSED");
      }
    }
  }

  // NimBLE keepalive must outlive disconnectSync.give() until the host has
  // finished dispatching the terminal event. Re-assigning nimbleRef for a
  // reconnect in that window must not be wiped by the old handler's reset().
#if BLE_NIMBLE && BLE_VALIDATION_HOOKS
  {
    BLEClient raceClient = BLE.createClient();
    installClientCallbacks(raceClient);
    BTStatus raceConnect = raceClient.connect(targetAddr);
    BLEHooks.client.resetWhileConnected.store(false, std::memory_order_relaxed);
    BLEHooks.client.nimbleRefHoldEntered.store(false, std::memory_order_relaxed);
    BLEHooks.client.nimbleRefAssigned.store(false, std::memory_order_relaxed);
    BLEHooks.client.nimbleRefEmptyOnConnect.store(false, std::memory_order_relaxed);
    BLEHooks.client.holdNimbleRefReset.store(true, std::memory_order_relaxed);
    struct NimbleRefRaceJob {
      BLEClient client;
      BTAddress addr;
      std::atomic<bool> disconnectDone{false};
      std::atomic<bool> connectDone{false};
      BTStatus reconnect{BTStatus::Fail};
    };
    static NimbleRefRaceJob nimbleRefJob;
    nimbleRefJob.client = raceClient;
    nimbleRefJob.addr = targetAddr;
    nimbleRefJob.disconnectDone.store(false, std::memory_order_relaxed);
    nimbleRefJob.connectDone.store(false, std::memory_order_relaxed);
    nimbleRefJob.reconnect = BTStatus::Fail;
    UBaseType_t racePriority = uxTaskPriorityGet(nullptr);
    if (racePriority + 1 < configMAX_PRIORITIES) {
      ++racePriority;
    }
    bool raceStarted = raceConnect
                       && xTaskCreate(
                            [](void *arg) {
                              auto *job = static_cast<NimbleRefRaceJob *>(arg);
                              (void)job->client.disconnect();
                              job->disconnectDone.store(true, std::memory_order_release);
                              job->reconnect = job->client.connect(job->addr);
                              job->connectDone.store(true, std::memory_order_release);
                              vTaskDelete(nullptr);
                            },
                            "nimble-ref", 4096, &nimbleRefJob, racePriority, nullptr
                          ) == pdPASS;
    unsigned long holdDeadline = millis() + 3000;
    while (raceStarted && !BLEHooks.client.nimbleRefHoldEntered.load(std::memory_order_acquire) && millis() < holdDeadline) {
      delay(1);
    }
    unsigned long assignedDeadline = millis() + 2000;
    while (raceStarted && !BLEHooks.client.nimbleRefAssigned.load(std::memory_order_acquire) && millis() < assignedDeadline) {
      delay(1);
    }
    BLEHooks.client.holdNimbleRefReset.store(false, std::memory_order_release);
    unsigned long doneDeadline = millis() + 8000;
    while (raceStarted && !nimbleRefJob.connectDone.load(std::memory_order_acquire) && millis() < doneDeadline) {
      delay(1);
    }
    bool stillConnected = nimbleRefJob.client.isConnected();
    bool emptyOnConnect = BLEHooks.client.nimbleRefEmptyOnConnect.load(std::memory_order_relaxed);
    bool resetWhileConnected = BLEHooks.client.resetWhileConnected.load(std::memory_order_relaxed);
    bool raceClean = raceStarted && nimbleRefJob.disconnectDone.load() && nimbleRefJob.connectDone.load() && nimbleRefJob.reconnect && stillConnected
                     && !emptyOnConnect && !resetWhileConnected;
    if (nimbleRefJob.client.isConnected()) {
      (void)nimbleRefJob.client.disconnect();
    }
    nimbleRefJob.client = BLEClient();
    delay(300);
    Serial.printf(
      "[CLIENT] reconnect nimbleRef race supported=1 clean=%d emptyOnConnect=%d resetWhileConnected=%d reconnect=%d connected=%d\n", (int)raceClean,
      (int)emptyOnConnect, (int)resetWhileConnected, (int)(bool)nimbleRefJob.reconnect, (int)stillConnected
    );
  }
#else
  Serial.println("[CLIENT] reconnect nimbleRef race supported=0 clean=1 emptyOnConnect=0 resetWhileConnected=0 reconnect=1 connected=1");
#endif

  // A failed native disconnect must signal disconnectSync.give(Fail) before
  // releasing disconnectWaiting so an overlapping caller gets Busy and the
  // next disconnect() cannot consume the stale Fail before real link teardown.
  {
    BLEClient failSlotClient = BLE.createClient();
    installClientCallbacks(failSlotClient);
    BTStatus fsConn = failSlotClient.connect(targetAddr);
    BLEHooks.client.disconnectFailHoldEntered.store(false, std::memory_order_relaxed);
    BLEHooks.client.holdDisconnectFailSlotRelease.store(true, std::memory_order_release);
    BLEHooks.client.disconnectTerminateFailures.store(1, std::memory_order_release);

    struct DisconnectFailJob {
      BLEClient client;
      BTStatus result{BTStatus::OK};
      std::atomic<bool> done{false};
    };
    static DisconnectFailJob failJob;
    failJob.client = failSlotClient;
    failJob.result = BTStatus::OK;
    failJob.done.store(false, std::memory_order_relaxed);

    bool fsStarted = fsConn
                     && xTaskCreate(
                          [](void *arg) {
                            auto *job = static_cast<DisconnectFailJob *>(arg);
                            job->result = job->client.disconnect();
                            job->done.store(true, std::memory_order_release);
                            vTaskDelete(nullptr);
                          },
                          "disc-fail", 4096, &failJob, 1, nullptr
                        ) == pdPASS;
    unsigned long fsDeadline = millis() + 3000;
    while (fsStarted && !BLEHooks.client.disconnectFailHoldEntered.load(std::memory_order_acquire) && millis() < fsDeadline) {
      delay(1);
    }
    BTStatus busyDuring = fsStarted ? failSlotClient.disconnect() : BTStatus::Fail;
    BLEHooks.client.holdDisconnectFailSlotRelease.store(false, std::memory_order_release);
    fsDeadline = millis() + 3000;
    while (fsStarted && !failJob.done.load(std::memory_order_acquire) && millis() < fsDeadline) {
      delay(1);
    }
    BLEHooks.client.disconnectTerminateFailures.store(0, std::memory_order_relaxed);
    bool stayedConnAfterFail = failSlotClient.isConnected();
    BTStatus retryDisc = fsConn ? failSlotClient.disconnect() : BTStatus::Fail;
    bool disconnectedAfterRetry = !failSlotClient.isConnected();
    failJob.client = BLEClient();
    delay(300);
    Serial.printf(
      "[CLIENT] reconnect disconnectFailSlot firstFail=%d busyDuring=%d retryOk=%d disconnected=%d\n",
      (int)(fsStarted && failJob.done.load() && failJob.result == BTStatus::Fail && stayedConnAfterFail), (int)(busyDuring == BTStatus::Busy),
      (int)(retryDisc == BTStatus::OK), (int)disconnectedAfterRetry
    );
  }

  // ===== Case 13: BLEStream =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBlestream(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 13: blestream
  // Standalone, learn the server address that earlier cases used to discover.
  // The server advertises its malformed NUS fixture by now.
  (void)findGattServer();
  {
    uint16_t streamPreviousMtu = BLE.getMTU();
    (void)BLE.setMTU(100);
    bool stream_ok = false;
    bool bulkWriteComplete = false;
    bool failedBeginClean = false;
    Serial.println("[CLIENT] BLEStream malformed begin armed");
    (void)waitHostToken("STREAM_MALFORMED_GO", 120000, doneSeen);
    {
      std::atomic<uint32_t> failedConnects{0};
      std::atomic<uint32_t> failedDisconnects{0};
      BLEStream failedStream;
      failedStream.onConnect([&](const BLEConnInfo &) {
        failedConnects.fetch_add(1);
      });
      failedStream.onDisconnect([&](const BLEConnInfo &, uint8_t) {
        failedDisconnects.fetch_add(1);
      });
      BTStatus failedStatus = BTStatus::Fail;
      for (int attempt = 1; attempt <= 3; ++attempt) {
        failedStatus = failedStream.beginClient(targetAddr, 5000);
        // The assertion tests teardown after subscribing on a connected link.
        // A radio miss before either callback did not exercise that path.
        if ((failedStatus != BTStatus::Timeout && failedStatus != BTStatus::Fail) || failedConnects.load() != 0 || failedDisconnects.load() != 0) {
          break;
        }
        Serial.printf("[CLIENT] BLEStream fixture connect attempt %d: %s\n", attempt, failedStatus.toString());
      }
      failedBeginClean = failedStatus == BTStatus::NotFound && failedConnects.load() == 1 && failedDisconnects.load() == 1;
      Serial.printf(
        "[CLIENT] BLEStream failed begin events connect=%lu disconnect=%lu status=%s\n", (unsigned long)failedConnects.load(),
        (unsigned long)failedDisconnects.load(), failedStatus.toString()
      );
    }
    delay(500);
    failedBeginClean = failedBeginClean && heap_caps_check_integrity_all(true);
    Serial.printf("[CLIENT] BLEStream failed begin cleanup=%d\n", (int)failedBeginClean);
    // Don't tear down BLE: BLEStream layers on the existing stack.
    // Give server time to reconfigure advertising with NUS service.
    delay(2000);
    BLEStream stream;
    stream.onPeerData([](const BLEConnInfo &peer, const uint8_t *, size_t) {
      Serial.printf("[CLIENT] BLEStream onPeerData: %s\n", peer.getAddress().toString().c_str());
    });
    for (int attempt = 1; attempt <= 5 && !stream_ok; attempt++) {
      BTStatus s = stream.beginClient(targetAddr, 7000);
      if (!s) {
        Serial.printf("[CLIENT] BLEStream connect attempt %d failed: %s\n", attempt, s.toString());
        delay(500);
        continue;
      }
      Serial.println("[CLIENT] BLEStream init OK");
      stream.setTimeout(10000);

      if (stream.isConnected()) {
        Serial.println("[CLIENT] BLEStream connected OK");
        auto peerList = stream.peers();
        Serial.printf("[CLIENT] BLEStream peers=%u\n", (unsigned)peerList.size());
        if (!peerList.empty()) {
          Serial.printf("[CLIENT] BLEStream peerAddr=%s\n", peerList[0].getAddress().toString().c_str());
        }
      }

      // writeTo round-trip
      stream.println("stream_write_to_probe");
      Serial.println("[CLIENT] BLEStream writeTo probe sent");
      {
        String rx = stream.readStringUntil('\n');
        rx.trim();
        if (rx == "STREAM_WRITE_TO_ACK") {
          Serial.println("[CLIENT] BLEStream writeTo ack OK");
        } else {
          Serial.printf("[CLIENT] BLEStream writeTo ack FAILED: %s\n", rx.c_str());
        }
      }

      // Basic ping/pong
      stream.println("stream_ping");
      Serial.println("[CLIENT] BLEStream sent");
      {
        String rx = stream.readStringUntil('\n');
        rx.trim();
        Serial.printf("[CLIENT] BLEStream received: %s\n", rx.c_str());
      }

      // Send data for server-side peek() test
      stream.println("peek_test");
      Serial.println("[CLIENT] BLEStream peek_test sent");
      delay(200);

      // Bulk write: 200-byte repeating A-Z pattern (exercises multi-MTU chunking)
      {
        char bulk[201];
        for (int i = 0; i < 200; i++) {
          bulk[i] = 'A' + (i % 26);
        }
        bulk[200] = '\0';
        size_t bulkSent = stream.println(bulk);
        Serial.printf("[CLIENT] BLEStream bulk sent: 200 bytes returned=%u\n", (unsigned)bulkSent);
        bulkWriteComplete = bulkSent == 202;
      }

      // Receive server-initiated message (tests server→client direction)
      {
        String rx = stream.readStringUntil('\n');
        rx.trim();
        Serial.printf("[CLIENT] BLEStream server msg: %s\n", rx.c_str());
      }

      stream.println("end_now");
      unsigned long endWait = millis();
      while (stream.isConnected() && millis() - endWait < 10000) {
        delay(20);
      }
      Serial.printf("[CLIENT] BLEStream server end disconnected=%d\n", (int)!stream.isConnected());
      stream_ok = bulkWriteComplete;
      stream.end();

      // Reconnect to the server's restarted stream, then disconnect from the
      // application task. The server's onDisconnect callback calls end() as
      // the outer teardown operation, exercising callback-context deferral.
      std::atomic<uint32_t> callbackEndDisconnects{0};
      BLEStream callbackEndStream;
      callbackEndStream.onDisconnect([&](const BLEConnInfo &, uint8_t) {
        callbackEndDisconnects.fetch_add(1);
      });
      BTStatus callbackConnect = BTStatus::Fail;
      for (int callbackAttempt = 0; callbackAttempt < 10 && !callbackConnect; callbackAttempt++) {
        callbackConnect = callbackEndStream.beginClient(targetAddr, 5000);
        if (!callbackConnect) {
          delay(250);
        }
      }
      if (callbackConnect) {
        delay(300);
        BLEHooks.stream.writeSawClearedHandle.store(false, std::memory_order_relaxed);
        BLEHooks.stream.writeChunksEntered.store(false, std::memory_order_relaxed);
        BLEHooks.stream.holdWriteChunks.store(true, std::memory_order_relaxed);
        struct HandleRaceJob {
          BLEStream *stream;
          std::atomic<bool> done{false};
          uint8_t payload[200];
        };
        static HandleRaceJob handleJob;
        handleJob.stream = &callbackEndStream;
        handleJob.done.store(false, std::memory_order_relaxed);
        for (int i = 0; i < 200; i++) {
          handleJob.payload[i] = static_cast<uint8_t>('A' + (i % 26));
        }
        UBaseType_t writePriority = uxTaskPriorityGet(nullptr);
        if (writePriority + 1 < configMAX_PRIORITIES) {
          ++writePriority;
        }
        bool writeStarted = xTaskCreate(
                              [](void *arg) {
                                auto *job = static_cast<HandleRaceJob *>(arg);
                                (void)job->stream->write(job->payload, sizeof(job->payload));
                                job->done.store(true, std::memory_order_release);
                                vTaskDelete(nullptr);
                              },
                              "stream-wr", 4096, &handleJob, writePriority, nullptr
                            )
                            == pdPASS;
        unsigned long enteredDeadline = millis() + 2000;
        while (writeStarted && !BLEHooks.stream.writeChunksEntered.load(std::memory_order_acquire) && millis() < enteredDeadline) {
          delay(1);
        }
        BLEHooks.stream.disconnectRaces.store(1);
        callbackEndStream.end();
        BLEHooks.stream.holdWriteChunks.store(false, std::memory_order_release);
        unsigned long writeDeadline = millis() + 2000;
        while (writeStarted && !handleJob.done.load(std::memory_order_acquire) && millis() < writeDeadline) {
          delay(1);
        }
      }
      bool handleRaceClean =
        BLEHooks.stream.writeChunksEntered.load(std::memory_order_relaxed) && !BLEHooks.stream.writeSawClearedHandle.load(std::memory_order_relaxed);
      Serial.printf(
        "[CLIENT] BLEStream handle reset race clean=%d sawCleared=%d entered=%d\n", (int)handleRaceClean, (int)BLEHooks.stream.writeSawClearedHandle.load(),
        (int)BLEHooks.stream.writeChunksEntered.load()
      );
      stream_ok = stream_ok && handleRaceClean;
      Serial.printf(
        "[CLIENT] BLEStream callback end cycle connected=%d disconnects=%lu\n", (int)(bool)callbackConnect, (unsigned long)callbackEndDisconnects.load()
      );

      // The server now owns its stream only through a shared_ptr and drops that
      // final public owner from onConnect. The link may disappear before
      // beginClient finishes discovery. Callback delivery and clean disconnect
      // are the invariant under test.
      //
      // Settle first: the server verifies its own re-begin between tearing down
      // this cycle and starting the final owner, so for a short window a
      // re-advertised instance is up. A direct by-address connect landing in
      // that window would be counted here and dropped again by the server's
      // teardown, leaving the server's final owner waiting for a connection
      // that already happened. The retry loop below only needs the final owner.
      delay(750);
      std::atomic<uint32_t> finalOwnerConnects{0};
      std::atomic<uint32_t> finalOwnerDisconnects{0};
      BLEStream finalOwnerClient;
      finalOwnerClient.onConnect([&](const BLEConnInfo &) {
        finalOwnerConnects.fetch_add(1);
      });
      finalOwnerClient.onDisconnect([&](const BLEConnInfo &, uint8_t) {
        finalOwnerDisconnects.fetch_add(1);
      });
      for (int finalAttempt = 0; finalAttempt < 10 && finalOwnerConnects.load() == 0; finalAttempt++) {
        (void)finalOwnerClient.beginClient(targetAddr, 5000);
        if (finalOwnerConnects.load() == 0) {
          delay(250);
        }
      }
      // The server drops the final owner from its own onConnect, so the peer
      // disconnect follows the deferred native teardown, which is not bounded by
      // the connect itself (NimBLE's worker can take several seconds).
      unsigned long finalOwnerDeadline = millis() + 15000;
      while (finalOwnerDisconnects.load() == 0 && millis() < finalOwnerDeadline) {
        delay(20);
      }
      bool finalOwnerClean =
        finalOwnerConnects.load() > 0 && finalOwnerDisconnects.load() > 0 && !finalOwnerClient.isConnected() && heap_caps_check_integrity_all(true);
      Serial.printf(
        "[CLIENT] BLEStream final owner callback clean=%d connects=%lu disconnects=%lu\n", (int)finalOwnerClean, (unsigned long)finalOwnerConnects.load(),
        (unsigned long)finalOwnerDisconnects.load()
      );
      finalOwnerClient.end();
      stream_ok = stream_ok && finalOwnerClean;
    }
    if (stream_ok) {
      Serial.println("[CLIENT] Status: blestream done");
    } else {
      Serial.println("[CLIENT] BLEStream case FAILED");
    }
    (void)BLE.setMTU(streamPreviousMtu);
  }

  // ===== Case 14: L2CAP CoC =====
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseL2capCoc(const char *args) {
  (void)args;
  // Case 14: l2cap_coc
  // Standalone, bring up the client stack and learn the server address first.
  if (!findGattServer()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    bool l2cap_supported = false;
#if BLE_L2CAP_SUPPORTED
    l2cap_supported = true;
    BTStatus s = BTStatus::Fail;
    BLEClient l2capClient = BLE.createClient();
    installClientCallbacks(l2capClient);
    for (int attempt = 0; attempt < 6 && !s; attempt++) {
      s = l2capClient.connect(targetAddr);
      if (!s) {
        delay(250);
      }
    }
    if (!s) {
      Serial.printf("[CLIENT] L2CAP connect FAILED: %s\n", s.toString());
    } else {
      Serial.println("[CLIENT] L2CAP init OK");
      BLEL2CAPChannel channel = BLE.connectL2CAP(l2capClient.getHandle(), 0x0080, 128);
      if (!channel || !channel.isConnected()) {
        Serial.println("[CLIENT] L2CAP open FAILED");
      } else {
        volatile bool dataReceived = false;
        String l2capRx;
        channel.onData([&](BLEL2CAPChannel ch, const uint8_t *data, size_t len) {
          l2capRx = String((const char *)data, len);
          dataReceived = true;
        });

        Serial.println("[CLIENT] L2CAP channel connected");
        const char *payload = "L2CAP_PING";
        s = channel.write((const uint8_t *)payload, strlen(payload));
        if (s) {
          Serial.println("[CLIENT] L2CAP sent");
        } else {
          Serial.printf("[CLIENT] L2CAP write FAILED: %s\n", s.toString());
        }

        unsigned long rxStart = millis();
        while (!dataReceived && (millis() - rxStart < 10000)) {
          delay(20);
        }
        if (dataReceived) {
          Serial.printf("[CLIENT] L2CAP received: %s\n", l2capRx.c_str());
          if (l2capRx == "L2CAP_OK") {
            Serial.println("[CLIENT] Status: l2cap done");
          }
        } else {
          Serial.println("[CLIENT] L2CAP receive timeout");
        }
        channel.disconnect();
      }
      l2capClient.disconnect();
    }
#endif
    if (!l2cap_supported) {
      Serial.println("[CLIENT] L2CAP not supported, skipping");
    }
  }

  // ===== Case 15: Client-side introspection + fail-closed permissions =====
  // Exercises API surface that previous cases didn't touch:
  //   * BLEClient::getServices() / BLERemoteService::getCharacteristics()
  //   * BLEClient::getRSSI()
  //   * BLERemoteCharacteristic::can{Read,Write,WriteNoResponse,Notify,Indicate}()
  //   * BLERemoteCharacteristic::getDescriptors() / getDescriptor() / getHandle()
  // And verifies the new properties/permissions validation end-to-end: a char
  // declared as Read|Write with only Read permission must be advertised
  // without the Write property (fail-closed masking) and must reject writes.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseIntrospectionAndPermissions(const char *args) {
  (void)args;
  // Case 15: introspection_and_permissions
  // Standalone, bring up the client stack and learn the server address first.
  if (!findGattServer()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    // Reconnect with a fresh client: l2cap_coc's client was disposed. Retry a
    // few times: right after the L2CAP teardown the peer may still be finishing
    // its disconnect / re-advertise cycle, so the first attempt can bounce.
    BLEClient ic = BLE.createClient();
    installClientCallbacks(ic);
    BTStatus s = BTStatus::Fail;
    for (int attempt = 0; attempt < 5; attempt++) {
      s = ic.connect(targetAddr);
      if (s) {
        break;
      }
      delay(500);
    }
    if (!s) {
      Serial.printf("[CLIENT] Introspect connect FAILED: %s\n", s.toString());
    } else {
      Serial.println("[CLIENT] Reconnected for introspection");

      int8_t rssi = ic.getRSSI();
      Serial.printf("[CLIENT] RSSI: %d\n", (int)rssi);

      // Call the aggregate getters first. The library auto-discovers when the
      // cache is empty, so both backends now behave symmetrically with the
      // targeted getService()/getCharacteristic() calls below.
      auto services = ic.getServices();
      Serial.printf("[CLIENT] Service count: %u\n", (unsigned)services.size());

      BLERemoteService isvc = ic.getService(serviceUUID);
      if (!isvc) {
        Serial.println("[CLIENT] Introspect service not found");
      } else {
        auto chars = isvc.getCharacteristics();
        Serial.printf("[CLIENT] Characteristic count: %u\n", (unsigned)chars.size());

        auto rw = isvc.getCharacteristic(rwCharUUID);
        auto nt = isvc.getCharacteristic(notifyCharUUID);
        auto ind = isvc.getCharacteristic(indicateCharUUID);
        auto wn = isvc.getCharacteristic(writeNrCharUUID);
        auto fc = isvc.getCharacteristic(permFailClosedCharUUID);

        // Property introspection: verifies both backends expose the right
        // property bits to the peer (after fail-closed masking).
        Serial.printf(
          "[CLIENT] RW: canRead=%d canWrite=%d canNotify=%d canIndicate=%d\n", (int)rw.canRead(), (int)rw.canWrite(), (int)rw.canNotify(), (int)rw.canIndicate()
        );
        Serial.printf("[CLIENT] Notify: canNotify=%d canIndicate=%d canRead=%d\n", (int)nt.canNotify(), (int)nt.canIndicate(), (int)nt.canRead());
        Serial.printf("[CLIENT] Indicate: canIndicate=%d canNotify=%d canRead=%d\n", (int)ind.canIndicate(), (int)ind.canNotify(), (int)ind.canRead());
        Serial.printf("[CLIENT] WriteNR: canWriteNoResponse=%d canWrite=%d\n", (int)wn.canWriteNoResponse(), (int)wn.canWrite());

        // Exercise the aggregate descriptor getter FIRST (no prior targeted
        // getDescriptor() call) to confirm it auto-discovers on both backends
        // and stays strictly within each characteristic's handle range.
        auto rwDescriptors = rw.getDescriptors();
        BTStatus rwSubNoCccd = rw.subscribe(BLESubscription::Notify, nullptr);
        BTStatus rwUnsubNoCccd = rw.unsubscribe();
        Serial.printf(
          "[CLIENT] RW descriptor count: %u noCccdNotFound=%d\n", (unsigned)rwDescriptors.size(),
          (int)(rwSubNoCccd == BTStatus::NotFound && rwUnsubNoCccd == BTStatus::NotFound)
        );
        auto ntDescriptors = nt.getDescriptors();
        Serial.printf("[CLIENT] Notify descriptor count: %u\n", (unsigned)ntDescriptors.size());
        auto cccd = nt.getDescriptor(BLEUUID(static_cast<uint16_t>(0x2902)));
        Serial.printf("[CLIENT] Notify CCCD found: %d\n", (int)(bool)cccd);
        auto dualRemote = isvc.getCharacteristic(dualCharUUID);
        auto dualDescriptors = dualRemote ? dualRemote.getDescriptors() : std::vector<BLERemoteDescriptor>{};
        auto dualUd = dualRemote ? dualRemote.getDescriptor(BLEUUID(static_cast<uint16_t>(0x2901))) : BLERemoteDescriptor();
        Serial.printf("[CLIENT] Dual descriptor count: %u userDesc=%s\n", (unsigned)dualDescriptors.size(), dualUd ? dualUd.readValue().c_str() : "none");

        // Fail-closed test: char declares Read|Write but only has Read
        // permission. The backend must strip the Write property bit, so:
        //   - canRead()  -> true, canWrite() -> false
        //   - readValue() succeeds and returns "ro_data"
        //   - writeValue() returns a failure status (server rejects at ATT)
        if (!fc) {
          Serial.println("[CLIENT] FailClosed char not found");
        } else {
          Serial.printf("[CLIENT] FailClosed: canRead=%d canWrite=%d\n", (int)fc.canRead(), (int)fc.canWrite());
          String roVal = fc.readValue();
          Serial.printf("[CLIENT] FailClosed read: %s\n", roVal.c_str());
          BTStatus ws = fc.writeValue("should_fail");
          if (!ws) {
            Serial.printf("[CLIENT] FailClosed write rejected: %s\n", ws.toString());
          } else {
            Serial.println("[CLIENT] FailClosed write UNEXPECTEDLY succeeded");
          }
        }

        // Runtime enforcement of descriptor permissions. On DESC_CHAR the
        // server registers a custom-UUID descriptor with Read-only perms.
        // Expected behavior on both backends:
        //   - getDescriptor() finds it,
        //   - readValue() returns "ro_desc_val",
        //   - writeValue() fails at the ATT layer.
        // Previously Bluedroid hardcoded READ|WRITE for every descriptor,
        // silently ignoring the declared permissions: this write would
        // succeed. The new permToEsp()-based path must reject it.
        auto descChrRemote = isvc.getCharacteristic(descCharUUID);
        if (!descChrRemote) {
          Serial.println("[CLIENT] DescPerm descChr not found");
        } else {
          auto roDesc = descChrRemote.getDescriptor(descReadOnlyUUID);
          if (!roDesc) {
            Serial.println("[CLIENT] DescPerm RO descriptor not found");
          } else {
            Serial.println("[CLIENT] DescPerm RO descriptor found");
            String rv = roDesc.readValue();
            Serial.printf("[CLIENT] DescPerm RO read: %s\n", rv.c_str());
            BTStatus dws = roDesc.writeValue("nope");
            if (!dws) {
              Serial.printf("[CLIENT] DescPerm RO write rejected: %s\n", dws.toString());
            } else {
              Serial.println("[CLIENT] DescPerm RO write UNEXPECTEDLY succeeded");
            }
          }
        }
      }
      ic.disconnect();
      delay(500);
    }
    Serial.println("[CLIENT] Introspection done");
  }

  // ===========================================================================
  // Case 16: Connection info + MTU/conn-params callbacks
  // ===========================================================================
  // Reconnect with a fresh client, force an MTU renegotiation by calling
  // setMTU before connect, trigger a conn-params update request through
  // BLEClient::updateConnParams, then sample both the client-side callback
  // state (via the globals set from installClientCallbacks()) and the
  // full BLEConnInfo introspection surface.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseConninfoAndParams(const char *args) {
  (void)args;
  // Case 16: conninfo_and_params
  // Standalone, bring up the client stack and learn the server address first.
  if (!findGattServer()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    clientMtuChanged = false;
    clientMtuLast = 0;
    clientConnParamsUpdated = false;
    // Reset ordering guard BEFORE connect: onConnect fires during connect(),
    // so clientConnectFired must start false to prove the callback order.
    clientConnectFired = false;
    clientMtuAfterConnect = false;

    BLEClient pc = BLE.createClient();
    installClientCallbacks(pc);
    pc.setMTU(247);  // non-default to force MTU exchange on connect
    BTStatus s = pc.connect(targetAddr);
    if (!s) {
      Serial.printf("[CLIENT] conninfo_and_params connect FAILED: %s\n", s.toString());
    } else {
      Serial.println("[CLIENT] conninfo_and_params connected");
      BLEConnInfo c = pc.getConnInfo();
      uint16_t mtu = pc.getMTU();
      BTAddress peer = pc.getPeerAddress();
      uint16_t h = pc.getHandle();
      Serial.printf("[CLIENT] ConnInfo handle=%u mtu=%u clientMtu=%u\n", (unsigned)c.getHandle(), (unsigned)c.getMTU(), (unsigned)mtu);
      Serial.printf("[CLIENT] ConnInfo peerAddr=%s handle=%u\n", peer.toString().c_str(), (unsigned)h);
      Serial.printf(
        "[CLIENT] ConnInfo sec enc=%d auth=%d bond=%d keySize=%u\n", (int)c.isEncrypted(), (int)c.isAuthenticated(), (int)c.isBonded(),
        (unsigned)c.getSecurityKeySize()
      );
      Serial.printf("[CLIENT] ConnInfo role central=%d peripheral=%d\n", (int)c.isCentral(), (int)c.isPeripheral());
      Serial.printf(
        "[CLIENT] ConnInfo params interval=%u latency=%u timeout=%u\n", (unsigned)c.getInterval(), (unsigned)c.getLatency(), (unsigned)c.getSupervisionTimeout()
      );
      Serial.printf("[CLIENT] ConnInfo phy tx=%u rx=%u\n", (unsigned)c.getTxPhy(), (unsigned)c.getRxPhy());
      Serial.printf("[CLIENT] ConnInfo rssi=%d\n", (int)c.getRSSI());

      // Trigger a conn-params update so the server's onConnParamsUpdate
      // callback has something to fire on. Use a noticeably different
      // interval so both sides see a real change.
      BLEConnParams np;
      np.minInterval = 24;  // 30 ms
      np.maxInterval = 40;  // 50 ms
      np.latency = 0;
      np.timeout = 400;  // 4 s
      BTStatus us = pc.updateConnParams(np);
      Serial.printf("[CLIENT] UpdateConnParams ok=%d\n", (int)(bool)us);
      // Allow the controller to apply the new params, then give the ATT MTU
      // exchange time to complete: Bluedroid serializes it behind the automatic
      // service discovery, so CFG_MTU can land seconds after the link is up.
      delay(2500);
      unsigned long mtuWait = millis();
      while (!clientMtuChanged && (millis() - mtuWait) < 8000) {
        delay(50);
      }

      Serial.printf("[CLIENT] MtuChanged seen=%d last=%u\n", (int)clientMtuChanged, (unsigned)clientMtuLast);
      // Ordering contract: when the MTU callback fired, onConnect must already
      // have fired (afterConnect=1). afterConnect=0 with mtuSeen=1 signals the
      // regression this test guards against.
      Serial.printf("[CLIENT] MtuOrder afterConnect=%d mtuSeen=%d\n", (int)clientMtuAfterConnect, (int)clientMtuChanged);

      // PAST receive must accept the same public connection handle on both
      // stacks and reject an unknown one consistently.
#if BLE_PAST_SUPPORTED
      BLEScan pastScan = BLE.getScan();
      BTStatus pastArm = pastScan.receivePeriodicSync(pc.getHandle());
      BTStatus pastBogus = pastScan.receivePeriodicSync(0xFFFF);
      BTStatus pastCancel = pastScan.stopPeriodicSyncReceive(pc.getHandle());
      Serial.printf("[CLIENT] conninfo_and_params past supported=1 arm=%d bogus=%d cancel=%d\n", (int)(bool)pastArm, (int)(bool)pastBogus, (int)(bool)pastCancel);
#else
      Serial.println("[CLIENT] conninfo_and_params past supported=0");
#endif

      // Connection lookup: address -> handle(s) -> info, with a bogus address
      // rejected and a stale entry removed after disconnect.
      BTAddress lookupPeer = pc.getPeerAddress();
      uint16_t byAddr = BLE.getConnHandle(lookupPeer);
      std::vector<uint16_t> byAddrHandles = BLE.getConnHandles(lookupPeer);
      BLEConnInfo byAddrInfo = BLE.getConnInfo(lookupPeer);
      bool lookupInfoOk = (bool)byAddrInfo && byAddrInfo.getHandle() == pc.getHandle();
      bool lookupVolatileOk = byAddrInfo.getRSSI() == 0 && byAddrInfo.getTxPhy() == BLEPhy::PHY_1M && byAddrInfo.getRxPhy() == BLEPhy::PHY_1M;
      std::vector<BLEConnInfo> byAddrConns = BLE.getConnections(lookupPeer);
      bool connsOk = false;
      for (const auto &ci : byAddrConns) {
        if (ci.getHandle() == pc.getHandle() && ci.isCentral()) {
          connsOk = true;
        }
      }
      BTAddress bogusPeer("00:00:00:00:00:01");
      bool bogusOk = BLE.getConnHandle(bogusPeer) == 0xFFFF && BLE.getConnHandles(bogusPeer).empty() && BLE.getConnections(bogusPeer).empty()
                     && !(bool)BLE.getConnInfo(bogusPeer);
      Serial.printf(
        "[CLIENT] conninfo_and_params lookup byAddr=%d handles=%u info=%d volatile=%d conns=%u connsOk=%d bogus=%d\n", (int)(byAddr == pc.getHandle()),
        (unsigned)byAddrHandles.size(), (int)lookupInfoOk, (int)lookupVolatileOk, (unsigned)byAddrConns.size(), (int)connsOk, (int)bogusOk
      );

#if BLE_PAST_SUPPORTED
      // Role-aware PAST overload: uses the descriptor address, so a client/
      // server handle collision cannot select the wrong link.
      BLEScan infoScan = BLE.getScan();
      BTStatus pastInfoArm = infoScan.receivePeriodicSync(byAddrInfo);
      BTStatus pastInfoStop = infoScan.stopPeriodicSyncReceive(byAddrInfo);
      Serial.printf("[CLIENT] conninfo_and_params pastInfo arm=%d stop=%d\n", (int)(bool)pastInfoArm, (int)(bool)pastInfoStop);
#else
      Serial.println("[CLIENT] conninfo_and_params pastInfo supported=0");
#endif

      pc.disconnect();
      delay(1000);
      bool staleGone = BLE.getConnHandle(lookupPeer) == 0xFFFF && BLE.getConnHandles(lookupPeer).empty();
      Serial.printf("[CLIENT] conninfo_and_params lookup staleGone=%d\n", (int)staleGone);
      BLE.setMTU(512);
      delay(1000);

      // Peer-initiated ATT MTU exchange before CONNECT (issue #13104).
      // NimBLE delivers BLE_GAP_EVENT_CONNECT only after the LL feature/version
      // reads, so a peer can finish the MTU exchange first. The library must
      // still connect and must not lose onMtuChanged (replayed after onConnect).
      // On NimBLE the hook reproduces that flag/ordering deterministically. On
      // Bluedroid the equivalent worst case is the MTU request failing to start
      // (for example because the peer got there first): connect() must still
      // succeed even though no onMtuChanged can follow.
      clientMtuChanged = false;
      clientMtuLast = 0;
      clientConnectFired = false;
      clientMtuAfterConnect = false;
      const char *pmMode = "no-hooks";
#if BLE_VALIDATION_HOOKS && BLE_NIMBLE
      BLEHooks.client.injectPeerMtuBeforeConnect.store(true, std::memory_order_release);
      pmMode = "nimble";
#elif BLE_VALIDATION_HOOKS && BLE_BLUEDROID
      BLEHooks.client.injectMtuSendFailure.store(true, std::memory_order_release);
      pmMode = "bluedroid-mtu-fail";
#endif
      BLEClient mc = BLE.createClient();
      installClientCallbacks(mc);
      mc.setMTU(247);
      BTStatus ms = mc.connect(targetAddr);
#if BLE_NIMBLE
      unsigned long pmDeadline = millis() + 3000;
      while (ms && mc.getMTU() != 247 && millis() < pmDeadline) {
        delay(20);
      }
#endif
#if BLE_VALIDATION_HOOKS
      BLEHooks.client.injectPeerMtuBeforeConnect.store(false, std::memory_order_release);
      BLEHooks.client.injectMtuSendFailure.store(false, std::memory_order_release);
#endif
      bool serviceOk = false;
      if (ms) {
        serviceOk = (bool)mc.getService(serviceUUID);
      }
      Serial.printf(
        "[CLIENT] conninfo_and_params peerMtuFirst mode=%s connect=%d service=%d mtu=%u seen=%d order=%d\n", pmMode, (int)(bool)ms, (int)serviceOk, (unsigned)mc.getMTU(),
        (int)clientMtuChanged, (int)clientMtuAfterConnect
      );
      if (ms) {
        mc.disconnect();
      }
      delay(500);
      BLE.setMTU(512);
      delay(500);
    }
    Serial.println("[CLIENT] conninfo_and_params done");
  }

  // ===========================================================================
  // Case 17: Address types: API surface + connection roundtrip per type
  // ===========================================================================
  // (a) Call BLE.setOwnAddressType with every BTAddress::Type enum value.
  // (b) For each type the server rebuilds advertising with, scan for the
  //     per-type tagged name "T17_<TypeName>_<serverName>", connect, sample
  //     the peer's BTAddress::Type, and disconnect. This is the real
  //     end-to-end verification that BTAddress::Type propagates through
  //     both the adv PDU and the connection establishment path.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseAddressTypes(const char *args) {
  (void)args;
  // Case 17: address_types
  // Standalone, bring up the client stack and learn the server address first.
  if (!findGattServer()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    BTAddress self = BLE.getAddress();
    Serial.printf("[CLIENT] OwnAddress addr=%s type=%u\n", self.toString().c_str(), (unsigned)self.type());

    // (a) API-surface coverage.
    BTStatus s1 = BLE.setOwnAddressType(BTAddress::Public);
    Serial.printf("[CLIENT] setOwnAddressType(Public) ok=%d\n", (int)(bool)s1);
    BTStatus s2 = BLE.setOwnAddressType(BTAddress::Random);
    Serial.printf("[CLIENT] setOwnAddressType(Random) ok=%d\n", (int)(bool)s2);
    BTStatus s3 = BLE.setOwnAddressType(BTAddress::PublicID);
    Serial.printf("[CLIENT] setOwnAddressType(PublicID) ok=%d\n", (int)(bool)s3);
    BTStatus s4 = BLE.setOwnAddressType(BTAddress::RandomID);
    Serial.printf("[CLIENT] setOwnAddressType(RandomID) ok=%d\n", (int)(bool)s4);
    (void)BLE.setOwnAddressType(self.type());

    // (b) Connection roundtrip per type. The server cycles through Public
    //     and Random, each tagged by a per-type name in the scan response.
    struct TypeSpec {
      const char *name;
    };
    const TypeSpec types[] = {{"Public"}, {"Random"}};
    for (const auto &ts : types) {
      String hitName = String("T17_") + ts.name + "_" + targetName;

      BLEScan scn = BLE.getScan();
      scn.resetCallbacks();
      scn.clearResults();
      scn.setActiveScan(true);  // need scan-response parsing to see the tag
      scn.setFilterDuplicates(false);
      BTAddress hitAddr;
      uint8_t hitType = 0xFF;
      bool hit = false;
      unsigned long deadline = millis() + 10000;
      while (!hit && millis() < deadline) {
        BLEScan::Results res = scn.startBlocking(3000);
        for (const auto &dev : res) {
          BLEAdvertisedDevice d = dev;
          if (d.getName() == hitName) {
            hitAddr = d.getAddress();
            hitType = (uint8_t)d.getAddressType();
            hit = true;
            break;
          }
        }
        scn.clearResults();
      }
      Serial.printf("[CLIENT] address_types scan type=%s hit=%d advType=%u\n", ts.name, (int)hit, (unsigned)hitType);

      if (!hit) {
        continue;
      }

      BLEClient tc = BLE.createClient();
      installClientCallbacks(tc);
      BTStatus cs = tc.connect(hitAddr);
      Serial.printf("[CLIENT] address_types connect type=%s ok=%d\n", ts.name, (int)(bool)cs);
      if (cs) {
        BTAddress peer = tc.getPeerAddress();
        Serial.printf("[CLIENT] address_types peer type=%s addr=%s connType=%u\n", ts.name, peer.toString().c_str(), (unsigned)peer.type());
        tc.disconnect();
        delay(800);
      }
    }

    Serial.println("[CLIENT] address_types done");
  }

  // ===========================================================================
  // Case 18: Authorization flow
  // ===========================================================================
  // The AUTHZ char has ReadAuthorized|WriteAuthorized. Every access traps
  // through BLESecurity::onAuthorization on the server. The handler:
  //   - always approves reads,
  //   - approves writes with payload "OK",
  //   - denies writes with any other payload.
  // We exercise all three branches and assert the expected statuses.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseAuthorization(const char *args) {
  (void)args;
  // Case 18: authorization
  {
    // Case 17 cycled own-address type on the server, so targetAddr is no
    // longer guaranteed to match the current adv. Re-scan by name.
    {
      BLEScan scn = BLE.getScan();
      scn.resetCallbacks();
      scn.clearResults();
      scn.setActiveScan(true);
      scn.setFilterDuplicates(false);
      unsigned long deadline = millis() + 6000;
      while (millis() < deadline) {
        BLEScan::Results res = scn.startBlocking(2000);
        bool found = false;
        for (const auto &dev : res) {
          BLEAdvertisedDevice d = dev;
          if (d.getName() == targetName) {
            targetAddr = d.getAddress();
            found = true;
            break;
          }
        }
        scn.clearResults();
        if (found) {
          break;
        }
      }
    }
    BLEClient ac = BLE.createClient();
    installClientCallbacks(ac);
    BTStatus s = ac.connect(targetAddr);
    if (!s) {
      Serial.printf("[CLIENT] authorization connect FAILED: %s\n", s.toString());
    } else {
      Serial.println("[CLIENT] authorization connected");
      BLERemoteService as = ac.getService(serviceUUID);
      BLERemoteCharacteristic ach = as.getCharacteristic(authzCharUUID);
      if (!ach) {
        Serial.println("[CLIENT] Authz char not found");
      } else {
        String rv = ach.readValue();
        Serial.printf("[CLIENT] Authz read: %s\n", rv.c_str());
        BTStatus wok = ach.writeValue(String("OK"));
        Serial.printf("[CLIENT] Authz write OK status: %d\n", (int)(bool)wok);
        delay(200);
        BTStatus wno = ach.writeValue(String("NO"));
        Serial.printf("[CLIENT] Authz write NO status: %d\n", (int)(bool)wno);
        delay(200);
        // Readback should return the last APPROVED value ("OK"), not "NO".
        String rb = ach.readValue();
        Serial.printf("[CLIENT] Authz readback: %s\n", rb.c_str());
      }
      ac.disconnect();
      delay(500);
    }
    Serial.println("[CLIENT] authorization done");
  }

  // ===========================================================================
  // Case 19: Encrypted-permission enforcement (post-pair positive control)
  // ===========================================================================
  // Link has been paired since security. The bond persists in NVS across
  // disconnects. The encrypted char should be readable + writable and
  // BLEConnInfo should report encrypted=1 bonded=1 (authenticated=1 when
  // MITM was used by security).
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseEncryptedPermEnforcement(const char *args) {
  (void)args;
  // Case 19: encrypted_perm_enforcement
  // Standalone, create the bond that security used to leave behind.
  if (!establishBondClient()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    // Refresh the server's address in case earlier cases rotated it.
    {
      BLEScan scn = BLE.getScan();
      scn.resetCallbacks();
      scn.clearResults();
      scn.setActiveScan(true);
      scn.setFilterDuplicates(false);
      unsigned long deadline = millis() + 6000;
      while (millis() < deadline) {
        BLEScan::Results res = scn.startBlocking(2000);
        bool found = false;
        for (const auto &dev : res) {
          BLEAdvertisedDevice d = dev;
          if (d.getName() == targetName) {
            targetAddr = d.getAddress();
            found = true;
            break;
          }
        }
        scn.clearResults();
        if (found) {
          break;
        }
      }
    }
    BLEClient ec = BLE.createClient();
    installClientCallbacks(ec);
    BTStatus s = ec.connect(targetAddr);
    if (!s) {
      Serial.printf("[CLIENT] encrypted_perm_enforcement connect FAILED: %s\n", s.toString());
    } else {
      Serial.println("[CLIENT] encrypted_perm_enforcement connected");
      BLERemoteService es = ec.getService(serviceUUID);
      BLERemoteCharacteristic ech = es.getCharacteristic(encryptedCharUUID);
      String rv = ech.readValue();
      Serial.printf("[CLIENT] Enc read: %s\n", rv.c_str());
      BTStatus ws = ech.writeValue(String("enc_ok"));
      Serial.printf("[CLIENT] Enc write ok=%d\n", (int)(bool)ws);
      delay(200);
      BLEConnInfo c = ec.getConnInfo();
      Serial.printf("[CLIENT] encrypted_perm_enforcement sec enc=%d auth=%d bond=%d\n", (int)c.isEncrypted(), (int)c.isAuthenticated(), (int)c.isBonded());
      ec.disconnect();
      delay(500);
    }
    Serial.println("[CLIENT] encrypted_perm_enforcement done");
  }

  // ===========================================================================
  // Case 20: Advertisement data builders + scan tuning
  // ===========================================================================
  // The server rebuilds its advertisement with every BLEAdvertisementData
  // setter. Configure a passive scan with custom interval/window and duplicate
  // filtering, run startBlocking so we can iterate getResults(), and assert
  // that every parser getter returns the server's advertised value.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseAdvDataAndScan(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 20: adv_data_and_scan
  {
    BLEScan scn = BLE.getScan();
    // A lingering background scan from earlier cases will steal radio
    // time and drop scan responses. Make sure the radio is quiet before
    // we start the measurement window.
    scn.stop();
    scn.resetCallbacks();
    scn.clearResults();
    scn.setActiveScan(true);  // need scan response for short-name
    // Changed same-length primary and scan-response payloads must still replace
    // the cache while byte-identical reports remain filtered.
    scn.setFilterDuplicates(true);
    scn.setInterval(160);  // 100 ms
    scn.setWindow(96);     // 60 ms
    bool sawAdv = false;
    String wantName = String("ADV_") + targetName;
    std::atomic<bool> sawInitialPrimary{false};
    std::atomic<bool> sawRefreshedPrimary{false};
    std::atomic<bool> sawInitialScanRsp{false};
    std::atomic<bool> sawRefreshedScanRsp{false};
    std::atomic<uint32_t> targetReports{0};
    std::atomic<bool> refreshRequested{false};
    // Open the server's refresh gate as soon as this scan has both halves of the
    // initial advertisement, so the refreshed payload is radiated while the
    // scan is still running instead of after a fixed wall-clock delay.
    auto requestRefresh = [&]() {
      if (!refreshRequested.exchange(true)) {
        Serial.println("ADV_REFRESH_GO");
      }
    };
    scn.onResult([&](BLEAdvertisedDevice dev) {
      if (dev.getName() != wantName) {
        return;
      }
      targetReports.fetch_add(1, std::memory_order_relaxed);
      String hex = dev.getManufacturerDataString();
      if (hex == "e502455350") {
        sawInitialPrimary = true;
      } else if (hex == "e5024e4557") {
        sawRefreshedPrimary = true;
      }
      size_t svcLen = 0;
      const uint8_t *svcData = dev.getServiceData(0, &svcLen);
      if (svcData && svcLen == 2 && svcData[0] == 0xAB && svcData[1] == 0xCD) {
        sawInitialScanRsp = true;
      } else if (svcData && svcLen == 2 && svcData[0] == 'N' && svcData[1] == 'R') {
        sawRefreshedScanRsp = true;
      }
      if (sawInitialPrimary.load() && sawInitialScanRsp.load()) {
        requestRefresh();
      }
    });
    auto findTarget = [&](BLEScan::Results &results, BLEAdvertisedDevice &out) -> bool {
      for (const auto &dev : results) {
        String n = dev.getName();
        Serial.printf(
          "[CLIENT] adv_data_and_scan seen name=\"%s\" addr=%s payloadLen=%u\n", n.c_str(), dev.getAddress().toString().c_str(), (unsigned)dev.getPayloadLength()
        );
        if (n == wantName) {
          out = dev;
          return true;
        }
      }
      return false;
    };

    BLEAdvertisedDevice d;
    BLEScan::Results results = scn.startBlocking(8000);
    // The refreshed payload was requested from the scan callback, so it was
    // radiated inside this window. Always release the server's next gate.
    Serial.printf("[CLIENT] adv_data_and_scan results=%u isScanning=%d want=%s\n", (unsigned)results.size(), (int)scn.isScanning(), wantName.c_str());
    const BLEScan &constScan = scn;
    Serial.printf("[CLIENT] adv_data_and_scan cached results=%u\n", (unsigned)constScan.getResults().size());
    sawAdv = findTarget(results, d);
    if (!sawRefreshedScanRsp.load()) {
      // The cache must replace a fresh scan response. If this window simply
      // never received one, let the server re-radiate the same payload once
      // before blaming the cache.
      Serial.println("ADV_REFRESH_AGAIN");
      scn.clearResults();
      results = scn.startBlocking(4000);
      Serial.printf("[CLIENT] adv_data_and_scan refreshAgain results=%u\n", (unsigned)results.size());
      if (!sawAdv) {
        BLEAdvertisedDevice again;
        if (findTarget(results, again)) {
          d = again;
          sawAdv = true;
        }
      }
    }
    Serial.println("ADV_REFRESH_DONE");
    Serial.printf("[CLIENT] adv_data_and_scan primaryRefresh initial=%d refreshed=%d\n", (int)sawInitialPrimary.load(), (int)sawRefreshedPrimary.load());
    Serial.printf("[CLIENT] adv_data_and_scan scanRspRefresh initial=%d refreshed=%d\n", (int)sawInitialScanRsp.load(), (int)sawRefreshedScanRsp.load());
    // One retry if we only saw the primary ADV (no scan-response fields yet).
    if (sawAdv && !d.haveManufacturerData()) {
      Serial.println("[CLIENT] adv_data_and_scan retry scan for scan response");
      scn.clearResults();
      results = scn.startBlocking(4000);
      Serial.printf("[CLIENT] adv_data_and_scan retry results=%u\n", (unsigned)results.size());
      BLEAdvertisedDevice retry;
      if (findTarget(results, retry) && retry.getPayloadLength() >= d.getPayloadLength()) {
        d = retry;
      }
    }
    if (sawAdv) {
      Serial.printf("[CLIENT] adv_data_and_scan name=%s rssi=%d txPower=%d\n", d.getName().c_str(), (int)d.getRSSI(), (int)d.getTXPower());
      Serial.printf(
        "[CLIENT] adv_data_and_scan haveName=%d haveRSSI=%d haveTxPow=%d haveAppearance=%d haveMfg=%d haveSvcData=%d haveSvcUUID=%d\n", (int)d.haveName(),
        (int)d.haveRSSI(), (int)d.haveTXPower(), (int)d.haveAppearance(), (int)d.haveManufacturerData(), (int)d.haveServiceData(), (int)d.haveServiceUUID()
      );
      Serial.printf(
        "[CLIENT] adv_data_and_scan appearance=0x%04X addrType=%u connectable=%d legacy=%d\n", (unsigned)d.getAppearance(), (unsigned)d.getAddressType(),
        (int)d.isConnectable(), (int)d.isLegacyAdvertisement()
      );
      Serial.printf("[CLIENT] adv_data_and_scan svcUUIDs=%u first=%s\n", (unsigned)d.getServiceUUIDCount(), d.getServiceUUID(0).toString().c_str());
      // Hex of the whole manufacturer field, company id included: an intact
      // 0x02E5 + "ESP" is "e502455350". Reported verbatim so a corrupted field
      // shows what replaced it instead of only a length mismatch.
      String mfgHex = d.getManufacturerDataString();
      Serial.printf(
        "[CLIENT] adv_data_and_scan mfgCompany=0x%04X mfgLen=%u mfgHex=%s\n", (unsigned)d.getManufacturerCompanyId(), (unsigned)mfgHex.length(), mfgHex.c_str()
      );
      size_t svcLen = 0;
      const uint8_t *svcRaw = d.getServiceData(0, &svcLen);
      BLEUUID svc16((uint16_t)0x180D);
      Serial.printf(
        "[CLIENT] adv_data_and_scan svcDataLen=%u advertisesSvc=%d payloadLen=%u\n", (unsigned)svcLen, (int)d.isAdvertisingService(svc16), (unsigned)d.getPayloadLength()
      );
      (void)svcRaw;
      // Slave Connection Interval Range AD (0x12): parsed directly by
      // BLEAdvertisedDevice::havePreferredParams / getMinPreferred / getMaxPreferred.
      bool havePref = d.havePreferredParams();
      uint16_t prefMin = d.getMinPreferred();
      uint16_t prefMax = d.getMaxPreferred();
      Serial.printf("[CLIENT] adv_data_and_scan prefInterval have=%d min=0x%04X max=0x%04X\n", (int)havePref, (unsigned)prefMin, (unsigned)prefMax);
    }
    // Reported after every parsed field above, in the order the host expects.
    Serial.printf("[CLIENT] adv_data_and_scan primaryRefresh initial=%d refreshed=%d\r\n", (int)sawInitialPrimary.load(), (int)sawRefreshedPrimary.load());
    Serial.printf("[CLIENT] adv_data_and_scan scanRspRefresh initial=%d refreshed=%d\r\n", (int)sawInitialScanRsp.load(), (int)sawRefreshedScanRsp.load());
    uint32_t reportsBeforeClear = targetReports.load(std::memory_order_relaxed);
    scn.clearDuplicateCache();
    BTStatus redispatchStart = scn.start(1200, true);
    unsigned long redispatchDeadline = millis() + 3200;
    while (scn.isScanning() && millis() < redispatchDeadline) {
      delay(10);
    }
    bool duplicateRedispatched = redispatchStart && targetReports.load(std::memory_order_relaxed) > reportsBeforeClear;
    Serial.printf("[CLIENT] adv_data_and_scan duplicateCacheClear redispatched=%d\n", (int)duplicateRedispatched);
    Serial.printf("[CLIENT] adv_data_and_scan sawAdv=%d\n", (int)sawAdv);

    // Second scan: server switches to OSZ_<name>, whose scan response holds only
    // malformed AD structures: truncated UUID lists and a zero-length terminator
    // shadowing a well-formed manufacturer AD. None may reach the parsed fields.
    // Ask the server to switch first: starting the scan against the old payload
    // would time out and report -1 for a parser that is actually correct.
    Serial.println("ADV_OSZ_GO");
    (void)waitHostToken("ADV_OSZ_START", 120000, doneSeen);
    Serial.println("ADV_OSZ_READY");
    scn.stop();
    scn.clearResults();
    String oszWant = String("OSZ_") + targetName;
    BLEScan::Results oszResults = scn.startBlocking(8000);
    int terminatorHidMfg = -1;
    int parseMalformedUuids = -1;
    for (const auto &dev : oszResults) {
      BLEAdvertisedDevice d = dev;
      if (d.getName() == oszWant) {
        // The well-formed manufacturer AD sits behind a zero-length terminator,
        // so it may only surface if the terminator was ignored.
        terminatorHidMfg = d.haveManufacturerData() ? 0 : 1;
        // The scan response carries three truncated UUID lists and the primary
        // advertisement carries none, so a parser that neither rounds a partial
        // UUID up into a whole one nor walks past the terminator ends up with no
        // service UUID at all.
        parseMalformedUuids = (d.getServiceUUIDCount() == 0) ? 1 : 0;
        Serial.printf(
          "[CLIENT] adv_data_and_scan malformedAd name=%s haveMfg=%d svcCount=%u payloadLen=%u\n", d.getName().c_str(), (int)d.haveManufacturerData(),
          (unsigned)d.getServiceUUIDCount(), (unsigned)d.getPayloadLength()
        );
        break;
      }
    }
    Serial.printf("[CLIENT] adv_data_and_scan terminatorHidMfg=%d malformedUuidsRejected=%d\n", terminatorHidMfg, parseMalformedUuids);

    scn.clearResults();
    scn.resetCallbacks();
    scn.setActiveScan(true);
    Serial.println("[CLIENT] adv_data_and_scan done");
  }

  // ===========================================================================
  // Case 21: Beacon / Eddystone build + parse
  // ===========================================================================
  // Server rotates iBeacon, URL, encrypted eTLM, then plaintext TLM payloads.
  // We rely on BLEAdvertisedDevice::getFrameType() to route
  // each hit to the matching parser. The payload accessors below (mfgData,
  // serviceData) return the same structures the classifier inspected so we
  // don't need to redo any AD parsing.
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseBeaconAndEddystone(const char *args) {
  (void)args;
  // Case 21: beacon_and_eddystone
  {
    bool sawIBeacon = false, sawEddyUrl = false, sawEddyTlm = false, rejectedEncryptedTlm = false;
    int eddy01Frame = -1;
    BLEScan scn = BLE.getScan();
    scn.resetCallbacks();
    scn.setActiveScan(false);
    scn.setFilterDuplicates(false);
    unsigned long deadline = millis() + 25000;
    while (millis() < deadline && (!sawIBeacon || !sawEddyUrl || !sawEddyTlm || !rejectedEncryptedTlm || eddy01Frame < 0)) {
      BLEScan::Results res = scn.startBlocking(3000);
      for (const auto &dev : res) {
        BLEAdvertisedDevice d = dev;
        switch (d.getFrameType()) {
          case BLEAdvertisedDevice::IBeacon:
          {
            if (sawIBeacon) {
              break;
            }
            BLEBeacon b;
            if (d.getBeacon(b)) {
              Serial.printf(
                "[CLIENT] beacon_and_eddystone iBeacon major=0x%04X minor=0x%04X power=%d uuid=%s\n", (unsigned)b.getMajor(), (unsigned)b.getMinor(),
                (int)b.getSignalPower(), b.getProximityUUID().toString().c_str()
              );
              sawIBeacon = true;
            }
            break;
          }
          case BLEAdvertisedDevice::EddystoneURL:
          {
            if (sawEddyUrl) {
              break;
            }
            BLEEddystoneURL url;
            if (d.getEddystoneURL(url)) {
              Serial.printf("[CLIENT] beacon_and_eddystone EddyURL url=%s tx=%d\n", url.getURL().c_str(), (int)url.getTxPower());
              sawEddyUrl = true;
            }
            break;
          }
          case BLEAdvertisedDevice::EddystoneTLM:
          {
            if (sawEddyTlm) {
              break;
            }
            BLEEddystoneTLM tlm;
            if (d.getEddystoneTLM(tlm)) {
              Serial.printf(
                "[CLIENT] beacon_and_eddystone EddyTLM volt=%u temp=%d cnt=%lu up=%lu\n", (unsigned)tlm.getBatteryVoltage(), (int)tlm.getTemperature(),
                (unsigned long)tlm.getAdvertisingCount(), (unsigned long)tlm.getUptime()
              );
              sawEddyTlm = true;
            } else {
              rejectedEncryptedTlm = true;
            }
            break;
          }
          default: break;
        }
        const BLEUUID eddy = BLEEddystoneTLM::serviceUUID();
        for (size_t i = 0; i < d.getServiceDataCount(); i++) {
          size_t sdLen = 0;
          const uint8_t *sd = d.getServiceData(i, &sdLen);
          if (d.getServiceDataUUID(i) == eddy && sd && sdLen >= 1 && sd[0] == 0x01) {
            eddy01Frame = static_cast<int>(d.getFrameType());
          }
        }
      }
      scn.clearResults();
    }
    Serial.printf(
      "[CLIENT] beacon_and_eddystone sawIBeacon=%d sawEddyURL=%d sawEddyTLM=%d rejectedEncryptedTLM=%d eddy01Frame=%d\n", (int)sawIBeacon, (int)sawEddyUrl, (int)sawEddyTlm,
      (int)rejectedEncryptedTlm, eddy01Frame
    );
    Serial.println("[CLIENT] beacon_and_eddystone done");
  }

  // ===========================================================================
  // Case 22: Bond + whitelist management
  // ===========================================================================
  // Log bonds, round-trip the whitelist, then (optionally) exercise
  // deleteBond: but keep the bond intact so later cases that rely on
  // encryption still work without triggering an interactive re-pair.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBondAndWhitelist(const char *args) {
  (void)args;
  // Case 22: bond_and_whitelist
  // Standalone, create the bond that security used to leave behind.
  if (!establishBondClient()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    BLESecurity s = BLE.getSecurity();
    s.setInitiatorKeys(BLESecurity::KeyDist::EncKey | BLESecurity::KeyDist::IdKey);
    s.setResponderKeys(BLESecurity::KeyDist::EncKey | BLESecurity::KeyDist::IdKey);
    auto bonds = s.getBondedDevices();
    Serial.printf("[CLIENT] Bond count: %u\n", (unsigned)bonds.size());
    for (size_t i = 0; i < bonds.size() && i < 4; i++) {
      Serial.printf("[CLIENT] Bond[%u]=%s\n", (unsigned)i, bonds[i].toString().c_str());
    }
    BTStatus a = BLE.whiteListAdd(targetAddr);
    bool on = BLE.isOnWhiteList(targetAddr);
    BTStatus r = BLE.whiteListRemove(targetAddr);
    bool after = BLE.isOnWhiteList(targetAddr);
    Serial.printf("[CLIENT] Whitelist add=%d isOn=%d remove=%d after=%d\n", (int)(bool)a, (int)on, (int)(bool)r, (int)after);
    // See server Case 22 for the matching lines: the Python harness
    // cross-checks local(A) == peer(B) and vice versa.
    String localIrkHex = BLE.getLocalIRKString();
    Serial.flush();
    delay(50);
    Serial.printf("[CLIENT] LocalIRK present=%d hex=%s\n", (int)(localIrkHex.length() > 0), localIrkHex.c_str());
    Serial.flush();
    delay(50);
    if (!bonds.empty()) {
      String peerIrkHex = BLE.getPeerIRKString(bonds[0]);
      Serial.printf("[CLIENT] PeerIRK present=%d hex=%s\n", (int)(peerIrkHex.length() > 0), peerIrkHex.c_str());
      Serial.flush();
      delay(50);
    } else {
      Serial.println("[CLIENT] PeerIRK present=0 hex=");
      Serial.flush();
      delay(50);
    }
    Serial.println("[CLIENT] bond_and_whitelist done");
  }

  // ===========================================================================
  // Case 23: Error paths + miscellaneous coverage
  // ===========================================================================
  // Unknown service/char lookups, ops-after-disconnect, connectAsync/cancel,
  // typed readUInt* and readRawData paths, UUID algebra, operator bool,
  // implicit const char* -> BLEUUID at client/remote GATT API boundaries.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseErrorPathsAndMisc(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 23: error_paths_and_misc
  {
    int strPass = 0;
    int strFail = 0;
    auto strCheck = [&](bool ok) {
      if (ok) {
        ++strPass;
      } else {
        ++strFail;
      }
    };
    // Earlier cases (17, 20, 21) have repeatedly torn down adv, rotated
    // own-address type, and rebuilt payloads: any of which can stale the
    // cached targetAddr. Do a short re-scan by name before reconnecting so
    // we pick up the server's current advertised address.
    bool rescanFound = false;
    {
      BLEScan scn = BLE.getScan();
      scn.stop();
      delay(100);
      scn.resetCallbacks();
      scn.clearResults();
      scn.clearDuplicateCache();
      scn.setActiveScan(true);
      scn.setFilterDuplicates(false);
      unsigned long deadline = millis() + 10000;
      while (millis() < deadline) {
        BLEScan::Results res = scn.startBlocking(3000);
        for (const auto &dev : res) {
          BLEAdvertisedDevice d = dev;
          if (d.getName() == targetName) {
            strCheck(d.isAdvertisingService("4fafc201-1fb5-459e-8fcc-c5c9c331914b"));
            targetAddr = d.getAddress();
            rescanFound = true;
            break;
          }
        }
        scn.clearResults();
        if (rescanFound) {
          break;
        }
      }
    }
    Serial.printf("[CLIENT] error_paths_and_misc rescan found=%d addr=%s\n", (int)rescanFound, targetAddr.toString().c_str());
    BLEClient ec = BLE.createClient();
    installClientCallbacks(ec);
    BTStatus cs = ec.connect(targetAddr);
    if (!cs) {
      Serial.printf("[CLIENT] error_paths_and_misc connect FAILED: %s\n", cs.toString());
    } else {
      Serial.println("[CLIENT] error_paths_and_misc connected");
      BLERemoteService unk = ec.getService(unknownSvcUUID);
      Serial.printf("[CLIENT] error_paths_and_misc getService unknown ok=%d\n", (int)(bool)unk);

      BLERemoteService good = ec.getService(serviceUUID);
      BLERemoteCharacteristic unkC = good.getCharacteristic(unknownCharUUID);
      Serial.printf("[CLIENT] error_paths_and_misc getChar unknown ok=%d\n", (int)(bool)unkC);

      strCheck(BLEUUID("180D").bitSize() == 16);
      strCheck(BLEUUID("0000180D").bitSize() == 32);
      constexpr BLEUUID cUuidEmpty;
      constexpr BLEUUID cUuid16 = BLEUUID::from16(0x180D);
      constexpr BLEUUID cUuid128 = BLEUUID::from128(0x6e, 0x40, 0x00, 0x01, 0xb5, 0xa3, 0xf3, 0x93, 0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e);
      static_assert(!cUuidEmpty.isValid());
      static_assert(cUuid16.isValid() && cUuid16.bitSize() == 16);
      static_assert(cUuid128.isValid() && cUuid128.bitSize() == 128);
      strCheck(cUuid16 == BLEUUID(static_cast<uint16_t>(0x180D)) && cUuid16.toUint16() == 0x180D);
      strCheck(cUuid128 == BLEUUID("6e400001-b5a3-f393-e0a9-e50e24dcca9e"));
      BLERemoteService goodStr = ec.getService("4fafc201-1fb5-459e-8fcc-c5c9c331914b");
      strCheck(goodStr && good && goodStr.getUUID() == good.getUUID());
      strCheck(good.getClient() && good.getClient().isConnected());
      BLERemoteDescriptor detachedDesc;
      if (goodStr) {
        BLERemoteCharacteristic rwStr = goodStr.getCharacteristic("beb5483e-36e1-4688-b7f5-ea07361b26a8");
        strCheck(rwStr && rwStr.getUUID() == rwCharUUID);
        strCheck(rwStr.getRemoteService() && rwStr.getRemoteService().getUUID() == goodStr.getUUID());
        String valByClient = ec.getValue("4fafc201-1fb5-459e-8fcc-c5c9c331914b", "beb5483e-36e1-4688-b7f5-ea07361b26a8");
        strCheck(valByClient.length() > 0);
        String valBySvc = goodStr.getValue("beb5483e-36e1-4688-b7f5-ea07361b26a8");
        strCheck(valBySvc.length() > 0);
        BTStatus setByClient = ec.setValue("4fafc201-1fb5-459e-8fcc-c5c9c331914b", "beb5483e-36e1-4688-b7f5-ea07361b26a8", "via_client_set");
        String afterClientSet = ec.getValue("4fafc201-1fb5-459e-8fcc-c5c9c331914b", "beb5483e-36e1-4688-b7f5-ea07361b26a8");
        BTStatus setBySvc = goodStr.setValue("beb5483e-36e1-4688-b7f5-ea07361b26a8", "via_svc_set");
        String afterSvcSet = goodStr.getValue("beb5483e-36e1-4688-b7f5-ea07361b26a8");
        bool clientSetOk = (bool)setByClient && (afterClientSet == "via_client_set");
        bool svcSetOk = (bool)setBySvc && (afterSvcSet == "via_svc_set");
        strCheck(clientSetOk);
        strCheck(svcSetOk);
        Serial.printf("[CLIENT] error_paths_and_misc setValue clientOk=%d svcOk=%d\n", (int)clientSetOk, (int)svcSetOk);
        BLERemoteCharacteristic descStr = goodStr.getCharacteristic("a3c87501-8ed3-4bdf-8a39-a01bebede295");
        if (descStr) {
          BLERemoteDescriptor roStr = descStr.getDescriptor("b5f3e2c1-8a9e-4b7c-9f3d-2e8a5b7c3f91");
          strCheck(static_cast<bool>(roStr));
          strCheck(roStr.getRemoteCharacteristic() && roStr.getRemoteCharacteristic().getUUID() == descStr.getUUID());
          detachedDesc = roStr;
        }
      }

      BLERemoteCharacteristic rwC = good.getCharacteristic(rwCharUUID);
      // Typed reads: any value fits in a uint8, so we just check that
      // the API returns something without crashing.
      uint8_t u8 = rwC.readUInt8();
      uint16_t u16 = rwC.readUInt16();
      uint32_t u32 = rwC.readUInt32();
      float f32 = rwC.readFloat();
      Serial.printf("[CLIENT] error_paths_and_misc typed u8=%u u16=%u u32=%lu f32=%d\n", (unsigned)u8, (unsigned)u16, (unsigned long)u32, (int)f32);

      uint8_t buf[32] = {0};
      size_t rLen = rwC.readValue(buf, sizeof(buf));
      Serial.printf("[CLIENT] error_paths_and_misc readBuf len=%u\n", (unsigned)rLen);
      size_t rawLen = 0;
      const uint8_t *raw = rwC.readRawData(&rawLen);
      Serial.printf("[CLIENT] error_paths_and_misc readRaw len=%u nonNull=%d\n", (unsigned)rawLen, (int)(raw != nullptr));

      // UUID algebra
      BLEUUID ua(static_cast<uint16_t>(0x180D));
      BLEUUID ub(static_cast<uint16_t>(0x180D));
      BLEUUID uc(static_cast<uint16_t>(0x180E));
      Serial.printf("[CLIENT] error_paths_and_misc UUID eq=%d ne=%d lt=%d\n", (int)(ua == ub), (int)(ua != uc), (int)(ua < uc));
      BLEUUID u128 = ua.to128();
      Serial.printf("[CLIENT] error_paths_and_misc UUID bitSize16=%u 128=%u toUint16=0x%04X\n", (unsigned)ua.bitSize(), (unsigned)u128.bitSize(), (unsigned)ua.toUint16());
      BLEUUID ubad;
      Serial.printf("[CLIENT] error_paths_and_misc UUID valid=%d defaultBool=%d\n", (int)ua.isValid(), (int)(bool)ubad);

      // Race cached-value and parent getters against remote-tree teardown. The
      // retained children must keep their cache lock alive without retaining
      // the parent service/client ownership tree.
      struct RemoteReadRace {
        BLERemoteCharacteristic chr;
        BLERemoteDescriptor desc;
        std::atomic<bool> stop{false};
        std::atomic<bool> done{false};
        std::atomic<uint32_t> iterations{0};
      };
      static RemoteReadRace remoteRace;
      remoteRace.chr = rwC;
      remoteRace.desc = detachedDesc;
      remoteRace.stop.store(false, std::memory_order_relaxed);
      remoteRace.done.store(false, std::memory_order_relaxed);
      remoteRace.iterations.store(0, std::memory_order_relaxed);
      bool remoteRaceCreated = xTaskCreate(
                                 [](void *arg) {
                                   auto *race = static_cast<RemoteReadRace *>(arg);
                                   while (!race->stop.load()) {
                                     size_t len = 0;
                                     (void)race->chr.readRawData(&len);
                                     (void)race->chr.getRemoteService();
                                     (void)race->desc.readRawData(&len);
                                     (void)race->desc.getRemoteCharacteristic();
                                     race->iterations.fetch_add(1);
                                     taskYIELD();
                                   }
                                   race->done.store(true, std::memory_order_release);
                                   vTaskDelete(nullptr);
                                 },
                                 "remote-cache", 4096, &remoteRace, 1, nullptr
                               )
                               == pdPASS;
      delay(20);

      // Leave only the client tree owning the parents. Disconnect now destroys
      // those parents while the task above retains and reads only descendants.
      good = BLERemoteService();
      goodStr = BLERemoteService();

      // Disconnect + op-after-disconnect
      ec.disconnect();
      delay(1500);
      remoteRace.stop = true;
      unsigned long remoteRaceDeadline = millis() + 2000;
      while (remoteRaceCreated && !remoteRace.done.load(std::memory_order_acquire) && millis() < remoteRaceDeadline) {
        delay(1);
      }
      bool remoteRaceClean =
        remoteRaceCreated && remoteRace.done.load(std::memory_order_acquire) && remoteRace.iterations.load() > 0 && heap_caps_check_integrity_all(true);
      Serial.printf("[CLIENT] error_paths_and_misc remote cache race clean=%d iterations=%lu\n", (int)remoteRaceClean, (unsigned long)remoteRace.iterations.load());
      strCheck(remoteRaceClean);
      if (remoteRace.done.load(std::memory_order_acquire)) {
        remoteRace.chr = BLERemoteCharacteristic();
        remoteRace.desc = BLERemoteDescriptor();
      }
      Serial.printf("[CLIENT] error_paths_and_misc postDisc isConnected=%d\n", (int)ec.isConnected());
      // Disconnect must recursively detach externally retained descendants
      // immediately. Dropping the retained service handles must not be what
      // finally clears child-to-parent navigation.
      strCheck(!rwC.getRemoteService());
      strCheck(detachedDesc && !detachedDesc.getRemoteCharacteristic());
      strCheck(!rwC.getRemoteService());
      strCheck(detachedDesc && !detachedDesc.getRemoteCharacteristic() && !detachedDesc.writeValue("x"));
      BTStatus rwAfter = rwC.writeValue(String("after"));
      Serial.printf("[CLIENT] error_paths_and_misc writeAfterDisc ok=%d\n", (int)(bool)rwAfter);

      // Exercise the lazy-discovery publication flags directly: aggregate and
      // targeted callers start together on a fresh cache while disconnect
      // invalidates the owning client tree. Outcomes may be populated or empty
      // depending on which operation wins, but both callers must terminate
      // without racing vector publication or detached-parent cleanup.
      BLEClient discoveryClient = BLE.createClient();
      BTStatus discoveryConnect = discoveryClient.connect(targetAddr);
      BLERemoteService discoveryService = discoveryConnect ? discoveryClient.getService(serviceUUID) : BLERemoteService();
      static std::atomic<bool> serviceDiscoveryGo{false};
      static ServiceDiscoveryRaceJob serviceDiscoveryAggregate;
      static ServiceDiscoveryRaceJob serviceDiscoveryTarget;
      serviceDiscoveryAggregate.service = discoveryService;
      serviceDiscoveryAggregate.uuid = rwCharUUID;
      serviceDiscoveryAggregate.aggregate = true;
      serviceDiscoveryAggregate.go = &serviceDiscoveryGo;
      serviceDiscoveryAggregate.entered.store(false, std::memory_order_relaxed);
      serviceDiscoveryAggregate.done.store(false, std::memory_order_relaxed);
      serviceDiscoveryAggregate.result = BLERemoteCharacteristic();
      serviceDiscoveryTarget.service = discoveryService;
      serviceDiscoveryTarget.uuid = rwCharUUID;
      serviceDiscoveryTarget.aggregate = false;
      serviceDiscoveryTarget.go = &serviceDiscoveryGo;
      serviceDiscoveryTarget.entered.store(false, std::memory_order_relaxed);
      serviceDiscoveryTarget.done.store(false, std::memory_order_relaxed);
      serviceDiscoveryTarget.result = BLERemoteCharacteristic();
      bool serviceAggregateCreated =
        discoveryService && xTaskCreate(serviceDiscoveryRaceTask, "svc-disc-all", 6144, &serviceDiscoveryAggregate, 1, nullptr) == pdPASS;
      bool serviceTargetCreated =
        discoveryService && xTaskCreate(serviceDiscoveryRaceTask, "svc-disc-one", 6144, &serviceDiscoveryTarget, 1, nullptr) == pdPASS;
      serviceDiscoveryGo.store(true, std::memory_order_release);
      unsigned long entryDeadline = millis() + 2000;
      while (serviceAggregateCreated && serviceTargetCreated
             && (!serviceDiscoveryAggregate.entered.load(std::memory_order_acquire) || !serviceDiscoveryTarget.entered.load(std::memory_order_acquire))
             && millis() < entryDeadline) {
        taskYIELD();
      }
      if (discoveryConnect) {
        discoveryClient.disconnect();
      }
      unsigned long discoveryDeadline = millis() + 15000;
      while (((serviceAggregateCreated && !serviceDiscoveryAggregate.done.load(std::memory_order_acquire))
              || (serviceTargetCreated && !serviceDiscoveryTarget.done.load(std::memory_order_acquire)))
             && millis() < discoveryDeadline) {
        delay(1);
      }
      bool serviceDiscoveryClean = serviceAggregateCreated && serviceTargetCreated && serviceDiscoveryAggregate.done.load(std::memory_order_acquire)
                                   && serviceDiscoveryTarget.done.load(std::memory_order_acquire)
                                   && (!serviceDiscoveryAggregate.result || !serviceDiscoveryAggregate.result.getRemoteService())
                                   && (!serviceDiscoveryTarget.result || !serviceDiscoveryTarget.result.getRemoteService());

      BTStatus descriptorConnect = discoveryClient.connect(targetAddr);
      BLERemoteService descriptorService = descriptorConnect ? discoveryClient.getService(serviceUUID) : BLERemoteService();
      BLERemoteCharacteristic descriptorChr = descriptorService ? descriptorService.getCharacteristic(descCharUUID) : BLERemoteCharacteristic();
      static std::atomic<bool> descriptorDiscoveryGo{false};
      static DescriptorDiscoveryRaceJob descriptorDiscoveryAggregate;
      static DescriptorDiscoveryRaceJob descriptorDiscoveryTarget;
      descriptorDiscoveryAggregate.chr = descriptorChr;
      descriptorDiscoveryAggregate.uuid = descReadOnlyUUID;
      descriptorDiscoveryAggregate.aggregate = true;
      descriptorDiscoveryAggregate.go = &descriptorDiscoveryGo;
      descriptorDiscoveryAggregate.entered.store(false, std::memory_order_relaxed);
      descriptorDiscoveryAggregate.done.store(false, std::memory_order_relaxed);
      descriptorDiscoveryAggregate.result = BLERemoteDescriptor();
      descriptorDiscoveryTarget.chr = descriptorChr;
      descriptorDiscoveryTarget.uuid = descReadOnlyUUID;
      descriptorDiscoveryTarget.aggregate = false;
      descriptorDiscoveryTarget.go = &descriptorDiscoveryGo;
      descriptorDiscoveryTarget.entered.store(false, std::memory_order_relaxed);
      descriptorDiscoveryTarget.done.store(false, std::memory_order_relaxed);
      descriptorDiscoveryTarget.result = BLERemoteDescriptor();
      bool descriptorAggregateCreated =
        descriptorChr && xTaskCreate(descriptorDiscoveryRaceTask, "dsc-disc-all", 6144, &descriptorDiscoveryAggregate, 1, nullptr) == pdPASS;
      bool descriptorTargetCreated =
        descriptorChr && xTaskCreate(descriptorDiscoveryRaceTask, "dsc-disc-one", 6144, &descriptorDiscoveryTarget, 1, nullptr) == pdPASS;
      descriptorDiscoveryGo.store(true, std::memory_order_release);
      entryDeadline = millis() + 2000;
      while (descriptorAggregateCreated && descriptorTargetCreated
             && (!descriptorDiscoveryAggregate.entered.load(std::memory_order_acquire) || !descriptorDiscoveryTarget.entered.load(std::memory_order_acquire))
             && millis() < entryDeadline) {
        taskYIELD();
      }
      if (descriptorConnect) {
        discoveryClient.disconnect();
      }
      discoveryDeadline = millis() + 15000;
      while (((descriptorAggregateCreated && !descriptorDiscoveryAggregate.done.load(std::memory_order_acquire))
              || (descriptorTargetCreated && !descriptorDiscoveryTarget.done.load(std::memory_order_acquire)))
             && millis() < discoveryDeadline) {
        delay(1);
      }
      bool descriptorDiscoveryClean = descriptorAggregateCreated && descriptorTargetCreated && descriptorDiscoveryAggregate.done.load(std::memory_order_acquire)
                                      && descriptorDiscoveryTarget.done.load(std::memory_order_acquire)
                                      && (!descriptorDiscoveryAggregate.result || !descriptorDiscoveryAggregate.result.getRemoteCharacteristic())
                                      && (!descriptorDiscoveryTarget.result || !descriptorDiscoveryTarget.result.getRemoteCharacteristic());

      BTStatus freshDiscoveryConnect = discoveryClient.connect(targetAddr);
      BLERemoteService freshDiscoveryService = freshDiscoveryConnect ? discoveryClient.getService(serviceUUID) : BLERemoteService();
      auto freshCharacteristics = freshDiscoveryService ? freshDiscoveryService.getCharacteristics() : std::vector<BLERemoteCharacteristic>{};
      BLERemoteCharacteristic freshDescriptorChr = freshDiscoveryService ? freshDiscoveryService.getCharacteristic(descCharUUID) : BLERemoteCharacteristic();
      auto freshDescriptors = freshDescriptorChr ? freshDescriptorChr.getDescriptors() : std::vector<BLERemoteDescriptor>{};
      bool freshDiscoveryClean = !freshCharacteristics.empty() && !freshDescriptors.empty();
      if (freshDiscoveryConnect) {
        discoveryClient.disconnect();
      }
      bool discoveryRaceClean = serviceDiscoveryClean && descriptorDiscoveryClean && freshDiscoveryClean && heap_caps_check_integrity_all(true);
      Serial.printf(
        "[CLIENT] error_paths_and_misc lazy discovery race clean=%d serviceResults=%u descriptorResults=%u\n", (int)discoveryRaceClean,
        (unsigned)(serviceDiscoveryAggregate.resultCount.load() + serviceDiscoveryTarget.resultCount.load()),
        (unsigned)(descriptorDiscoveryAggregate.resultCount.load() + descriptorDiscoveryTarget.resultCount.load())
      );
      strCheck(discoveryRaceClean);
      if (serviceDiscoveryAggregate.done.load(std::memory_order_acquire)) {
        serviceDiscoveryAggregate.service = BLERemoteService();
        serviceDiscoveryAggregate.result = BLERemoteCharacteristic();
      }
      if (serviceDiscoveryTarget.done.load(std::memory_order_acquire)) {
        serviceDiscoveryTarget.service = BLERemoteService();
        serviceDiscoveryTarget.result = BLERemoteCharacteristic();
      }
      if (descriptorDiscoveryAggregate.done.load(std::memory_order_acquire)) {
        descriptorDiscoveryAggregate.chr = BLERemoteCharacteristic();
        descriptorDiscoveryAggregate.result = BLERemoteDescriptor();
      }
      if (descriptorDiscoveryTarget.done.load(std::memory_order_acquire)) {
        descriptorDiscoveryTarget.chr = BLERemoteCharacteristic();
        descriptorDiscoveryTarget.result = BLERemoteDescriptor();
      }

      // Reconnect the same client object before touching the retained old
      // characteristic again. Native connection IDs are recyclable. The stale
      // generation must remain detached even if the backend assigns the new
      // link the same ID.
      BTStatus reconnect = ec.connect(targetAddr);
      BLERemoteService freshService = reconnect ? ec.getService(serviceUUID) : BLERemoteService();
      BLERemoteCharacteristic freshRw = freshService ? freshService.getCharacteristic(rwCharUUID) : BLERemoteCharacteristic();
      BTStatus staleOnNewGeneration = rwC.writeValue("stale_generation", false);
      String freshValue = freshRw ? freshRw.readValue() : String();
      bool generationIsolated = reconnect && freshRw && staleOnNewGeneration == BTStatus::InvalidState && freshValue.length() > 0;
      Serial.printf(
        "[CLIENT] error_paths_and_misc reconnect generation isolated=%d stale=%s fresh=%d\n", (int)generationIsolated, staleOnNewGeneration.toString(),
        (int)(freshValue.length() > 0)
      );
      strCheck(generationIsolated);
      if (reconnect) {
        ec.disconnect();
        delay(300);
      }

      // connectAsync + cancelConnect
      BLEClient ac = BLE.createClient();
      BTStatus as = ac.connectAsync(targetAddr);
      Serial.printf("[CLIENT] error_paths_and_misc connectAsync ok=%d\n", (int)(bool)as);
      delay(100);
      BTStatus cancel = ac.cancelConnect();
      Serial.printf("[CLIENT] error_paths_and_misc cancelConnect ok=%d\n", (int)(bool)cancel);
      // The async connect often completes before the cancel lands (cancel then
      // reports failure). Settle and tear down any resulting link so it does not
      // leak into later cases: a lingering connection here previously blocked
      // ble5_advanced's dedicated connect.
      delay(500);
      if (ac.isConnected()) {
        ac.disconnect();
        delay(500);
      }
    }
    Serial.printf("[CLIENT] StrConv pass=%d fail=%d\n", strPass, strFail);
    Serial.println("[CLIENT] error_paths_and_misc reAdvRace idle");
    (void)waitHostToken("ERR_READV_GO", 25000, doneSeen);
    {
      BLEClient raceCl = BLE.createClient();
      BTStatus raceCs = raceCl.connect(targetAddr);
      Serial.printf("[CLIENT] error_paths_and_misc reAdvRace connected=%d\n", (int)(bool)raceCs);
      (void)waitHostToken("ERR_READV_DISC", 15000, doneSeen);
      if (raceCl.isConnected()) {
        raceCl.disconnect();
        unsigned long discWait = millis() + 3000;
        while (raceCl.isConnected() && millis() < discWait) {
          delay(20);
        }
      }
      Serial.println("[CLIENT] error_paths_and_misc reAdvRace disconnected");
    }
    Serial.println("[CLIENT] error_paths_and_misc done");
  }

  // ===========================================================================
  // Case 24: BLE5 advanced (coded PHY, default PHY)
  // ===========================================================================
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseBle5Advanced(const char *args) {
  (void)args;
  // Case 24: ble5_advanced
  {
#if BLE5_SUPPORTED
    BLEPhy tx = BLEPhy::PHY_1M, rx = BLEPhy::PHY_1M;
    BTStatus gd = BLE.getDefaultPhy(tx, rx);
    Serial.printf("[CLIENT] ble5_advanced getDefaultPhy ok=%d tx=%u rx=%u\n", (int)(bool)gd, (unsigned)tx, (unsigned)rx);
    BTStatus sd = BLE.setDefaultPhy(BLEPhy::PHY_1M, BLEPhy::PHY_1M);
    Serial.printf("[CLIENT] ble5_advanced setDefaultPhy ok=%d\n", (int)(bool)sd);

    // Exercise coded-PHY path on the scanner. It's OK if the hardware
    // doesn't actually see anything. We only care about the API not
    // faulting.
    BLEScan scn = BLE.getScan();
    scn.resetCallbacks();
    BLEScan::ExtScanConfig coded;
    coded.phy = BLEPhy::PHY_Coded;
    coded.interval = 0x40;
    coded.window = 0x40;
    BTStatus es = scn.startExtended(1500, &coded, nullptr);
    Serial.printf("[CLIENT] ble5_advanced startExtendedCoded ok=%d\n", (int)(bool)es);
    delay(2000);
    scn.stopExtended();
    delay(200);

    // Establish and hold a GATT connection so the SERVER can deterministically
    // exercise its per-connection setPhy/getPhy/setDataLen every run, instead of
    // relying on a link left over from error_paths_and_misc. Retry while the server settles
    // back into advertising after that case's async-connect churn.
    // Standalone, targetAddr is not known yet, so scan for the server first.
    (void)scanForServer();
    BLEClient pc = BLE.createClient();
    installClientCallbacks(pc);
    BTStatus cs = BTStatus::Fail;
    for (int attempt = 0; attempt < 6; attempt++) {
      cs = pc.connect(targetAddr);
      if (cs) {
        break;
      }
      delay(500);
    }
    Serial.printf("[CLIENT] ble5_advanced phyConn ok=%d\n", (int)(bool)cs);
    // Hold the link long enough for the server's PHY/DLE ops to complete.
    delay(3000);
    if (pc.isConnected()) {
      pc.disconnect();
    }
    delay(300);
    Serial.println("[CLIENT] ble5_advanced done");
#else
    Serial.println("[CLIENT] ble5_advanced BLE5 not supported, skipping");
    Serial.println("[CLIENT] ble5_advanced done");
#endif
  }

  // ===========================================================================
  // Case 25: HID-over-GATT spec compliance
  // ===========================================================================
  // Server rebuilds its stack with the HID service. We scan, connect, and
  // verify all HoGP/HIDS spec features:
  //   - HID Service (0x1812) discoverable
  //   - Battery Service (0x180F) discoverable
  //   - Report chars (0x2A4D): at least 2 (input + output)
  //   - Boot Keyboard Input (0x2A22): Read + Notify
  //   - Boot Keyboard Output (0x2A29): Read + Write + WriteNR
  //   - Report Map (0x2A4B): External Report Reference descriptor (0x2907)
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseHidSmoke(const char *args) {
  (void)args;
  // Case 25: hid_smoke
  {
    BLEScan scn = BLE.getScan();
    scn.resetCallbacks();
    scn.clearResults();
    scn.setActiveScan(true);
    scn.setFilterDuplicates(false);
    bool found = false;
    String hidName = String("HID_") + targetName;
    BTAddress hidAddr;
    unsigned long deadline = millis() + 15000;
    while (!found && millis() < deadline) {
      BLEScan::Results res = scn.startBlocking(3000);
      for (const auto &dev : res) {
        BLEAdvertisedDevice d = dev;
        if (d.getName() == hidName) {
          hidAddr = d.getAddress();
          found = true;
          break;
        }
      }
      scn.clearResults();
    }

    if (!found) {
      Serial.println("[CLIENT] hid_smoke HID server not found");
    } else {
      Serial.println("[CLIENT] hid_smoke HID found");
      BLEClient hc = BLE.createClient();
      installClientCallbacks(hc);
      BTStatus s = hc.connect(hidAddr, 10000);
      if (!s) {
        Serial.printf("[CLIENT] hid_smoke HID connect FAILED: %s\n", s.toString());
      } else {
        auto svcs = hc.getServices();
        BLEUUID hidSvcUUID((uint16_t)0x1812);
        BLEUUID batSvcUUID((uint16_t)0x180F);
        bool haveHid = false;
        bool haveBat = false;
        for (auto &rs : svcs) {
          if (rs.getUUID() == hidSvcUUID) {
            haveHid = true;
          }
          if (rs.getUUID() == batSvcUUID) {
            haveBat = true;
          }
        }
        Serial.printf("[CLIENT] hid_smoke services=%u haveHid=%d haveBat=%d\n", (unsigned)svcs.size(), (int)haveHid, (int)haveBat);

        BLERemoteService hidSvc = hc.getService(hidSvcUUID);
        if (hidSvc) {
          auto chars = hidSvc.getCharacteristics();
          Serial.printf("[CLIENT] hid_smoke hidChars=%u\n", (unsigned)chars.size());

          BLEUUID reportUUID((uint16_t)0x2A4D);
          BLEUUID bootInUUID((uint16_t)0x2A22);
          BLEUUID bootOutUUID((uint16_t)0x2A32);
          BLEUUID reportMapUUID((uint16_t)0x2A4B);

          int reportCount = 0;
          bool bootInOk = false;
          bool bootOutOk = false;
          bool extRefFound = false;

          for (auto &ch : chars) {
            BLEUUID u = ch.getUUID();
            if (u == reportUUID) {
              reportCount++;
            }
            if (u == bootInUUID) {
              bootInOk = ch.canRead() && ch.canNotify();
              Serial.printf("[CLIENT] hid_smoke bootIn canRead=%d canNotify=%d\n", (int)ch.canRead(), (int)ch.canNotify());
            }
            if (u == bootOutUUID) {
              bootOutOk = ch.canRead() && ch.canWrite() && ch.canWriteNoResponse();
              Serial.printf(
                "[CLIENT] hid_smoke bootOut canRead=%d canWrite=%d canWriteNR=%d\n", (int)ch.canRead(), (int)ch.canWrite(), (int)ch.canWriteNoResponse()
              );
            }
            if (u == reportMapUUID) {
              BLEUUID extRefUUID((uint16_t)0x2907);
              BLERemoteDescriptor extRef = ch.getDescriptor(extRefUUID);
              extRefFound = (bool)extRef;
              Serial.printf("[CLIENT] hid_smoke extRefDesc=%d\n", (int)extRefFound);
            }
          }

          Serial.printf("[CLIENT] hid_smoke reportCount=%d\n", reportCount);
          Serial.printf("[CLIENT] hid_smoke bootInOk=%d bootOutOk=%d\n", (int)bootInOk, (int)bootOutOk);
        }
        BLERemoteService dynRemoteSvc = hc.getService(tmpSvcUUID);
        String dynVal = dynRemoteSvc ? dynRemoteSvc.getValue(tmpCharUUID) : "";
        Serial.printf("[CLIENT] hid_smoke dynSvcRead=%s\n", dynVal.c_str());
        hc.disconnect();
      }
    }
    Serial.println("[CLIENT] hid_smoke done");
  }

  // ===========================================================================
  // Case 26: Legacy advertising over the BLE5 extended engine
  // ===========================================================================
  // The server advertises a connectable legacy ADV_IND (name LEG_<name>) via
  // the public legacy API, which on an ext-adv controller is routed over the
  // extended engine (legacy-over-ext when BLE5). Confirm it is discoverable AND surfaces
  // as a *legacy*, connectable advertisement (the core regression this fixed).
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBle5LegacyOverExt(const char *args) {
  (void)args;
  // Case 26: ble5_legacy_over_ext
  {
#if BLE5_SUPPORTED
    BLEScan scn = BLE.getScan();
    scn.resetCallbacks();
    scn.clearResults();
    scn.setActiveScan(true);
    scn.setFilterDuplicates(false);
    String legName = String("LEG_") + targetName;
    bool sawLegacy = false;
    bool legacyFlag = false;
    bool connectableFlag = false;
    unsigned long deadline = millis() + 10000;
    while (!sawLegacy && millis() < deadline) {
      BLEScan::Results res = scn.startBlocking(2000);
      for (const auto &dev : res) {
        BLEAdvertisedDevice d = dev;
        if (d.getName() == legName) {
          sawLegacy = true;
          legacyFlag = d.isLegacyAdvertisement();
          connectableFlag = d.isConnectable();
          break;
        }
      }
      scn.clearResults();
    }
    Serial.printf("[CLIENT] ble5_legacy_over_ext sawLegacy=%d legacy=%d connectable=%d\n", (int)sawLegacy, (int)legacyFlag, (int)connectableFlag);
#else
    Serial.println("[CLIENT] ble5_legacy_over_ext BLE5 not supported, skipping");
#endif
    Serial.println("[CLIENT] ble5_legacy_over_ext done");
  }

  // ===========================================================================
  // Case 27: Legacy + extended advertising concurrently
  // ===========================================================================
  // The server broadcasts a connectable legacy set (LEG_<name>) on the reserved
  // instance AND a non-connectable extended set (EXT_<name>) on instance 0 at
  // the same time. A single scan must surface BOTH, with the legacy set flagged
  // legacy=1 and the extended set legacy=0: proving the reserved-instance
  // concurrency (legacy-over-ext when BLE5).
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBle5LegacyPlusExt(const char *args) {
  (void)args;
  // Case 27: ble5_legacy_plus_ext
  {
#if BLE5_SUPPORTED
    BLEScan scn = BLE.getScan();
    scn.resetCallbacks();
    scn.clearResults();
    scn.setActiveScan(true);
    scn.setFilterDuplicates(false);
    String legName = String("LEG_") + targetName;
    String extName = String("EXT_") + targetName;
    bool sawLegacy = false, sawExt = false;
    bool legacyIsLegacy = false, extIsLegacy = true;
    unsigned long deadline = millis() + 12000;
    while ((!sawLegacy || !sawExt) && millis() < deadline) {
      BLEScan::Results res = scn.startBlocking(2000);
      for (const auto &dev : res) {
        BLEAdvertisedDevice d = dev;
        if (d.getName() == legName) {
          sawLegacy = true;
          legacyIsLegacy = d.isLegacyAdvertisement();
        } else if (d.getName() == extName) {
          sawExt = true;
          extIsLegacy = d.isLegacyAdvertisement();
        }
      }
      scn.clearResults();
    }
    Serial.printf(
      "[CLIENT] ble5_legacy_plus_ext sawLegacy=%d sawExt=%d legacyIsLegacy=%d extIsLegacy=%d\n", (int)sawLegacy, (int)sawExt, (int)legacyIsLegacy, (int)extIsLegacy
    );
#else
    Serial.println("[CLIENT] ble5_legacy_plus_ext BLE5 not supported, skipping");
#endif
    Serial.println("[CLIENT] ble5_legacy_plus_ext done");
  }

  // ===========================================================================
  // Case 28: L2CAP CoC bulk across the credit-stall boundary + reconnect
  // ===========================================================================
  // The server rebuilt a fresh connectable stack with an L2CAP listener. Open a
  // channel, push a bulk buffer larger than the peer CoC MTU (write() splits it
  // into MTU-sized SDUs and waits for credits between chunks), verify the server
  // echoed the full byte count, then tear the channel down and open a fresh one
  // to prove the accept path recovers.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseL2capBulkReconnect(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 28: l2cap_bulk_reconnect
  {
    bool l2cap_supported = false;
#if BLE_L2CAP_SUPPORTED
    l2cap_supported = true;
    // Server re-init in l2cap_bulk_reconnect may have rotated its address. Rescan by name.
    delay(1500);
    bool found = scanForServer();
    Serial.printf("[CLIENT] l2cap_bulk_reconnect rescan found=%d\n", (int)found);
    if (found) {
      BLEClient bc = BLE.createClient();
      installClientCallbacks(bc);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = bc.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (!cs) {
        Serial.printf("[CLIENT] l2cap_bulk_reconnect connect FAILED: %s\n", cs.toString());
      } else {
        BLERemoteService stallSvc = bc.getService(serviceUUID);
        BLERemoteCharacteristic stallChr = stallSvc ? stallSvc.getCharacteristic(rwCharUUID) : BLERemoteCharacteristic();
        static const uint8_t stallCommand[] = "STALL_L2CAP";
        BTStatus stallWrite = stallChr ? stallChr.writeValue(stallCommand, sizeof(stallCommand) - 1, false) : BTStatus::NotFound;
        Serial.printf("[CLIENT] l2cap_bulk_reconnect stall armed write=%d\n", (int)(bool)stallWrite);
        (void)waitHostToken("L2CAP_STALL_GO", 120000, doneSeen);
        unsigned long timeoutStart = millis();
        BLEL2CAPChannel abandoned = BLE.connectL2CAP(bc.getHandle(), 0x0080, 256);
        unsigned long timeoutElapsed = millis() - timeoutStart;
        if (abandoned) {
          abandoned.disconnect();
        }
        Serial.printf("[CLIENT] l2cap_bulk_reconnect timeout returned empty=%d elapsed=%lu\n", (int)!abandoned, timeoutElapsed);
        (void)waitHostToken("L2CAP_CLEANUP_GO", 120000, doneSeen);
        bool abandonedClean = stallWrite && !abandoned && timeoutElapsed >= 4500 && timeoutElapsed <= 6500 && heap_caps_check_integrity_all(true);
        Serial.printf("[CLIENT] l2cap_bulk_reconnect abandoned clean=%d elapsed=%lu write=%d\n", (int)abandonedClean, timeoutElapsed, (int)(bool)stallWrite);

        BLEL2CAPChannel channel;
        for (int attempt = 0; attempt < 4 && !channel; attempt++) {
          channel = BLE.connectL2CAP(bc.getHandle(), 0x0080, 256);
          if (!channel) {
            delay(250);
          }
        }
        if (!channel || !channel.isConnected()) {
          Serial.println("[CLIENT] l2cap_bulk_reconnect L2CAP open FAILED");
        } else {
          volatile bool got = false;
          String rx;
          channel.onData([&](BLEL2CAPChannel ch, const uint8_t *data, size_t len) {
            rx = String((const char *)data, len);
            got = true;
          });
          Serial.println("[CLIENT] l2cap_bulk_reconnect L2CAP channel connected");
          // Bulk payload exceeds the peer CoC MTU (256). write() segments it
          // and waits for COC_TX_UNSTALLED between chunks.
          static uint8_t bulk[2000];
          for (size_t i = 0; i < sizeof(bulk); i++) {
            bulk[i] = (uint8_t)('A' + (i % 26));
          }
          BTStatus ws = channel.write(bulk, sizeof(bulk));
          Serial.printf("[CLIENT] l2cap_bulk_reconnect bulk sent ok=%d bytes=%u\n", (int)(bool)ws, (unsigned)sizeof(bulk));
          unsigned long rstart = millis();
          while (!got && (millis() - rstart < 15000)) {
            delay(20);
          }
          unsigned long ackTotal = 0;
          bool bulkAck = false;
          if (got) {
            rx.trim();
            if (rx.startsWith("P28BULK:")) {
              ackTotal = (unsigned long)rx.substring(8).toInt();
              bulkAck = (ackTotal == sizeof(bulk));
            }
          }
          Serial.printf("[CLIENT] l2cap_bulk_reconnect bulkAck ok=%d total=%lu\n", (int)bulkAck, ackTotal);

          // Reconnect: drop this channel and first verify single-SDU credit
          // stall behavior (BLE_HS_ESTALLED on an already-accepted SDU must
          // return OK instead of timing out and duplicating on retry, while
          // txStalled keeps the next write off the single TX slot).
          channel.disconnect();
          {
            BLEL2CAPChannel chStall = BLE.connectL2CAP(bc.getHandle(), 0x0080, 256);
            volatile bool stldGot = false;
            String stldRx;
            if (chStall && chStall.isConnected()) {
              chStall.onData([&](BLEL2CAPChannel, const uint8_t *data, size_t len) {
                String msg((const char *)data, len);
                if (msg.startsWith("P28STLD:")) {
                  stldRx = msg;
                  stldGot = true;
                }
              });
              (void)chStall.write((const uint8_t *)"STLDHOLD", 8);
              (void)waitHostToken("L2CAP_STLD_GO", 15000, doneSeen);
              static uint8_t seq1[256];
              static uint8_t seq2[256];
              static uint8_t seq3[256];
              memset(seq1, '1', sizeof(seq1));
              memset(seq2, '2', sizeof(seq2));
              memset(seq3, '3', sizeof(seq3));
              memcpy(seq1, "STLDSEQ1", 8);
              memcpy(seq2, "STLDSEQ2", 8);
              memcpy(seq3, "STLDSEQ3", 8);

              BLEHooks.l2cap.writeTimeoutMs.store(200, std::memory_order_release);
              BTStatus st1 = chStall.write(seq1, sizeof(seq1));
              BTStatus st2First = chStall.write(seq2, sizeof(seq2));
              uint16_t stalledMtu = chStall.getMTU();
              BTStatus st3First = chStall.write(seq3, sizeof(seq3));
              BLEHooks.l2cap.writeTimeoutMs.store(0, std::memory_order_release);

              if (st2First == BTStatus::Timeout) {
                (void)chStall.write(seq2, sizeof(seq2));
              }
              BTStatus st3Retry = (st3First == BTStatus::Timeout) ? chStall.write(seq3, sizeof(seq3)) : st3First;

              unsigned long ackWait = millis();
              while (!stldGot && millis() - ackWait < 10000) {
                delay(10);
              }
              unsigned long rxCount = 0;
              unsigned long seenMask = 0;
              unsigned long dupMask = 99;
              if (stldGot) {
                stldRx.trim();
                sscanf(stldRx.c_str(), "P28STLD:%lu:%lu:%lu", &rxCount, &seenMask, &dupMask);
              }
              Serial.printf(
                "[CLIENT] l2cap_bulk_reconnect stalledWrite st1=%d st2Ok=%d mtu=%u st3Timeout=%d st3RetryOk=%d rxCount=%lu seenMask=%lu dupMask=%lu\n",
                (int)(st1 == BTStatus::OK), (int)(st2First == BTStatus::OK), (unsigned)stalledMtu, (int)(st3First == BTStatus::Timeout),
                (int)(st3Retry == BTStatus::OK), rxCount, seenMask, dupMask
              );
              chStall.disconnect();
            } else {
              Serial.println("[CLIENT] l2cap_bulk_reconnect stalledWrite st1=0 st2Ok=0 mtu=0 st3Timeout=0 st3RetryOk=0 rxCount=0 seenMask=0 dupMask=99");
            }
          }
          got = false;
          rx = "";
          bool reconnectOk = false;
          bool raceClean = false;
          bool lifecycleClean = false;
          BLEL2CAPChannel ch2 = BLE.connectL2CAP(bc.getHandle(), 0x0080, 256);
          if (ch2 && ch2.isConnected()) {
            ch2.onData([&](BLEL2CAPChannel ch, const uint8_t *data, size_t len) {
              rx = String((const char *)data, len);
              got = true;
            });
            ch2.write((const uint8_t *)"PING", 4);
            unsigned long p = millis();
            while (!got && (millis() - p < 10000)) {
              delay(20);
            }
            rx.trim();
            reconnectOk = got && (rx == "P28PONG");

            memcpy(case28RacePayload, "RACE", 4);
            for (size_t i = 4; i < sizeof(case28RacePayload); i++) {
              case28RacePayload[i] = (uint8_t)('a' + (i % 26));
            }
            static L2CAPRaceJob writeJob;
            static L2CAPRaceJob mtuJob;
            static L2CAPRaceJob disconnectJob;
            writeJob.channel = ch2;
            writeJob.data = case28RacePayload;
            writeJob.len = sizeof(case28RacePayload);
            mtuJob.channel = ch2;
            disconnectJob.channel = ch2;
            writeJob.status = BTStatus::Fail;
            mtuJob.mtu = 0;
            disconnectJob.status = BTStatus::Fail;
            writeJob.started = false;
            writeJob.done = false;
            mtuJob.started = false;
            mtuJob.done = false;
            disconnectJob.started = false;
            disconnectJob.done = false;

            bool writeCreated = xTaskCreate(l2capRaceWriteTask, "l2cap-write", 6144, &writeJob, 1, nullptr) == pdPASS;
            unsigned long startedAt = millis();
            while (writeCreated && !writeJob.started && millis() - startedAt < 1000) {
              delay(1);
            }
            bool mtuCreated = xTaskCreate(l2capRaceMtuTask, "l2cap-mtu", 4096, &mtuJob, 1, nullptr) == pdPASS;
            bool disconnectCreated = xTaskCreate(l2capRaceDisconnectTask, "l2cap-disc", 4096, &disconnectJob, 1, nullptr) == pdPASS;
            bool tasksCreated = writeCreated && mtuCreated && disconnectCreated;
            unsigned long raceAt = millis();
            while (((writeCreated && !writeJob.done) || (mtuCreated && !mtuJob.done) || (disconnectCreated && !disconnectJob.done)) && millis() - raceAt < 15000
            ) {
              delay(10);
            }
            raceClean = tasksCreated && writeJob.done && mtuJob.done && disconnectJob.done && l2capRaceStatusClean(writeJob.status)
                        && (mtuJob.mtu == 0 || mtuJob.mtu == 256) && l2capRaceStatusClean(disconnectJob.status) && heap_caps_check_integrity_all(true);
            Serial.printf(
              "[CLIENT] l2cap_bulk_reconnect race clean=%d write=%d mtu=%u disconnect=%d\n", (int)raceClean, (int)writeJob.status, (unsigned)mtuJob.mtu,
              (int)disconnectJob.status
            );

            // ESP-IDF's host event pool has only 19 host-side entries before
            // controller additions. Retain 64 sequentially used channel shells
            // so a leaked per-shell event deterministically exhausts the pool.
            static std::vector<BLEL2CAPChannel> churnShells;
            churnShells.clear();
            churnShells.reserve(64);
            bool churnClean = true;
            for (int i = 0; i < 64; i++) {
              BLEL2CAPChannel churn = BLE.connectL2CAP(bc.getHandle(), 0x0080, 256);
              uint16_t churnMtu = churn ? churn.getMTU() : 0;
              BTStatus churnDisconnect = churn ? churn.disconnect() : BTStatus::InvalidState;
              churnClean = churnClean && churn && churnMtu == 256 && churnDisconnect == BTStatus::OK;
              churnShells.push_back(churn);
            }
            churnClean = churnClean && heap_caps_check_integrity_all(true);
            Serial.printf("[CLIENT] l2cap_bulk_reconnect event churn clean=%d count=%u\n", (int)churnClean, (unsigned)churnShells.size());

            BLEL2CAPChannel shutdownChannel = BLE.connectL2CAP(bc.getHandle(), 0x0080, 256);
            memcpy(l2capShutdownPayload, "ENDR", 4);
            for (size_t i = 4; i < sizeof(l2capShutdownPayload); i++) {
              l2capShutdownPayload[i] = (uint8_t)('A' + (i % 26));
            }
            static L2CAPRaceJob shutdownJob;
            shutdownJob.channel = shutdownChannel;
            shutdownJob.data = l2capShutdownPayload;
            shutdownJob.len = sizeof(l2capShutdownPayload);
            shutdownJob.status = BTStatus::Fail;
            shutdownJob.started = false;
            shutdownJob.done = false;
            bool shutdownCreated = shutdownChannel && xTaskCreate(l2capRaceWriteTask, "l2cap-end", 6144, &shutdownJob, 1, nullptr) == pdPASS;
            unsigned long shutdownStart = millis();
            while (shutdownCreated && !shutdownJob.started && millis() - shutdownStart < 1000) {
              delay(1);
            }
            bool l2capEndGo = waitHostToken("L2CAP_END_GO", 15000, doneSeen);
            bool stalledAtEnd = shutdownCreated && l2capEndGo && shutdownJob.started && !shutdownJob.done;
            BLEL2CAPChannel retained = shutdownChannel;
            BLE.end(false);
            unsigned long waiterWait = millis();
            while (shutdownCreated && !shutdownJob.done && millis() - waiterWait < 5000) {
              delay(10);
            }
            bool waiterReleased = stalledAtEnd && shutdownJob.done && shutdownJob.status == BTStatus::NotConnected;
            BTStatus endedWrite = retained.write((const uint8_t *)"x", 1);
            uint16_t endedMtu = retained.getMTU();
            BTStatus endedDisconnect = retained.disconnect();
            bool endedClean = waiterReleased && endedWrite == BTStatus::NotConnected && endedMtu == 0 && endedDisconnect == BTStatus::NotConnected
                              && heap_caps_check_integrity_all(true);
            Serial.printf("[CLIENT] l2cap_bulk_reconnect end in-flight=%d released=%d status=%d\n", (int)stalledAtEnd, (int)waiterReleased, (int)shutdownJob.status);

            BTStatus rebegin = BLE.begin(targetName + "_client_l2cap_bulk");
            BTStatus reboundWrite = retained.write((const uint8_t *)"x", 1);
            uint16_t reboundMtu = retained.getMTU();
            BTStatus reboundDisconnect = retained.disconnect();
            bool finalDropClean = true;
            for (auto &shell : churnShells) {
              finalDropClean = finalDropClean && shell && shell.getMTU() == 0;
              shell = BLEL2CAPChannel();
            }
            churnShells.clear();
            delay(50);
            finalDropClean = finalDropClean && heap_caps_check_integrity_all(true);
            Serial.printf("[CLIENT] l2cap_bulk_reconnect final handle drop clean=%d\n", (int)finalDropClean);
            lifecycleClean = churnClean && rebegin && reboundWrite == BTStatus::NotConnected && reboundMtu == 0 && reboundDisconnect == BTStatus::NotConnected
                             && finalDropClean && heap_caps_check_integrity_all(true);
            Serial.printf(
              "[CLIENT] l2cap_bulk_reconnect retained clean=%d end=%d/%u/%d rebegin=%d after=%d/%u/%d\n", (int)(endedClean && lifecycleClean), (int)endedWrite,
              (unsigned)endedMtu, (int)endedDisconnect, (int)(bool)rebegin, (int)reboundWrite, (unsigned)reboundMtu, (int)reboundDisconnect
            );
          }
          Serial.printf("[CLIENT] l2cap_bulk_reconnect reconnect ok=%d\n", (int)reconnectOk);
          Serial.printf("[CLIENT] l2cap_bulk_reconnect operation race ok=%d lifecycle=%d\n", (int)raceClean, (int)lifecycleClean);
        }
      }
    }
#endif
    if (!l2cap_supported) {
      Serial.println("[CLIENT] l2cap_bulk_reconnect L2CAP not supported, skipping");
    }
    Serial.println("[CLIENT] l2cap_bulk_reconnect done");
  }

  // ===========================================================================
  // Case 29: Connection-parameter update request denial (NimBLE-only)
  // ===========================================================================
  // Arm the pre-accept hook to REJECT the peripheral's conn-param update, then
  // let the server request one. On NimBLE the hook fires and returns false, so
  // the live interval must stay put. On Bluedroid the hook never fires (no
  // pre-accept surface) and the case self-skips.
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseConnParamsReject(const char *args) {
  (void)args;
  // Case 29: conn_params_reject
  {
    clientRejectConnParams = true;
    clientConnParamsReqFired = false;
    // Give the server time to rebuild its stack and re-advertise serverName.
    delay(1500);
    bool found = scanForServer();
#if defined(CONFIG_NIMBLE_ENABLED)
    Serial.printf("[CLIENT] conn_params_reject rescan found=%d nimble=1\n", (int)found);
#else
    Serial.printf("[CLIENT] conn_params_reject rescan found=%d nimble=0\n", (int)found);
#endif
    if (found) {
      BLEClient pc = BLE.createClient();
      installClientCallbacks(pc);
      BTStatus s = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        s = pc.connect(targetAddr);
        if (s) {
          break;
        }
        delay(500);
      }
      if (!s) {
        Serial.printf("[CLIENT] conn_params_reject connect FAILED: %s\n", s.toString());
      } else {
        delay(500);
        uint16_t beforeInterval = pc.getConnInfo().getInterval();
        // The server issues the update request ~1 s in. Wait for it to land and
        // for our rejection (or Bluedroid's silent accept) to settle.
        delay(5000);
        uint16_t afterInterval = pc.getConnInfo().getInterval();
        bool fired = clientConnParamsReqFired;
        bool held = (afterInterval == beforeInterval);
        Serial.printf(
          "[CLIENT] conn_params_reject hookFired=%d beforeInterval=%u afterInterval=%u held=%d\n", (int)fired, (unsigned)beforeInterval, (unsigned)afterInterval, (int)held
        );
        pc.disconnect();
        delay(500);
      }
    }
    clientRejectConnParams = false;
    Serial.println("[CLIENT] conn_params_reject done");
  }

  // ===========================================================================
  // Case 30: deleteBond round-trip (delete -> verify gone -> re-pair)
  // ===========================================================================
  // The server rebuilt the full secured stack. Delete the client bond, confirm
  // the store shrank, then reconnect and read the authenticated characteristic
  // to force a fresh pairing: proving deleteBond fully round-trips and a new
  // bond is re-established on both stacks.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseDeletebondRoundtrip(const char *args) {
  (void)args;
  // Case 30: deletebond_roundtrip
  // Standalone, create the bond that security used to leave behind.
  if (!establishBondClient()) {
    return finishCase(TEST_SELECTOR_FAIL);
  }
  {
    BLESecurity sec = BLE.getSecurity();
    auto bondsBefore = sec.getBondedDevices();
    Serial.printf("[CLIENT] deletebond_roundtrip bondsBefore=%u\n", (unsigned)bondsBefore.size());
    // Delete while a finite scan is active. NimBLE preempts discovery to update
    // its resolving list. The resumed scan must honor the original deadline
    // rather than starting another full-duration interval.
    BLEScan deadlineScan = BLE.getScan();
    deadlineScan.stop();
    deadlineScan.resetCallbacks();
    deadlineScan.clearResults();
    std::atomic<bool> deadlineScanComplete{false};
    deadlineScan.onComplete([&](BLEScan::Results) {
      deadlineScanComplete = true;
    });
    const uint32_t deadlineDurationMs = 4000;
    unsigned long deadlineStart = millis();
    BTStatus deadlineStartStatus = deadlineScan.start(deadlineDurationMs, false);
    delay(2500);
    // Exercise the singular deleteBond() API on the one stored bond.
    BTStatus delStatus = bondsBefore.empty() ? BTStatus::NotFound : sec.deleteBond(bondsBefore[0]);
    while (!deadlineScanComplete.load() && millis() - deadlineStart < 8000) {
      delay(10);
    }
    unsigned long deadlineElapsed = millis() - deadlineStart;
    if (!deadlineScanComplete.load()) {
      deadlineScan.stop();
    }
    deadlineScan.resetCallbacks();
    Serial.printf(
      "[CLIENT] deletebond_roundtrip preemptScan start=%d complete=%d elapsed=%lu\n", (int)(bool)deadlineStartStatus, (int)deadlineScanComplete.load(), deadlineElapsed
    );

    // Supersede one active native session with another. A late completion from
    // the canceled session must not complete or signal the replacement.
    std::atomic<uint32_t> replacementCompletions{0};
    deadlineScan.onComplete([&](BLEScan::Results) {
      replacementCompletions.fetch_add(1);
    });
    BTStatus supersededStart = deadlineScan.start(3000, false);
    delay(100);
    unsigned long replacementStartMs = millis();
    BTStatus replacementStartStatus = deadlineScan.start(800, false);
    while (replacementCompletions.load() == 0 && millis() - replacementStartMs < 2500) {
      delay(10);
    }
    unsigned long replacementElapsed = millis() - replacementStartMs;
    delay(100);
    bool replacementStopped = !deadlineScan.isScanning();
    deadlineScan.stop();
    deadlineScan.resetCallbacks();
    Serial.printf(
      "[CLIENT] deletebond_roundtrip sessionReplace first=%d replacement=%d completions=%lu elapsed=%lu stopped=%d\n", (int)(bool)supersededStart,
      (int)(bool)replacementStartStatus, (unsigned long)replacementCompletions.load(), replacementElapsed, (int)replacementStopped
    );
#if BLE_NIMBLE && BLE_VALIDATION_HOOKS
    BLEHooks.scan.heldContexts.store(0, std::memory_order_relaxed);
    BTStatus preemptOwnedStart = deadlineScan.start(150, false);
    BLEHooks.scan.forcePreemptedStop.store(true, std::memory_order_relaxed);
    BTStatus preemptOwnedStop = deadlineScan.stop();
    bool contextRetained = BLEHooks.scan.heldContexts.load(std::memory_order_relaxed) == 1;
    unsigned long contextDeadline = millis() + 1500;
    while (BLEHooks.scan.heldContexts.load(std::memory_order_relaxed) != 0 && millis() < contextDeadline) {
      delay(1);
    }
    bool preemptStopClean = preemptOwnedStart && preemptOwnedStop && contextRetained && BLEHooks.scan.heldContexts.load(std::memory_order_relaxed) == 0
                            && heap_caps_check_integrity_all(true);
    Serial.printf("[CLIENT] deletebond_roundtrip preemptStop clean=%d retained=%d\n", (int)preemptStopClean, (int)contextRetained);
#else
    Serial.println("[CLIENT] deletebond_roundtrip preemptStop clean=1 retained=0");
#endif
    size_t scanHeapBefore = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    bool scanChurnOk = true;
    for (int i = 0; i < 24; i++) {
      scanChurnOk = scanChurnOk && (bool)deadlineScan.start(0, false);
      scanChurnOk = scanChurnOk && (bool)deadlineScan.stop();
    }
#if BLE_NIMBLE && BLE_VALIDATION_HOOKS
    unsigned long retireDeadline = millis() + 2000;
    while (BLEHooks.scan.retiredContexts.load(std::memory_order_relaxed) != 0 && millis() < retireDeadline) {
      delay(1);
    }
    scanChurnOk = scanChurnOk && BLEHooks.scan.retiredContexts.load(std::memory_order_relaxed) == 0;
#else
    delay(50);
#endif
    size_t scanHeapAfter = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    int32_t scanHeapDelta = static_cast<int32_t>(scanHeapBefore) - static_cast<int32_t>(scanHeapAfter);
    scanChurnOk = scanChurnOk && scanHeapDelta <= 64 && heap_caps_check_integrity_all(true);
    Serial.printf("[CLIENT] deletebond_roundtrip scanChurn clean=%d heapDelta=%ld\n", (int)scanChurnOk, (long)scanHeapDelta);
#if defined(CONFIG_NIMBLE_ENABLED)
    std::atomic<bool> hostChurnEntered{false};
    std::atomic<bool> hostChurnDone{false};
    std::atomic<bool> hostChurnClean{true};
    deadlineScan.onResult([&](BLEAdvertisedDevice) {
      if (hostChurnEntered.exchange(true)) {
        return;
      }
      bool clean = true;
      for (int i = 0; i < 48; i++) {
        clean = clean && (bool)deadlineScan.stop();
        clean = clean && (bool)deadlineScan.start(0, false);
      }
      clean = clean && (bool)deadlineScan.stop() && heap_caps_check_integrity_all(true);
      hostChurnClean = clean;
      hostChurnDone = true;
    });
    BTStatus hostChurnStart = deadlineScan.start(0, false);
    unsigned long hostChurnDeadline = millis() + 8000;
    while (!hostChurnDone.load() && millis() < hostChurnDeadline) {
      delay(10);
    }
    deadlineScan.stop();
    deadlineScan.resetCallbacks();
    bool hostChurnOk = hostChurnStart && hostChurnDone.load() && hostChurnClean.load();
    Serial.printf("[CLIENT] deletebond_roundtrip hostScanChurn clean=%d cycles=%d\n", (int)hostChurnOk, hostChurnDone.load() ? 48 : 0);
#else
    Serial.println("[CLIENT] deletebond_roundtrip hostScanChurn clean=1 cycles=0");
#endif
    Serial.printf("[CLIENT] deletebond_roundtrip deleteOk=%d\n", (int)(bool)delStatus);
    auto bondsAfterDelete = sec.getBondedDevices();
    Serial.printf("[CLIENT] deletebond_roundtrip bondsAfterDelete=%u\n", (unsigned)bondsAfterDelete.size());

    delay(1500);
    bool found = scanForServer();
    Serial.printf("[CLIENT] deletebond_roundtrip rescan found=%d\n", (int)found);
    if (!found) {
      // Diagnostic: dump whatever the radio actually heard so a silent
      // advertiser and a name mismatch are distinguishable in the log.
      BLEScan dumpScan = BLE.getScan();
      BLEScan::Results dump = dumpScan.startBlocking(4000);
      Serial.printf("[CLIENT] deletebond_roundtrip scanDump count=%u\n", (unsigned)dump.size());
      for (const auto &d : dump) {
        Serial.printf("[CLIENT] deletebond_roundtrip scanDump addr=%s name=%s\n", d.getAddress().toString().c_str(), d.getName().c_str());
      }
    }
    if (found) {
      BLEClient rc = BLE.createClient();
      installClientCallbacks(rc);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = rc.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (!cs) {
        Serial.printf("[CLIENT] deletebond_roundtrip reconnect FAILED: %s\n", cs.toString());
      } else {
        BLERemoteService svc30 = rc.getService(serviceUUID);
        if (!svc30) {
          Serial.println("[CLIENT] deletebond_roundtrip service not found");
        } else {
          BLERemoteCharacteristic sc = svc30.getCharacteristic(secureCharUUID);
          if (!sc) {
            Serial.println("[CLIENT] deletebond_roundtrip secure char not found");
          } else {
            // Reading a ReadAuthenticated characteristic forces a fresh pairing
            // now that the bond was deleted on both ends.
            String v = sc.readValue();
            Serial.printf("[CLIENT] deletebond_roundtrip secureRead=%s\n", v.c_str());
          }
        }
        delay(1500);
        BLEConnInfo ci = rc.getConnInfo();
        auto bondsAfterRepair = sec.getBondedDevices();
        Serial.printf(
          "[CLIENT] deletebond_roundtrip reEnc=%d reBond=%d bondsAfterRepair=%u\n", (int)ci.isEncrypted(), (int)ci.isBonded(), (unsigned)bondsAfterRepair.size()
        );
        rc.disconnect();
        delay(500);
      }
    }
    Serial.println("[CLIENT] deletebond_roundtrip done");
  }

  // ===========================================================================
  // Case 31: Numeric-Comparison reject
  // ===========================================================================
  // Arm a reject in the numeric-comparison confirm handler, then reconnect and
  // read the authenticated characteristic to force a fresh pairing. The reject
  // must abort pairing: the link stays unencrypted/unbonded, the secure read
  // fails, and no bond is stored. Runs on both stacks (NC is the default method
  // when both ends are DisplayYesNo).
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseNcReject(const char *args) {
  (void)args;
  // Case 31: nc_reject
  {
    clientRejectPairing = true;
    clientAuthCompleteFired = false;
    clientLastAuthSuccess = false;
    clientIdentityCount = 0;
    BLESecurity sec = BLE.getSecurity();
    (void)sec.deleteAllBonds();
    delay(1500);
    bool found = scanForServer();
    Serial.printf("[CLIENT] nc_reject rescan found=%d\n", (int)found);
    if (found) {
      BLEClient rc = BLE.createClient();
      installClientCallbacks(rc);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = rc.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (!cs) {
        Serial.printf("[CLIENT] nc_reject connect FAILED: %s\n", cs.toString());
      } else {
        bool readOk = false;
        BLERemoteService svc = rc.getService(serviceUUID);
        if (svc) {
          BLERemoteCharacteristic sc = svc.getCharacteristic(secureCharUUID);
          if (sc) {
            // Reading the ReadAuthenticated characteristic starts pairing, which
            // we reject. The read must therefore fail (empty result).
            String v = sc.readValue();
            readOk = (v.length() > 0);
          }
        }
        delay(2000);
        BLEConnInfo ci = rc.getConnInfo();
        auto bonds = sec.getBondedDevices();
        Serial.printf(
          "[CLIENT] nc_reject ncReject readOk=%d enc=%d bond=%d bonds=%u authFired=%d authSuccess=%d identityCount=%d\n", (int)readOk, (int)ci.isEncrypted(),
          (int)ci.isBonded(), (unsigned)bonds.size(), (int)clientAuthCompleteFired, (int)clientLastAuthSuccess, (int)clientIdentityCount
        );
        rc.disconnect();
        delay(500);
      }
    }
    clientRejectPairing = false;
    Serial.println("[CLIENT] nc_reject done");
  }

  // ===========================================================================
  // Case 32: Passkey-entry pairing (central KeyboardOnly, peripheral DisplayOnly)
  // ===========================================================================
  // Switch the central to KeyboardOnly so the SMP method negotiates Passkey
  // Entry against the DisplayOnly peripheral. Supply the fixed passkey from the
  // onPassKeyRequest handler. The authenticated read must succeed and the link
  // must end up encrypted + bonded.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus casePasskeyEntry(const char *args) {
  (void)args;
  // Case 32: passkey_entry
  {
    clientRejectPairing = false;
    clientAuthCompleteFired = false;
    clientLastAuthSuccess = false;
    BLESecurity sec = BLE.getSecurity();
    (void)sec.deleteAllBonds();
    sec.setIOCapability(BLEIOCapability::KeyboardOnly);
    delay(1500);
    bool found = scanForServer();
    Serial.printf("[CLIENT] passkey_entry rescan found=%d\n", (int)found);
    if (found) {
      BLEClient pc = BLE.createClient();
      installClientCallbacks(pc);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = pc.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (!cs) {
        Serial.printf("[CLIENT] passkey_entry connect FAILED: %s\n", cs.toString());
      } else {
        BLERemoteService svc = pc.getService(serviceUUID);
        if (!svc) {
          Serial.println("[CLIENT] passkey_entry service not found");
        } else {
          BLERemoteCharacteristic sc = svc.getCharacteristic(secureCharUUID);
          if (!sc) {
            Serial.println("[CLIENT] passkey_entry secure char not found");
          } else {
            String v = sc.readValue();
            Serial.printf("[CLIENT] passkey_entry secureRead=%s\n", v.c_str());
          }
        }
        delay(2000);
        BLEConnInfo ci = pc.getConnInfo();
        auto bonds = sec.getBondedDevices();
        Serial.printf(
          "[CLIENT] passkey_entry passkeyEntry enc=%d bond=%d bonds=%u authFired=%d authSuccess=%d\n", (int)ci.isEncrypted(), (int)ci.isBonded(),
          (unsigned)bonds.size(), (int)clientAuthCompleteFired, (int)clientLastAuthSuccess
        );
        pc.disconnect();
        delay(500);
      }
    }
    // Restore the numeric-comparison default for any later work.
    sec.setIOCapability(BLEIOCapability::DisplayYesNo);
    Serial.println("[CLIENT] passkey_entry done");
  }

  // ===========================================================================
  // Case 33: Indications right behind one the stack sent itself
  // ===========================================================================
  // Subscribe to the server's Case 33 characteristic and stay connected while
  // it deletes a service (Bluedroid sends Service Changed) and indicates.
  // The Service Changed handling may drop this subscription, so only the
  // server's confirmation counts are asserted.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseIndicationBusyRetry(const char *args) {
  (void)args;
  // Case 33: indication_busy_retry
  {
    (void)BLE.getSecurity().deleteAllBonds();
    // The server rebuilds its database before it advertises again.
    delay(2000);
    bool found = scanForServer();
    bool subscribed = false;
    if (found) {
      BLEClient pc = BLE.createClient();
      installClientCallbacks(pc);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = pc.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (!cs) {
        Serial.printf("[CLIENT] indication_busy_retry connect FAILED: %s\n", cs.toString());
      } else {
        std::atomic<int> svcChangedRx{0};
        std::atomic<bool> svcChangedPayload4{false};
        std::atomic<bool> svcChangedFullRange{false};
        std::atomic<int> busyIndCount{0};
        String busyIndLog[3];
        BTStatus svcSubStatus = BTStatus::NotFound;
        BLERemoteService gattSvc = pc.getService(BLEUUID((uint16_t)0x1801));
        if (gattSvc) {
          BLERemoteCharacteristic svcChanged = gattSvc.getCharacteristic(BLEUUID((uint16_t)0x2A05));
          if (svcChanged) {
            svcSubStatus = svcChanged.subscribe(
              BLESubscription::Indicate,
              [&svcChangedRx, &svcChangedPayload4, &svcChangedFullRange](BLERemoteCharacteristic, const uint8_t *data, size_t len, BLESubscription) {
                svcChangedRx.fetch_add(1, std::memory_order_relaxed);
                svcChangedPayload4 = len == 4;
                svcChangedFullRange = len == 4 && data[0] == 0x01 && data[1] == 0x00 && data[2] == 0xFF && data[3] == 0xFF;
              }
            );
          }
        }
        BLERemoteService svc = pc.getService(busySvcUUID);
        BLERemoteCharacteristic bc = svc ? svc.getCharacteristic(busyCharUUID) : BLERemoteCharacteristic();
        BTStatus sub = bc ? bc.subscribe(
                              BLESubscription::Indicate,
                              [&busyIndCount, &busyIndLog](BLERemoteCharacteristic, const uint8_t *data, size_t len, BLESubscription) {
                                int n = busyIndCount.load(std::memory_order_relaxed);
                                if (n < 3) {
                                  busyIndLog[n] = String((const char *)data, len);
                                  busyIndCount.store(n + 1, std::memory_order_release);
                                }
                              }
                            )
                          : BTStatus::NotFound;
        subscribed = (bool)sub;
        if (!sub) {
          Serial.printf("[CLIENT] indication_busy_retry subscribe FAILED: %s\n", sub.toString());
        }
        unsigned long waitStart = millis();
        while (svcChangedRx.load(std::memory_order_relaxed) == 0 && millis() - waitStart < 10000) {
          delay(20);
        }
        BTStatus staleStatus = bc ? bc.subscribe(BLESubscription::Indicate, nullptr) : BTStatus::InvalidState;
        bool staleRejected = staleStatus == BTStatus::InvalidState;
        BTStatus rediscovered = pc.discoverServices();
        svc = rediscovered ? pc.getService(busySvcUUID) : BLERemoteService();
        bc = svc ? svc.getCharacteristic(busyCharUUID) : BLERemoteCharacteristic();
        BTStatus resub = bc ? bc.subscribe(
                                BLESubscription::Indicate,
                                [&busyIndCount, &busyIndLog](BLERemoteCharacteristic, const uint8_t *data, size_t len, BLESubscription) {
                                  int n = busyIndCount.load(std::memory_order_relaxed);
                                  if (n < 3) {
                                    busyIndLog[n] = String((const char *)data, len);
                                    busyIndCount.store(n + 1, std::memory_order_release);
                                  }
                                }
                              )
                            : BTStatus::NotFound;
        subscribed = (bool)resub;
        Serial.printf(
          "[CLIENT] indication_busy_retry stack=%s staleRejected=%d rediscovered=%d resubscribed=%d payload4=%d fullRange=%d\n", BLE.getStackName(), (int)staleRejected,
          (int)(bool)rediscovered, (int)(bool)resub, (int)svcChangedPayload4.load(), (int)svcChangedFullRange.load()
        );
        waitStart = millis();
        while (busyIndCount.load(std::memory_order_acquire) < 3 && millis() - waitStart < 8000) {
          delay(50);
        }
        String received;
        int n = busyIndCount.load(std::memory_order_acquire);
        for (int i = 0; i < n; i++) {
          received += (i > 0) ? "," : "";
          received += busyIndLog[i];
        }
        pc.disconnect();
        delay(500);
        Serial.printf(
          "[CLIENT] indication_busy_retry svcChangedRx=%d svcSubOk=%d busyPayloads=%s\n", svcChangedRx.load(std::memory_order_relaxed), (int)(bool)svcSubStatus,
          received.c_str()
        );
      }
    }
    Serial.printf("[CLIENT] indication_busy_retry found=%d subscribed=%d\n", (int)found, (int)subscribed);
    Serial.println("[CLIENT] indication_busy_retry done");
  }

  // ===========================================================================
  // Case 34: Periodic advertising lifecycle: sync, terminate, sync-lost (BLE5)
  // ===========================================================================
  // Re-sync to the server's periodic train (as in ble5_ext_periodic_adv), then exercise the
  // teardown transitions the happy path never reached: an explicit
  // terminatePeriodicSync and an onPeriodicLost after the server stops the
  // train. Restores a normal stack afterward so memory_release still measures a
  // meaningful free. Self-skips without BLE5.
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus casePeriodicAdvLifecycle(const char *args) {
  (void)args;
  // Case 34: periodic_adv_lifecycle
  {
    bool ble5_ok = false;
#if BLE5_SUPPORTED && BLE_PERIODIC_ADV_SUPPORTED
    BLE.end(false);
    waitBleEnded();
    BTStatus st = BLE.begin("BLE_CLT_P34");
    if (st) {
      volatile bool found = false;
      volatile bool synced = false;
      volatile bool syncAddrMatches = false;
      volatile bool dataRx = false;
      volatile bool lost = false;
      volatile uint16_t syncHandle = 0;
      std::atomic<uint32_t> spuriousSyncs{0};
      BLEScan scan = BLE.getScan();

      // HCI range validation (Core Spec Vol 4, Part E, §7.8.67) and canceled-
      // create callback suppression: failed/canceled sync creation must never
      // invoke onPeriodicSync.
      static const uint8_t kBogusRaw[6] = {0x06, 0x05, 0x04, 0x03, 0x02, 0xC1};
      BTAddress bogusAddr(kBogusRaw, BTAddress::Random);
      bool invalidOk = scan.createPeriodicSync(bogusAddr, 0x10, 0, 1000) == BTStatus::InvalidParam
                       && scan.createPeriodicSync(bogusAddr, 1, 0x01F4, 1000) == BTStatus::InvalidParam
                       && scan.createPeriodicSync(bogusAddr, 1, 0, 50) == BTStatus::InvalidParam;
      scan.onPeriodicSync([&spuriousSyncs](uint16_t, uint8_t, const BTAddress &, BLEPhy, uint16_t) {
        spuriousSyncs.fetch_add(1);
      });
      BTStatus bogusCreate = scan.createPeriodicSync(bogusAddr, 1, 0, 200);
      BTStatus bogusCancel = bogusCreate ? scan.cancelPeriodicSyncCreate() : BTStatus::Fail;
      delay(150);
      Serial.printf(
        "[CLIENT] periodic_adv_lifecycle precheck invalid=%d cancel=%d spurious=%lu\n", (int)invalidOk, (int)(bogusCreate && bogusCancel), (unsigned long)spuriousSyncs.load()
      );

      scan.onResult([&](BLEAdvertisedDevice dev) {
        if (!found && dev.getName() == targetName) {
          found = true;
          targetAddr = dev.getAddress();
          scan.createPeriodicSync(targetAddr, 1);
        }
      });
      scan.onPeriodicSync([&](uint16_t handle, uint8_t sid, const BTAddress &addr, BLEPhy phy, uint16_t interval) {
        syncAddrMatches = addr == targetAddr;
        synced = true;
        syncHandle = handle;
      });
      scan.onPeriodicReport([&](uint16_t h, int8_t rssi, int8_t txPower, const uint8_t *data, size_t len) {
        dataRx = true;
      });
      scan.onPeriodicLost([&](uint16_t h) {
        lost = true;
      });
      scan.startExtended(26000);
      // Wait for sync + first report.
      for (int i = 0; i < 150 && !(synced && dataRx); i++) {
        delay(100);
      }
      Serial.printf("[CLIENT] periodic_adv_lifecycle synced=%d dataRx=%d addrMatch=%d\n", (int)synced, (int)dataRx, (int)syncAddrMatches);
      ble5_ok = synced && dataRx;

      // Observe supervision-timeout sync-lost once the server stops the train.
      for (int i = 0; i < 120 && !lost; i++) {
        delay(100);
      }
      // Explicit terminate transition (returns fail if the sync was already
      // lost above. Both outcomes are reported for the teardown-coverage gate).
      BTStatus tt = BTStatus::Fail;
      if (synced) {
        tt = scan.terminatePeriodicSync(syncHandle);
      }
      Serial.printf("[CLIENT] periodic_adv_lifecycle lost=%d terminateOk=%d\n", (int)lost, (int)(bool)tt);
      scan.stop();

      // Restore a normal stack so memory_release measures a meaningful free.
      BLE.end(false);
      waitBleEnded();
      (void)BLE.begin("BLE_CLT");
    }
#endif
    if (!ble5_ok) {
      Serial.println("[CLIENT] periodic_adv_lifecycle BLE5 not supported, skipping");
    }
    Serial.println("[CLIENT] periodic_adv_lifecycle done");
  }

  // ===========================================================================
  // Case 35: CCCD bit routing, in-flight removeService, read-timeout recover,
  //           notify flood
  // ===========================================================================
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus casePendingSendEdges(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 35: pending_send_edges
  {
    delay(2000);
    bool found = scanForServer();
    std::atomic<int> peerNotify{0};
    std::atomic<int> peerIndicate{0};
    std::atomic<int> floodCount{0};
    std::atomic<int> queueIndicate{0};
    std::atomic<bool> callbackCommandAttempted{false};
    std::atomic<int> callbackCommandAccepted{0};
    std::atomic<int> callbackCommandBusy{0};
    std::atomic<int> callbackCommandOther{0};
    bool pendingBluedroid = strcmp(BLE.getStackName(), "Bluedroid") == 0;
    BLERemoteCharacteristic::NotifyCallback onPeer = [&peerNotify, &peerIndicate, &floodCount, &callbackCommandAttempted, &callbackCommandAccepted,
                                                      &callbackCommandBusy, &callbackCommandOther,
                                                      pendingBluedroid](BLERemoteCharacteristic chr, const uint8_t *, size_t, BLESubscription kind) {
      if (kind == BLESubscription::Notify) {
        bool expected = false;
        if (callbackCommandAttempted.compare_exchange_strong(expected, true)) {
          const int attempts = pendingBluedroid ? 10 : 9;
          for (int i = 0; i < attempts; i++) {
            BTStatus status = chr.writeValue("callback-command", false);
            if (status) {
              callbackCommandAccepted.fetch_add(1, std::memory_order_relaxed);
            } else if (status == BTStatus::Busy) {
              callbackCommandBusy.fetch_add(1, std::memory_order_relaxed);
            } else {
              callbackCommandOther.fetch_add(1, std::memory_order_relaxed);
            }
          }
          if (!pendingBluedroid) {
            BLEHooks.remote.holdWriteResponseRetirement.store(false, std::memory_order_relaxed);
          }
        }
        if (peerNotify.fetch_add(1, std::memory_order_relaxed) > 0) {
          floodCount.fetch_add(1, std::memory_order_relaxed);
        }
      } else {
        peerIndicate.fetch_add(1, std::memory_order_relaxed);
      }
    };
    bool connected = false;
    BLEClient c1;
    BLERemoteCharacteristic peer;
    BLERemoteCharacteristic queue;
    if (found) {
      c1 = BLE.createClient();
      installClientCallbacks(c1);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = c1.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (cs) {
        BLERemoteService edge = c1.getService(edgeSvcUUID);
        peer = edge ? edge.getCharacteristic(peerCharUUID) : BLERemoteCharacteristic();
        BLERemoteService qsvc = c1.getService(queueSvcUUID);
        queue = qsvc ? qsvc.getCharacteristic(queueCharUUID) : BLERemoteCharacteristic();
        // Arm the passive indication channel first. The peer notification
        // callback deliberately submits Write Commands from the stack task. It
        // must not race this unrelated blocking CCCD write.
        if (queue) {
          (void)queue.subscribe(BLESubscription::Indicate, [&queueIndicate](BLERemoteCharacteristic, const uint8_t *, size_t, BLESubscription) {
            queueIndicate.fetch_add(1, std::memory_order_relaxed);
          });
        }
        BLEHooks.remote.writeCommandOverlappedWaiter.store(false, std::memory_order_relaxed);
        BLEHooks.remote.holdWriteResponseRetirement.store(false, std::memory_order_relaxed);
        BLEHooks.remote.writeCommandSubmitFailures.store(pendingBluedroid ? 1 : 0, std::memory_order_relaxed);
        BLEHooks.remote.writeCommandCompletionFailures.store(pendingBluedroid ? 1 : 0, std::memory_order_relaxed);
        BLEHooks.remote.writeResponseStatusPreserved.store(!pendingBluedroid, std::memory_order_relaxed);
        BLEHooks.remote.combinedWriteOwnerObserved.store(!pendingBluedroid, std::memory_order_relaxed);
        BLEHooks.remote.combinedWriteOwnerHeld.store(true, std::memory_order_relaxed);
        connected = peer && (bool)peer.subscribe(BLESubscription::Notify, onPeer);
        bool failOk = false;
#if BLE_VALIDATION_HOOKS
        if (connected) {
          (void)peer.unsubscribe();
          BLEHooks.remote.injectCccdWriteFail.store(true, std::memory_order_relaxed);
          failOk = peer.subscribe(BLESubscription::Notify, onPeer) != BTStatus::OK;
        }
        Serial.printf("[CLIENT] pending_send_edges rollbackReady fail=%d\n", (int)failOk);
#else
        failOk = true;
        Serial.printf("[CLIENT] pending_send_edges rollbackReady fail=1\n");
#endif
        BLEHooks.remote.holdWriteResponseRetirement.store(pendingBluedroid, std::memory_order_relaxed);
        BTStatus resub = BTStatus::Fail;
        if (peer) {
          resub = peer.subscribe(BLESubscription::Notify, onPeer);
          connected = (bool)resub;
        }
        Serial.printf("[CLIENT] pending_send_edges subscribeRollback fail=%d resub=%d\n", (int)failOk, (int)connected);
        BLEHooks.remote.holdWriteResponseRetirement.store(false, std::memory_order_relaxed);
      }
    }
    unsigned long start = millis();
    while (peerNotify.load() == 0 && millis() - start < 15000) {
      delay(50);
    }
    bool bluedroidCommands = pendingBluedroid;
    bool callbackOverlap = !bluedroidCommands || BLEHooks.remote.writeCommandOverlappedWaiter.load(std::memory_order_relaxed);
    bool callbackStateClean = BLEHooks.remote.writeResponseStatusPreserved.load(std::memory_order_relaxed)
                              && BLEHooks.remote.combinedWriteOwnerObserved.load(std::memory_order_relaxed)
                              && BLEHooks.remote.combinedWriteOwnerHeld.load(std::memory_order_relaxed);
    bool callbackCommandsClean =
      callbackOverlap && callbackStateClean && callbackCommandAttempted.load()
      && ((bluedroidCommands && callbackCommandAccepted.load() == 8 && callbackCommandBusy.load() == 1
           && callbackCommandOther.load() == 1)
          || (!bluedroidCommands && callbackCommandAccepted.load() == 9 && callbackCommandBusy.load() == 0
              && callbackCommandOther.load() == 0));
    Serial.printf(
      "[CLIENT] pending_send_edges callback commands clean=%d overlap=%d state=%d accepted=%d busy=%d other=%d\n", (int)callbackCommandsClean, (int)callbackOverlap,
      (int)callbackStateClean, callbackCommandAccepted.load(), callbackCommandBusy.load(), callbackCommandOther.load()
    );
    start = millis();
    while (floodCount.load() < 32 && millis() - start < 20000) {
      if (peer) {
        (void)peer.readValue(500);
      }
      delay(20);
    }
    if (peer) {
      (void)peer.subscribe(BLESubscription::Indicate, onPeer);
    }
    start = millis();
    while (peerIndicate.load() == 0 && millis() - start < 15000) {
      delay(50);
    }
    Serial.printf(
      "[CLIENT] pending_send_edges found=%d connected=%d notify=%d indicate=%d\n", (int)found, (int)connected, (int)peerNotify.load(), (int)peerIndicate.load()
    );
    if (peer) {
      (void)peer.subscribe(BLESubscription::Notify | BLESubscription::Indicate, onPeer);
    }
    Serial.println("[CLIENT] pending_send_edges mixedCccd armed=1");
    Serial.printf("[CLIENT] pending_send_edges flood=%d\n", (int)floodCount.load());

    // Wait for all queued indications before the harness arms the deterministic
    // read/remove barrier on the server.
    start = millis();
    while (queueIndicate.load() < 9 && millis() - start < 10000) {
      delay(20);
    }
    delay(200);
    Serial.printf("[CLIENT] pending_send_edges queueRx=%d\n", (int)queueIndicate.load());
    (void)waitHostToken("PENDING_READ_REMOVE_GO", 120000, doneSeen);

    struct LocalReadRemoveRace {
      BLERemoteCharacteristic chr;
      std::atomic<bool> done{false};
      std::atomic<uint32_t> attempts{0};
    };
    static LocalReadRemoveRace readRemoveRace;
    readRemoveRace.chr = queue;
    readRemoveRace.done.store(false, std::memory_order_relaxed);
    readRemoveRace.attempts.store(0, std::memory_order_relaxed);
    bool readRemoveCreated = queue
                             && xTaskCreate(
                                  [](void *arg) {
                                    auto *race = static_cast<LocalReadRemoveRace *>(arg);
                                    (void)race->chr.readValue(5000);
                                    race->attempts = 1;
                                    race->done.store(true, std::memory_order_release);
                                    vTaskDelete(nullptr);
                                  },
                                  "gatt-read-rm", 4096, &readRemoveRace, 1, nullptr
                                ) == pdPASS;
    Serial.printf("[CLIENT] pending_send_edges localReadRemove armed=%d\n", (int)readRemoveCreated);
    unsigned long readRemoveDeadline = millis() + 3000;
    while (readRemoveCreated && !readRemoveRace.done.load(std::memory_order_acquire) && millis() < readRemoveDeadline) {
      delay(1);
    }
    bool readRemoveClean =
      readRemoveCreated && readRemoveRace.done.load(std::memory_order_acquire) && readRemoveRace.attempts.load() > 0 && heap_caps_check_integrity_all(true);
    Serial.printf("[CLIENT] pending_send_edges localReadRemove clean=%d attempts=%lu\n", (int)readRemoveClean, (unsigned long)readRemoveRace.attempts.load());
    if (readRemoveRace.done.load(std::memory_order_acquire)) {
      readRemoveRace.chr = BLERemoteCharacteristic();
    }

    bool timeoutEmpty = false;
    bool timeoutOverlapRejected = false;
    bool rereadOk = false;
    bool writeCommandLateIsolated = true;
    bool writeLateIsolated = true;
    if (connected) {
      {
        BLERemoteService edge = c1.getService(edgeSvcUUID);
        BLERemoteCharacteristic tc = edge ? edge.getCharacteristic(timeoutCharUUID) : BLERemoteCharacteristic();
        String first = tc ? tc.readValue(200) : String();
        timeoutEmpty = first.length() == 0;
        String overlap = tc ? tc.readValue(200) : String();
        timeoutOverlapRejected = strcmp(BLE.getStackName(), "Bluedroid") != 0 || overlap.length() == 0;
      }
      delay(600);
      (void)c1.discoverServices();
      BLERemoteService edge = c1.getService(edgeSvcUUID);
      BLERemoteCharacteristic tc = edge ? edge.getCharacteristic(timeoutCharUUID) : BLERemoteCharacteristic();
      peer = edge ? edge.getCharacteristic(peerCharUUID) : BLERemoteCharacteristic();
      String second = tc ? tc.readValue(3000) : String();
      rereadOk = second == "timeout_ok";
      if (tc && strcmp(BLE.getStackName(), "Bluedroid") == 0) {
        BLEHooks.remote.holdWriteCommandCompletion.store(true, std::memory_order_relaxed);
        BTStatus firstCommand = tc.writeValue("late-command-1", false);
        BTStatus overlapCommand = tc.writeValue("late-command-2", false);
        BLEHooks.remote.releaseWriteCommandCompletion.store(true, std::memory_order_relaxed);
        BTStatus recoveredCommand = BTStatus::Busy;
        for (int retry = 0; retry < 1000 && recoveredCommand == BTStatus::Busy; retry++) {
          recoveredCommand = tc.writeValue("late-command-3", false);
          if (recoveredCommand == BTStatus::Busy) {
            delay(1);
          }
        }
        writeCommandLateIsolated = firstCommand == BTStatus::OK && overlapCommand == BTStatus::Busy && recoveredCommand == BTStatus::OK;

        BLEHooks.remote.writeTimeoutMs.store(200, std::memory_order_relaxed);
        BTStatus firstWrite = BTStatus::Busy;
        for (int retry = 0; retry < 1000 && firstWrite == BTStatus::Busy; retry++) {
          firstWrite = tc.writeValue("late-write-1", true);
          if (firstWrite == BTStatus::Busy) {
            delay(1);
          }
        }
        BTStatus overlapWrite = tc.writeValue("late-write-2", true);
        BTStatus recoveredWrite = BTStatus::Busy;
        for (int retry = 0; retry < 2000 && recoveredWrite == BTStatus::Busy; retry++) {
          recoveredWrite = tc.writeValue("late-write-3", true);
          if (recoveredWrite == BTStatus::Busy) {
            delay(1);
          }
        }
        writeLateIsolated = firstWrite == BTStatus::Timeout && overlapWrite == BTStatus::Busy && recoveredWrite == BTStatus::OK;
      }
    }
    Serial.printf(
      "[CLIENT] pending_send_edges timeoutEmpty=%d overlapRejected=%d reread=%d commandLateIsolated=%d writeLateIsolated=%d\n", (int)timeoutEmpty,
      (int)timeoutOverlapRejected, (int)rereadOk, (int)writeCommandLateIsolated, (int)writeLateIsolated
    );
    BTStatus restoreNotify = peer ? peer.subscribe(BLESubscription::Notify, onPeer) : BTStatus::NotFound;
    BTStatus dropStatus = peer ? peer.writeValue("drop_pending", false) : BTStatus::NotFound;
    Serial.printf("[CLIENT] pending_send_edges notifyTeardown trigger=%d\n", (int)(restoreNotify && dropStatus));
    (void)waitHostToken("PENDING_DISCONNECT_GO", 120000, doneSeen);
    bool pendingOwnerArmed = true;
    bool disconnected = false;
    if (peer && strcmp(BLE.getStackName(), "Bluedroid") == 0) {
      static std::atomic<bool> pendingOwnerDisconnected{false};
      pendingOwnerDisconnected.store(false, std::memory_order_relaxed);
      c1.onDisconnect([](BLEClient, const BLEConnInfo &, uint8_t) {
        pendingOwnerDisconnected.store(true, std::memory_order_release);
      });
      BLEHooks.remote.holdWriteCommandCompletion.store(true, std::memory_order_relaxed);
      pendingOwnerArmed = (bool)peer.writeValue("owner-drop", false);
      peer = BLERemoteCharacteristic();
      queue = BLERemoteCharacteristic();
      c1 = BLEClient();
      Serial.println("[CLIENT] pending_send_edges owner handles dropped=1");
      unsigned long ownerDropDeadline = millis() + 10000;
      while (!pendingOwnerDisconnected.load(std::memory_order_acquire) && millis() < ownerDropDeadline) {
        delay(1);
      }
      disconnected = pendingOwnerDisconnected.load(std::memory_order_acquire);
    } else {
      BTStatus dropLink = c1.disconnect();
      disconnected = dropLink && !c1.isConnected();
    }
    Serial.printf(
      "[CLIENT] pending_send_edges notifyTeardown armed=%d pendingOwner=%d disconnected=%d\n", (int)(restoreNotify && dropStatus), (int)pendingOwnerArmed,
      (int)disconnected
    );

    bool terminalShutdownSupported = strcmp(BLE.getStackName(), "Bluedroid") == 0;
    bool terminalShutdownClean = !terminalShutdownSupported;
    if (terminalShutdownSupported) {
      BLEClient terminalClient = BLE.createClient();
      BTStatus terminalConnect = BTStatus::Fail;
      for (int retry = 0; retry < 5 && !terminalConnect; retry++) {
        terminalConnect = terminalClient.connect(targetAddr);
        if (!terminalConnect) {
          delay(100);
        }
      }
      BLERemoteService terminalService = terminalConnect ? terminalClient.getService(edgeSvcUUID) : BLERemoteService();
      BLERemoteCharacteristic terminalChar = terminalService ? terminalService.getCharacteristic(timeoutCharUUID) : BLERemoteCharacteristic();

      // Force xTaskCreate failure once. The synchronous GAP-disconnect fallback
      // must retain the client until its native disconnect callback arrives.
      BLEHooks.gatt.terminalWorkerStartFailures.store(1);
      BLEHooks.gatt.forceTerminalClose.store(true);
      BTStatus fallbackWrite = terminalChar ? terminalChar.writeValue("terminal-fallback", false) : BTStatus::NotFound;
      unsigned long fallbackDeadline = millis() + 5000;
      while (terminalClient.isConnected() && millis() < fallbackDeadline) {
        delay(1);
      }
      bool fallbackClean = fallbackWrite && !terminalClient.isConnected() && BLEHooks.gatt.terminalWorkerStartFailures.load() == 0;
      BLEHooks.gatt.forceTerminalClose.store(false);
      terminalService = BLERemoteService();
      terminalChar = BLERemoteCharacteristic();
      terminalConnect = BTStatus::Fail;
      for (int retry = 0; retry < 5 && !terminalConnect; retry++) {
        terminalConnect = terminalClient.connect(targetAddr);
        if (!terminalConnect) {
          delay(100);
        }
      }
      terminalService = terminalConnect ? terminalClient.getService(edgeSvcUUID) : BLERemoteService();
      terminalChar = terminalService ? terminalService.getCharacteristic(timeoutCharUUID) : BLERemoteCharacteristic();

      BLEHooks.gatt.terminalWorkerEntered.store(false);
      BLEHooks.gatt.terminalShutdownEntered.store(false);
      BLEHooks.gatt.holdTerminalWorker.store(true);
      BLEHooks.gatt.forceTerminalClose.store(true);
      BTStatus terminalWrite = terminalChar ? terminalChar.writeValue("terminal-shutdown", false) : BTStatus::NotFound;
      unsigned long terminalWorkerDeadline = millis() + 5000;
      while (!BLEHooks.gatt.terminalWorkerEntered.load() && millis() < terminalWorkerDeadline) {
        delay(1);
      }
      bool workerEntered = BLEHooks.gatt.terminalWorkerEntered.load();
      BLEHooks.gatt.forceTerminalClose.store(false);
      terminalChar = BLERemoteCharacteristic();
      terminalService = BLERemoteService();
      terminalClient = BLEClient();

      static BLEStreamShutdownRaceJob terminalShutdownRace;
      terminalShutdownRace.hostEndDone.store(false);
      bool hostTaskStarted = workerEntered && xTaskCreate(bleStreamShutdownRaceHostTask, "gatt-host-end", 6144, &terminalShutdownRace, 1, nullptr) == pdPASS;
      unsigned long terminalShutdownDeadline = millis() + 5000;
      while (hostTaskStarted && !BLEHooks.gatt.terminalShutdownEntered.load() && millis() < terminalShutdownDeadline) {
        delay(1);
      }
      bool shutdownEntered = BLEHooks.gatt.terminalShutdownEntered.load();
      bool shutdownBlocked = shutdownEntered && !terminalShutdownRace.hostEndDone.load();
      BLEHooks.gatt.holdTerminalWorker.store(false);
      while (hostTaskStarted && !terminalShutdownRace.hostEndDone.load()) {
        delay(1);
      }
      if (!hostTaskStarted) {
        BLE.end(false);
      }
      BTStatus terminalRebegin = BLE.begin(targetName + "_client_terminal_reinit");
      terminalShutdownClean = fallbackClean && terminalWrite && workerEntered && hostTaskStarted && shutdownBlocked && terminalShutdownRace.hostEndDone.load()
                              && terminalRebegin && heap_caps_check_integrity_all(true);
    }
    Serial.printf("[CLIENT] pending_send_edges terminalShutdown supported=%d clean=%d\n", (int)terminalShutdownSupported, (int)terminalShutdownClean);

    BLEStream shutdownClient;
    BTStatus shutdownConnect = BTStatus::Fail;
    for (int shutdownAttempt = 0; shutdownAttempt < 10 && !shutdownConnect; shutdownAttempt++) {
      shutdownConnect = shutdownClient.beginClient(targetAddr, 5000);
      if (!shutdownConnect) {
        delay(250);
      }
    }
    Serial.printf("[CLIENT] pending_send_edges BLEStream final release connected=%d\n", (int)(bool)shutdownConnect);
    bool pendingStreamReleaseGo = false;
    while (shutdownConnect && !pendingStreamReleaseGo && !doneSeen) {
      readHostLines("PENDING_STREAM_RELEASE_GO", &pendingStreamReleaseGo, doneSeen);
      delay(1);
    }
    static BLEStreamShutdownRaceJob streamShutdownRace;
    streamShutdownRace.stream = &shutdownClient;
    streamShutdownRace.streamEndDone.store(false);
    streamShutdownRace.hostEndDone.store(false);
    BLEHooks.stream.finalRoleReleaseReached.store(false);
    BLEHooks.stream.hostShutdownEntered.store(false);
    BLEHooks.stream.holdFinalRoleRelease.store(true);
    bool streamTaskStarted = shutdownConnect && xTaskCreate(bleStreamShutdownRaceEndTask, "stream-final-end", 6144, &streamShutdownRace, 1, nullptr) == pdPASS;
    unsigned long releaseDeadline = millis() + 5000;
    while (streamTaskStarted && !BLEHooks.stream.finalRoleReleaseReached.load() && millis() < releaseDeadline) {
      delay(1);
    }
    bool finalReleaseReached = BLEHooks.stream.finalRoleReleaseReached.load();
    bool streamHostTaskStarted =
      finalReleaseReached && xTaskCreate(bleStreamShutdownRaceHostTask, "stream-host-end", 6144, &streamShutdownRace, 1, nullptr) == pdPASS;
    unsigned long hostDeadline = millis() + 5000;
    while (streamHostTaskStarted && !BLEHooks.stream.hostShutdownEntered.load() && millis() < hostDeadline) {
      delay(1);
    }
    bool streamHostEntered = BLEHooks.stream.hostShutdownEntered.load();
    bool streamHostBlocked = streamHostEntered && !streamShutdownRace.hostEndDone.load() && !streamShutdownRace.streamEndDone.load();
    BLEHooks.stream.holdFinalRoleRelease.store(false);
    while (streamTaskStarted && !streamShutdownRace.streamEndDone.load()) {
      delay(1);
    }
    while (streamHostTaskStarted && !streamShutdownRace.hostEndDone.load()) {
      delay(1);
    }
    if (!streamTaskStarted) {
      shutdownClient.end();
    }
    if (!streamHostTaskStarted) {
      BLE.end(false);
    }
    BTStatus streamShutdownRebegin = BLE.begin(targetName + "_client_stream_reinit");
    bool streamShutdownClean = shutdownConnect && streamTaskStarted && streamHostTaskStarted && finalReleaseReached && streamHostBlocked
                               && streamShutdownRace.streamEndDone.load() && streamShutdownRace.hostEndDone.load() && streamShutdownRebegin
                               && heap_caps_check_integrity_all(true);
    Serial.printf("[CLIENT] pending_send_edges BLEStream final release clean=%d\n", (int)streamShutdownClean);
    delay(300);
    Serial.println("[CLIENT] pending_send_edges done");
  }

  // ===== Case 36: Directed high-duty advertising + OOB reject =====
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseDirectedAdvAndOob(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 36: directed_adv_and_oob
  {
    // Standalone, learn the server address while it still advertises normally.
    // The host only tells the server to start directed advertising after the
    // addr line below, so directed advertising has not started yet.
    (void)scanForServer();
    Serial.printf("[CLIENT] directed_adv_and_oob addr=%s\n", BLE.getAddress().toString().c_str());
    (void)waitHostToken("DIRECTED_CONNECT_GO", 15000, doneSeen);
    clientAuthCompleteFired = false;
    clientLastAuthSuccess = false;
    BLEClient dc = BLE.createClient();
    installClientCallbacks(dc);
    BTStatus dcs = dc.connect(targetAddr);
    Serial.printf("[CLIENT] directed_adv_and_oob directed connected=%d\n", (int)(bool)dcs);
    if (dcs) {
      dc.disconnect();
      delay(300);
    }
    (void)waitHostToken("DIRECTED_OOB_GO", 20000, doneSeen);
#if BLE_VALIDATION_HOOKS
    BLEHooks.security.advertiseOob.store(true, std::memory_order_relaxed);
#endif
    BLESecurity sec = BLE.getSecurity();
    (void)sec.deleteAllBonds();
    sec.setAuthenticationMode(true, true, false);
    auto oobAttempt = [&](const char *tag) {
      clientAuthCompleteFired = false;
      clientLastAuthSuccess = false;
      (void)sec.deleteAllBonds();
      delay(300);
      bool found = scanForServer();
      bool connected = false;
      bool readOk = false;
      bool enc = false;
      bool bond = false;
      if (found) {
        BLEClient rc = BLE.createClient();
        installClientCallbacks(rc);
        BTStatus cs = rc.connect(targetAddr);
        connected = (bool)cs;
        if (cs) {
          (void)rc.secureConnection();
          uint32_t deadline = millis() + 10000;
          while (!clientAuthCompleteFired && (int32_t)(deadline - millis()) > 0) {
            delay(20);
          }
          BLERemoteService svc = rc.getService(serviceUUID);
          if (svc) {
            BLERemoteCharacteristic sc = svc.getCharacteristic(secureCharUUID);
            if (sc) {
              String v = sc.readValue();
              readOk = (v.length() > 0);
            }
          }
          BLEConnInfo ci = rc.getConnInfo();
          enc = ci.isEncrypted();
          bond = ci.isBonded();
          rc.disconnect();
          delay(500);
        }
      }
      Serial.printf(
        "[CLIENT] directed_adv_and_oob %s found=%d connected=%d readOk=%d enc=%d bond=%d authFired=%d authSuccess=%d\n", tag, (int)found, (int)connected, (int)readOk,
        (int)enc, (int)bond, (int)clientAuthCompleteFired, (int)clientLastAuthSuccess
      );
    };
    oobAttempt("oobLegacy");
    (void)waitHostToken("DIRECTED_OOB_SC_GO", 20000, doneSeen);
    sec.setAuthenticationMode(true, true, true);
    oobAttempt("oobSc");
#if BLE_VALIDATION_HOOKS
    BLEHooks.security.advertiseOob.store(false, std::memory_order_relaxed);
#endif
    sec.setAuthenticationMode(true, true, true);
    Serial.println("[CLIENT] directed_adv_and_oob done");
  }

  // ===== Case 37: concurrent full-MTU writers on one L2CAP CoC =====
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseL2capFullMtu(const char *args) {
  (void)args;
  // Case 37: l2cap_full_mtu
  {
    bool l2cap_supported = false;
#if BLE_L2CAP_SUPPORTED
    l2cap_supported = true;
    delay(1500);
    bool found = scanForServer();
    Serial.printf("[CLIENT] l2cap_full_mtu rescan found=%d\n", (int)found);
    if (found) {
      BLEClient fc = BLE.createClient();
      installClientCallbacks(fc);
      BTStatus cs = BTStatus::Fail;
      for (int attempt = 0; attempt < 6; attempt++) {
        cs = fc.connect(targetAddr);
        if (cs) {
          break;
        }
        delay(500);
      }
      if (!cs) {
        Serial.printf("[CLIENT] l2cap_full_mtu connect FAILED: %s\n", cs.toString());
      } else {
        BLEL2CAPChannel ch;
        volatile uint32_t echoOk[2] = {0, 0};
        for (int attempt = 0; attempt < 4 && !ch; attempt++) {
          ch = BLE.connectL2CAP(fc.getHandle(), L2CAP_FULL_PSM, L2CAP_FULL_MTU);
          if (!ch) {
            delay(250);
          }
        }
        if (!ch || !ch.isConnected()) {
          Serial.println("[CLIENT] l2cap_full_mtu L2CAP open FAILED");
        } else {
          Serial.println("[CLIENT] l2cap_full_mtu L2CAP channel connected");
          ch.onData([&echoOk](BLEL2CAPChannel, const uint8_t *data, size_t len) {
            if (len != L2CAP_FULL_MTU || data[0] > 1) {
              return;
            }
            uint8_t index = data[0];
            uint8_t seq = data[1];
            for (size_t n = 2; n < len; n++) {
              if (data[n] != (uint8_t)(index * 31u + seq + n)) {
                return;
              }
            }
            echoOk[index] = echoOk[index] + 1;
          });
          // Packaged NimBLE builds set CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM=1, so
          // concurrent CoC channels are impossible. Two writer tasks on the
          // one channel still stress full-MTU SDU pool sizing and serialized
          // TX mbuf ownership.
          static L2CAPFullMtuJob jobs[2];
          for (int i = 0; i < 2; i++) {
            jobs[i] = L2CAPFullMtuJob{};
            jobs[i].channel = ch;
            jobs[i].index = (uint8_t)i;
            xTaskCreate(l2capFullMtuWriteTask, "l2fmtu", 4096, &jobs[i], 5, nullptr);
          }
          unsigned long deadline = millis() + 20000;
          while (millis() < deadline) {
            if (jobs[0].done && jobs[1].done && echoOk[0] >= (uint32_t)L2CAP_FULL_SDUS && echoOk[1] >= (uint32_t)L2CAP_FULL_SDUS) {
              break;
            }
            delay(20);
          }
          uint32_t sent = jobs[0].sent + jobs[1].sent;
          uint32_t writeOk = jobs[0].writeOk + jobs[1].writeOk;
          uint32_t echoes = echoOk[0] + echoOk[1];
          Serial.printf(
            "[CLIENT] l2cap_full_mtu result ch=1 sent=%lu writeOk=%lu echoOk=%lu heap=%d\n", (unsigned long)sent, (unsigned long)writeOk, (unsigned long)echoes,
            (int)heap_caps_check_integrity_all(true)
          );
          ch.disconnect();
        }
        fc.disconnect();
        delay(300);
      }
    }
#endif
    if (!l2cap_supported) {
      Serial.println("[CLIENT] l2cap_full_mtu L2CAP not supported, skipping");
    }
    Serial.println("[CLIENT] l2cap_full_mtu done");
  }

  // ===== Case 38: Bonded CCCD persistence and restoration =====
  return finishCase(TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBondedCccdPersistence(const char *args) {
  (void)args;
  bool doneSeen = false;
  // Case 38: bonded_cccd_persistence
  {
    std::atomic<bool> p38AuthDone{false};
    std::atomic<bool> p38AuthOk{false};
    BLESecurity sec = BLE.getSecurity();
    sec.resetCallbacks();
    sec.setIOCapability(BLEIOCapability::NoInputNoOutput);
    sec.onAuthenticationComplete([&](const BLEConnInfo &, bool success) {
      p38AuthOk.store(success, std::memory_order_relaxed);
      p38AuthDone.store(true, std::memory_order_release);
    });

    // Highest BOND_CCCD_STEP_<n> received so far. Steps are kept across waits, so a
    // step that arrives before its wait starts is not lost.
    int highestStep = 0;
    // "BOND_CCCD_STEP_<n>" has a digit right after the prefix, which
    // testSelectorPrefixMatches() does not accept, so match the prefix directly.
    auto waitStep = [&](int target, uint32_t timeoutMs = 30000) -> bool {
      unsigned long deadline = millis() + timeoutMs;
      char line[TEST_SELECTOR_LINE_BUF_SIZE];
      while (highestStep < target && !doneSeen && (int32_t)(deadline - millis()) > 0) {
        if (testSelectorReadLine(line, sizeof(line))) {
          if (strcmp(line, "CASE_DONE") == 0) {
            doneSeen = true;
          } else if (strncmp(line, "BOND_CCCD_STEP_", 15) == 0) {
            int step = atoi(line + 15);
            if (step > highestStep) {
              highestStep = step;
            }
          }
        } else {
          delay(10);
        }
      }
      return highestStep >= target;
    };
    auto connectRetry = [&](BLEClient &c) -> bool {
      for (int attempt = 0; attempt < 6; attempt++) {
        if (c.connect(targetAddr)) {
          return true;
        }
        delay(250);
      }
      return false;
    };
    auto secureLink = [&](BLEClient &c) -> bool {
      p38AuthDone.store(false, std::memory_order_release);
      p38AuthOk.store(false, std::memory_order_relaxed);
      if (!sec.startSecurity(c.getConnInfo())) {
        return false;
      }
      unsigned long dl = millis() + 10000;
      while (!p38AuthDone.load(std::memory_order_acquire) && (int32_t)(dl - millis()) > 0) {
        delay(10);
      }
      return p38AuthDone.load(std::memory_order_acquire) && p38AuthOk.load(std::memory_order_relaxed);
    };
    auto readCccd = [](BLERemoteCharacteristic &chr, uint16_t &outVal) -> bool {
      outVal = 0xFFFF;
      if (!chr) {
        return false;
      }
      BLERemoteDescriptor dsc = chr.getDescriptor(BLEUUID::from16(0x2902));
      if (!dsc) {
        return false;
      }
      uint16_t val = dsc.readUInt16();
      size_t rawLen = 0;
      (void)dsc.readRawData(&rawLen);
      if (rawLen != 2) {
        return false;
      }
      outVal = val;
      return true;
    };

    // Step 1: Unbonded connection must NOT persist CCCD.
    if (waitStep(1)) {
      (void)sec.deleteAllBonds();
      sec.setAuthenticationMode(false, false, true);
      bool found = scanForServer();
      bool enc1 = false;
      bool bond1 = true;
      bool preOk = false;
      uint16_t preVal = 0xFFFF;
      bool postOk = false;
      uint16_t postVal = 0xFFFF;
      if (found) {
        BLEClient c1 = BLE.createClient();
        if (connectRetry(c1)) {
          BLERemoteService svc = c1.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          if (nChr) {
            (void)nChr.subscribe(BLESubscription::Notify);
          }
          (void)secureLink(c1);
          BLEConnInfo ci = c1.getConnInfo();
          enc1 = ci.isEncrypted();
          bond1 = ci.isBonded();
          c1.disconnect();
          delay(250);
        }
        BLEClient c2 = BLE.createClient();
        if (connectRetry(c2)) {
          BLERemoteService svc = c2.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          preOk = readCccd(nChr, preVal);
          (void)secureLink(c2);
          postOk = readCccd(nChr, postVal);
          c2.disconnect();
          delay(250);
        }
      }
      Serial.printf(
        "[CLIENT] bonded_cccd_persistence unbonded found=%d enc1=%d bond1=%d preOk=%d preVal=%u postOk=%d postVal=%u\n", (int)found, (int)enc1, (int)bond1, (int)preOk,
        (unsigned)preVal, (int)postOk, (unsigned)postVal
      );
    }

    // Step 3: Subscribe notifyChr BEFORE bonding, bond, subscribe bothChr AFTER bonding, disconnect.
    if (waitStep(3)) {
      sec.setAuthenticationMode(true, false, true);
      BLEClient c3 = BLE.createClient();
      bool bond = false;
      bool subN = false;
      bool subB = false;
      if (connectRetry(c3)) {
        BLERemoteService svc = c3.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        BLERemoteCharacteristic bChr = svc ? svc.getCharacteristic(bondCccdBothUUID) : BLERemoteCharacteristic();
        subN = nChr && (bool)nChr.subscribe(BLESubscription::Notify);
        (void)secureLink(c3);
        bond = c3.getConnInfo().isBonded();
        subB = bChr && (bool)bChr.subscribe(BLESubscription::Notify | BLESubscription::Indicate);
        c3.disconnect();
        delay(250);
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence paired bond=%d subN=%d subB=%d\n", (int)bond, (int)subN, (int)subB);
    }

    // Steps 5, 7, 9: Reconnect c4 WITHOUT calling subscribe(), verify pre-enc=0, post-enc=restored, then update & disconnect.
    if (waitStep(5)) {
      BLEClient c4 = BLE.createClient();
      BLERemoteService svc;
      BLERemoteCharacteristic nChr;
      BLERemoteCharacteristic bChr;
      bool preOkN = false, preOkB = false;
      uint16_t preValN = 0xFFFF, preValB = 0xFFFF;
      if (connectRetry(c4)) {
        svc = c4.getService(bondCccdSvcUUID);
        nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        bChr = svc ? svc.getCharacteristic(bondCccdBothUUID) : BLERemoteCharacteristic();
        preOkN = readCccd(nChr, preValN);
        preOkB = readCccd(bChr, preValB);
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence preEnc okN=%d valN=%u okB=%d valB=%u\n", (int)preOkN, (unsigned)preValN, (int)preOkB, (unsigned)preValB);

      if (waitStep(7)) {
        (void)secureLink(c4);
        BLEConnInfo ci = c4.getConnInfo();
        uint16_t postValN = 0xFFFF, postValB = 0xFFFF;
        bool postOkN = readCccd(nChr, postValN);
        bool postOkB = readCccd(bChr, postValB);
        Serial.printf(
          "[CLIENT] bonded_cccd_persistence postEnc enc=%d bond=%d okN=%d valN=%u okB=%d valB=%u\n", (int)ci.isEncrypted(), (int)ci.isBonded(), (int)postOkN,
          (unsigned)postValN, (int)postOkB, (unsigned)postValB
        );
      }

      if (waitStep(9)) {
        bool unsubN = nChr && (bool)nChr.unsubscribe();
        bool indOnlyB = bChr && (bool)bChr.subscribe(BLESubscription::Indicate);
        c4.disconnect();
        delay(250);
        Serial.printf("[CLIENT] bonded_cccd_persistence updated unsubN=%d indOnlyB=%d\n", (int)unsubN, (int)indOnlyB);
      }
    }

    // Steps 11, 13: Reconnect after full server BLE.end(false)/BLE.begin() restart: NVS must restore 0x0000 and 0x0002.
    if (waitStep(11)) {
      bool found = scanForServer();
      BLEClient c5 = BLE.createClient();
      bool enc = false, bond = false, okN = false, okB = false;
      uint16_t valN = 0xFFFF, valB = 0xFFFF;
      if (found && connectRetry(c5)) {
        (void)secureLink(c5);
        BLEConnInfo ci = c5.getConnInfo();
        enc = ci.isEncrypted();
        bond = ci.isBonded();
        BLERemoteService svc = c5.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        BLERemoteCharacteristic bChr = svc ? svc.getCharacteristic(bondCccdBothUUID) : BLERemoteCharacteristic();
        okN = readCccd(nChr, valN);
        okB = readCccd(bChr, valB);
      }
      Serial.printf(
        "[CLIENT] bonded_cccd_persistence afterRestart enc=%d bond=%d okN=%d valN=%u okB=%d valB=%u\n", (int)enc, (int)bond, (int)okN, (unsigned)valN, (int)okB, (unsigned)valB
      );
      if (waitStep(13)) {
        c5.disconnect();
        delay(250);
        // Second consecutive bonded reconnect without restarting the server stack:
        // verifies both central and peripheral retain in-RAM LTK across repeated
        // bonded reconnects and restore 0x0002 again without re-pairing.
        BLEClient c5b = BLE.createClient();
        bool enc2 = false, bond2 = false, okB2 = false;
        uint16_t valB2 = 0xFFFF;
        if (connectRetry(c5b)) {
          (void)secureLink(c5b);
          BLEConnInfo ci2 = c5b.getConnInfo();
          enc2 = ci2.isEncrypted();
          bond2 = ci2.isBonded();
          BLERemoteService svc2 = c5b.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic bChr2 = svc2 ? svc2.getCharacteristic(bondCccdBothUUID) : BLERemoteCharacteristic();
          okB2 = readCccd(bChr2, valB2);
          c5b.disconnect();
          delay(250);
        }
        Serial.printf("[CLIENT] bonded_cccd_persistence disc5 enc2=%d bond2=%d okB2=%d valB2=%u\n", (int)enc2, (int)bond2, (int)okB2, (unsigned)valB2);
      }
    }

    // Step 15: After server deleteBond(), fresh re-pairing must NOT restore old CCCD.
    if (waitStep(15)) {
      (void)sec.deleteAllBonds();
      BLEClient c6 = BLE.createClient();
      bool bond = false, okB = false, resubN = false;
      uint16_t valB = 0xFFFF;
      if (connectRetry(c6)) {
        (void)secureLink(c6);
        bond = c6.getConnInfo().isBonded();
        BLERemoteService svc = c6.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        BLERemoteCharacteristic bChr = svc ? svc.getCharacteristic(bondCccdBothUUID) : BLERemoteCharacteristic();
        okB = readCccd(bChr, valB);
        resubN = nChr && (bool)nChr.subscribe(BLESubscription::Notify);
        c6.disconnect();
        delay(250);
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence afterDelBond bond=%d okB=%d valB=%u resubN=%d\n", (int)bond, (int)okB, (unsigned)valB, (int)resubN);
    }

    // Step 17: After server deleteAllBonds(), fresh re-pairing must NOT restore old CCCD.
    if (waitStep(17)) {
      (void)sec.deleteAllBonds();
      BLEClient c7 = BLE.createClient();
      bool bond = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c7)) {
        (void)secureLink(c7);
        bond = c7.getConnInfo().isBonded();
        BLERemoteService svc = c7.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        okN = readCccd(nChr, valN);
        c7.disconnect();
        delay(250);
      }
      Serial.printf(
        "[CLIENT] bonded_cccd_persistence afterDelAll bond=%d okN=%d valN=%u heap=%d\n", (int)bond, (int)okN, (unsigned)valN, (int)heap_caps_check_integrity_all(true)
      );
    }

    // Step 20: Bond-list query failure during pruneOrphanedBondedCccds() must
    // NOT wipe the CCCD persisted during pairing.
    if (waitStep(20)) {
      (void)sec.deleteAllBonds();
      BLEClient c8 = BLE.createClient();
      bool sub = false, bond = false, enc2 = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c8)) {
        BLERemoteService svc = c8.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        sub = nChr && (bool)nChr.subscribe(BLESubscription::Notify);
        (void)secureLink(c8);
        bond = c8.getConnInfo().isBonded();
        c8.disconnect();
        delay(250);

        BLEClient c8b = BLE.createClient();
        if (connectRetry(c8b)) {
          enc2 = secureLink(c8b);
          BLERemoteService svc2 = c8b.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr2 = svc2 ? svc2.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          okN = readCccd(nChr2, valN);
          c8b.disconnect();
          delay(250);
        }
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence pruneListFail sub=%d bond=%d enc2=%d okN=%d valN=%u\n", (int)sub, (int)bond, (int)enc2, (int)okN, (unsigned)valN);
    }

    // Step 22: Bond-count query failure (< 0) during pruneOrphanedBondedCccds()
    // must NOT wipe the CCCD persisted during pairing.
    if (waitStep(22)) {
      (void)sec.deleteAllBonds();
      BLEClient c9 = BLE.createClient();
      bool sub = false, bond = false, enc2 = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c9)) {
        BLERemoteService svc = c9.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        sub = nChr && (bool)nChr.subscribe(BLESubscription::Notify);
        (void)secureLink(c9);
        bond = c9.getConnInfo().isBonded();
        c9.disconnect();
        delay(250);

        BLEClient c9b = BLE.createClient();
        if (connectRetry(c9b)) {
          enc2 = secureLink(c9b);
          BLERemoteService svc2 = c9b.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr2 = svc2 ? svc2.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          okN = readCccd(nChr2, valN);
          // Ensure nChr=1 is persisted for the subsequent Step 23 deleteAllBonds failure check.
          if (nChr2) {
            (void)nChr2.subscribe(BLESubscription::Notify);
          }
          c9b.disconnect();
          delay(250);
        }
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence pruneNumFail sub=%d bond=%d enc2=%d okN=%d valN=%u\n", (int)sub, (int)bond, (int)enc2, (int)okN, (unsigned)valN);
    }

    // Step 24: Verify persisted CCCD survived failed deleteAllBonds() (num < 0).
    if (waitStep(24)) {
      BLEClient c9c = BLE.createClient();
      bool enc = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c9c)) {
        enc = secureLink(c9c);
        BLERemoteService svc = c9c.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        okN = readCccd(nChr, valN);
        if (nChr) {
          (void)nChr.subscribe(BLESubscription::Notify);
        }
        c9c.disconnect();
        delay(250);
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence afterDelNumFail enc=%d okN=%d valN=%u\n", (int)enc, (int)okN, (unsigned)valN);
    }

    // Step 26: Verify persisted CCCD survived retained deleteAllBonds() after BLE.end(false).
    if (waitStep(26)) {
      BLEClient c9d = BLE.createClient();
      bool enc = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c9d)) {
        enc = secureLink(c9d);
        BLERemoteService svc = c9d.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        okN = readCccd(nChr, valN);
        c9d.disconnect();
        delay(250);
      }
      Serial.printf(
        "[CLIENT] bonded_cccd_persistence afterEndDel enc=%d okN=%d valN=%u heap=%d\n", (int)enc, (int)okN, (unsigned)valN, (int)heap_caps_check_integrity_all(true)
      );
    }

    // Step 28: RPA ESP_LE_KEY_PID followed by disconnect before AUTH_CMPL must
    // not leave static_addr in smpKeyPeers or break the next LTK restore.
    if (waitStep(28)) {
      BLEClient c10a = BLE.createClient();
      bool enc = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c10a)) {
        (void)secureLink(c10a);
        BLERemoteService svc = c10a.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        if (nChr) {
          (void)nChr.subscribe(BLESubscription::Notify);
        }
        c10a.disconnect();
        delay(250);

        BLEClient c10b = BLE.createClient();
        if (connectRetry(c10b)) {
          enc = secureLink(c10b);
          BLERemoteService svc2 = c10b.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr2 = svc2 ? svc2.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          okN = readCccd(nChr2, valN);
          if (nChr2) {
            (void)nChr2.subscribe(BLESubscription::Notify);
          }
          c10b.disconnect();
          delay(250);
        }
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence rpaPidDisc enc=%d okN=%d valN=%u\n", (int)enc, (int)okN, (unsigned)valN);
    }

    // Step 30: GAP KEY_EVT + AUTH_CMPL with no matching GATTS connection must
    // not erase persisted CCCDs with an empty snapshot.
    if (waitStep(30)) {
      BLEClient c11a = BLE.createClient();
      bool enc = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c11a)) {
        (void)secureLink(c11a);
        BLERemoteService svc = c11a.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        if (nChr) {
          (void)nChr.subscribe(BLESubscription::Notify);
        }
        c11a.disconnect();
        delay(250);

        BLEClient c11b = BLE.createClient();
        if (connectRetry(c11b)) {
          enc = secureLink(c11b);
          BLERemoteService svc2 = c11b.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr2 = svc2 ? svc2.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          okN = readCccd(nChr2, valN);
          if (nChr2) {
            (void)nChr2.subscribe(BLESubscription::Notify);
          }
          c11b.disconnect();
          delay(250);
        }
      }
      Serial.printf("[CLIENT] bonded_cccd_persistence unmatchedAuth enc=%d okN=%d valN=%u\n", (int)enc, (int)okN, (unsigned)valN);
    }

    // Step 32: Client-role KEY_EVT with no server connection must not poison
    // the next GATTS LTK reconnect into treating it as a fresh pair.
    if (waitStep(32)) {
      BLEClient c12a = BLE.createClient();
      bool enc = false, okN = false;
      uint16_t valN = 0xFFFF;
      if (connectRetry(c12a)) {
        (void)secureLink(c12a);
        BLERemoteService svc = c12a.getService(bondCccdSvcUUID);
        BLERemoteCharacteristic nChr = svc ? svc.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
        if (nChr) {
          (void)nChr.subscribe(BLESubscription::Notify);
        }
        c12a.disconnect();
        delay(250);

        BLEClient c12b = BLE.createClient();
        if (connectRetry(c12b)) {
          enc = secureLink(c12b);
          BLERemoteService svc2 = c12b.getService(bondCccdSvcUUID);
          BLERemoteCharacteristic nChr2 = svc2 ? svc2.getCharacteristic(bondCccdNotifyUUID) : BLERemoteCharacteristic();
          okN = readCccd(nChr2, valN);
          c12b.disconnect();
          delay(250);
        }
      }
      Serial.printf(
        "[CLIENT] bonded_cccd_persistence unmatchedKey enc=%d okN=%d valN=%u heap=%d\n", (int)enc, (int)okN, (unsigned)valN, (int)heap_caps_check_integrity_all(true)
      );
    }

    sec.resetCallbacks();
    Serial.println("[CLIENT] bonded_cccd_persistence done");
  }

  // ===== Case 39: Memory release + reinit guard =====
  return finishCase(TEST_SELECTOR_PASS, doneSeen);
}

static TestSelectorStatus caseMemoryRelease(const char *args) {
  (void)args;
  // memory_release
  // Standalone on a freshly booted board the stack is not up yet.
  if (!BLE.isInitialized()) {
    (void)BLE.begin("BLE_CLT");
  }

  size_t heapBeforeRelease = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[CLIENT] Heap before release: %u\n", (unsigned)heapBeforeRelease);

  // Exercise an in-flight BLE.end(true) that aborts in pre-end while a
  // BLE.end(false) waiter is queued: abortEnd() must preserve endReleaseMemory
  // for the continuing teardown episode, and the waiter must retry and release.
  {
    struct MemoryReleaseEndJob {
      bool releaseMemory = false;
      std::atomic<bool> done{false};
    };
    static MemoryReleaseEndJob abortRunner;
    static MemoryReleaseEndJob releaseWaiter;
    abortRunner.releaseMemory = true;
    abortRunner.done.store(false, std::memory_order_relaxed);
    releaseWaiter.releaseMemory = false;
    releaseWaiter.done.store(false, std::memory_order_relaxed);

    BLEHooks.lifecycle.preEndEntered.store(false, std::memory_order_relaxed);
    BLEHooks.lifecycle.endWaiterEntered.store(false, std::memory_order_relaxed);
    BLEHooks.lifecycle.holdEndWaiter.store(false, std::memory_order_relaxed);
    BLEHooks.lifecycle.holdPreEnd.store(true, std::memory_order_release);
    BLEHooks.lifecycle.preEndAbortFailures.store(1, std::memory_order_release);

    auto runEnd = [](void *arg) {
      auto *job = static_cast<MemoryReleaseEndJob *>(arg);
      BLE.end(job->releaseMemory);
      job->done.store(true, std::memory_order_release);
      vTaskDelete(nullptr);
    };

    bool startedAbort = xTaskCreate(runEnd, "p39-abort", 4096, &abortRunner, 1, nullptr) == pdPASS;
    unsigned long p39Deadline = millis() + 5000;
    while (startedAbort && !BLEHooks.lifecycle.preEndEntered.load(std::memory_order_acquire) && millis() < p39Deadline) {
      delay(1);
    }
    bool startedWaiter = startedAbort && BLEHooks.lifecycle.preEndEntered.load(std::memory_order_acquire)
                         && xTaskCreate(runEnd, "p39-release", 4096, &releaseWaiter, 1, nullptr) == pdPASS;
    p39Deadline = millis() + 5000;
    while (startedWaiter && !BLEHooks.lifecycle.endWaiterEntered.load(std::memory_order_acquire) && millis() < p39Deadline) {
      delay(1);
    }
    BLEHooks.lifecycle.holdPreEnd.store(false, std::memory_order_release);
    p39Deadline = millis() + 10000;
    while ((startedAbort && !abortRunner.done.load(std::memory_order_acquire)) || (startedWaiter && !releaseWaiter.done.load(std::memory_order_acquire))) {
      if (millis() >= p39Deadline) {
        break;
      }
      delay(1);
    }
    BLEHooks.lifecycle.preEndAbortFailures.store(0, std::memory_order_relaxed);
    if (!startedWaiter) {
      BLE.end(true);
    }
  }

  delay(500);
  size_t heapAfterRelease = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[CLIENT] Heap after release: %u\n", (unsigned)heapAfterRelease);

  int32_t freed = (int32_t)heapAfterRelease - (int32_t)heapBeforeRelease;
  Serial.printf("[CLIENT] Memory freed: %ld bytes\n", (long)freed);
  if (freed >= 10240) {
    Serial.println("[CLIENT] Memory release OK");
  } else {
    Serial.println("[CLIENT] Memory release INSUFFICIENT");
  }

  status = BLE.begin("ShouldFail");
  if (!status) {
    Serial.println("[CLIENT] Reinit blocked OK");
  } else {
    Serial.println("[CLIENT] Reinit was NOT blocked");
  }

  Serial.println("[CLIENT] memory_release done");
  // Memory is released for good, so onReset must not try to restart BLE.
  memoryReleased = true;
  return finishCase(TEST_SELECTOR_PASS);
}

static const TestSelectorCase kTestCases[] = {
  {"basic_lifecycle", caseBasicLifecycle},
  {"ble5_ext_periodic_adv", withBleBaseline<caseBle5ExtPeriodicAdv>},
  {"gatt_setup_connect", withBleBaseline<caseGattSetupConnect>},
  {"gatt_read_write", withBleBaseline<caseGattReadWrite>},
  {"notifications_indications", withBleBaseline<caseNotificationsIndications>},
  {"large_att_write", withBleBaseline<caseLargeAttWrite>},
  {"descriptor_read_write", withBleBaseline<caseDescriptorReadWrite>},
  {"write_no_response", withBleBaseline<caseWriteNoResponse>},
  {"server_disconnect", withBleBaseline<caseServerDisconnect>},
  {"security", withBleBaseline<caseSecurity>},
  {"ble5_phy_dle", withBleBaseline<caseBle5PhyDle>},
  {"reconnect", withBleBaseline<caseReconnect>},
  {"blestream", withBleBaseline<caseBlestream>},
  {"l2cap_coc", withBleBaseline<caseL2capCoc>},
  {"introspection_and_permissions", withBleBaseline<caseIntrospectionAndPermissions>},
  {"conninfo_and_params", withBleBaseline<caseConninfoAndParams>},
  {"address_types", withBleBaseline<caseAddressTypes>},
  {"authorization", withBleBaseline<caseAuthorization>},
  {"encrypted_perm_enforcement", withBleBaseline<caseEncryptedPermEnforcement>},
  {"adv_data_and_scan", withBleBaseline<caseAdvDataAndScan>},
  {"beacon_and_eddystone", withBleBaseline<caseBeaconAndEddystone>},
  {"bond_and_whitelist", withBleBaseline<caseBondAndWhitelist>},
  {"error_paths_and_misc", withBleBaseline<caseErrorPathsAndMisc>},
  {"ble5_advanced", withBleBaseline<caseBle5Advanced>},
  {"hid_smoke", withBleBaseline<caseHidSmoke>},
  {"ble5_legacy_over_ext", withBleBaseline<caseBle5LegacyOverExt>},
  {"ble5_legacy_plus_ext", withBleBaseline<caseBle5LegacyPlusExt>},
  {"l2cap_bulk_reconnect", withBleBaseline<caseL2capBulkReconnect>},
  {"conn_params_reject", withBleBaseline<caseConnParamsReject>},
  {"deletebond_roundtrip", withBleBaseline<caseDeletebondRoundtrip>},
  {"nc_reject", withBleBaseline<caseNcReject>},
  {"passkey_entry", withBleBaseline<casePasskeyEntry>},
  {"indication_busy_retry", withBleBaseline<caseIndicationBusyRetry>},
  {"periodic_adv_lifecycle", withBleBaseline<casePeriodicAdvLifecycle>},
  {"pending_send_edges", withBleBaseline<casePendingSendEdges>},
  {"directed_adv_and_oob", withBleBaseline<caseDirectedAdvAndOob>},
  {"l2cap_full_mtu", withBleBaseline<caseL2capFullMtu>},
  {"bonded_cccd_persistence", withBleBaseline<caseBondedCccdPersistence>},
  {"memory_release", withBleBaseline<caseMemoryRelease>},
};

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }
  // The host answers with NAME <id>, then RESET, before it runs any case.
  printBootReady();
}

void loop() {
  testSelectorPoll("CLIENT", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), onName, onReset);
  delay(10);
}

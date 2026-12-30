// BT Classic validation test, SERVER (SPP acceptor).
//
// The host selects one case at a time through the serial protocol in
// tests/validation/common/test_selector.h (NAME, RESET, LIST, RUN <case>).
// Each case sets up its own Bluetooth state and tears it down before
// returning, so cases can run alone, in any order, or repeatedly.
// Cases:
//   basic_lifecycle             external host adoption, begin / end / reinit
//   ble_classic_coex_end_release  BLE and Classic sharing the Bluedroid host
//   memory_release              end(true)
//   spp_connect_and_data        accept connection, peer APIs, bidirectional data, disconnect
//   inquiry_discovery           stay discoverable for the client's scan APIs
//   bond_management             list bonds, delete all, verify empty
//   ssp_passkey_entry           DisplayOnly: print the generated passkey
//   ssp_numeric_comparison      DisplayYesNo: confirm the numeric value
//   ssp_passkey_reject          DisplayOnly: peer rejects passkey entry

// ---------------------------------------------------------------------------
// Includes
// ---------------------------------------------------------------------------

#include <Arduino.h>
#include <BLE.h>
#include "esp_mac.h"
#include "esp32-hal-bt.h"
#include "esp_bt_main.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#include <BluetoothSerial.h>
#pragma GCC diagnostic pop
#include "../../common/test_selector.h"

// ---------------------------------------------------------------------------
// Shared state, teardown and helpers
// ---------------------------------------------------------------------------

BluetoothSerial SerialBT;

String serverName;

volatile bool onConnectFired = false;
volatile bool onDisconnectFired = false;
volatile bool writeToProbeDone = false;
BTAddress connectedPeer;

volatile bool authOk = false;
volatile bool authFailed = false;
volatile bool confirmAccept = true;

// SPP payload accumulated by onPeerData, guarded by peerRxMutex.
static String peerRx;
static SemaphoreHandle_t peerRxMutex = nullptr;

static void lockPeerRx() {
  if (peerRxMutex != nullptr) {
    xSemaphoreTake(peerRxMutex, portMAX_DELAY);
  }
}

static void unlockPeerRx() {
  if (peerRxMutex != nullptr) {
    xSemaphoreGive(peerRxMutex);
  }
}

static void peerRxClear() {
  lockPeerRx();
  peerRx = "";
  unlockPeerRx();
}

static void peerRxAppend(const uint8_t *data, size_t len) {
  lockPeerRx();
  for (size_t i = 0; i < len; i++) {
    peerRx += (char)data[i];
  }
  unlockPeerRx();
}

static bool peerRxContains(const char *needle) {
  lockPeerRx();
  bool found = peerRx.indexOf(needle) >= 0;
  unlockPeerRx();
  return found;
}

static void resetCaseState() {
  peerRxClear();
  onConnectFired = false;
  onDisconnectFired = false;
  writeToProbeDone = false;
  connectedPeer = BTAddress();
  authOk = false;
  authFailed = false;
  confirmAccept = true;
}

// Wait until the client disconnects.
static void waitForPeerDisconnect(uint32_t timeoutMs) {
  uint32_t deadline = millis() + timeoutMs;
  while (SerialBT.connected() && millis() < deadline) {
    delay(20);
  }
}

// Brings BluetoothSerial and BLE back to the stopped state. An active SPP link
// is disconnected and given time to close before end(false). BLE is only ended
// when it is initialized, so a BLE session released with end(true) is not touched.
static void stopBluetooth() {
  if (SerialBT.connected()) {
    SerialBT.disconnect();
    waitForPeerDisconnect(3000);
  }
  SerialBT.end(false);
  if (BLE.isInitialized()) {
    BLE.end(false);
  }
  SerialBT.disableSSP();
}

// Deletes all stored bonds. Bond removal needs a running host, so start
// BluetoothSerial when it is stopped and stop it again afterwards. begin()
// returns OK when BluetoothSerial is already running.
static bool clearBonds() {
  bool startedHere = false;
  if (!SerialBT.begin(serverName.length() ? serverName : String("BTC_RESET"), false)) {
    return false;
  }
  startedHere = true;
  bool ok = (bool)SerialBT.deleteAllBonds();
  if (startedHere) {
    SerialBT.end(false);
  }
  if (BLE.isInitialized()) {
    BLE.end(false);
  }
  return ok;
}

static TestSelectorStatus finishCase(TestSelectorStatus result) {
  if (!testSelectorWaitDone(15000) && result == TEST_SELECTOR_PASS) {
    return TEST_SELECTOR_FAIL;
  }
  return result;
}

// ---------------------------------------------------------------------------
// Selector hooks
// ---------------------------------------------------------------------------

void onName(const char *name) {
  serverName = name;
  Serial.printf("[SERVER] Name: %s\n", serverName.c_str());
}

TestSelectorStatus onReset() {
  stopBluetooth();
  resetCaseState();
  return clearBonds() ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL;
}

// Callbacks are registered once and persist across end()/begin().
static void registerServerCallbacks() {
  peerRxMutex = xSemaphoreCreateMutex();

  SerialBT.onAuthComplete([](bool success) {
    if (success) {
      authOk = true;
    } else {
      authFailed = true;
    }
    Serial.printf("[SERVER] AuthComplete=%d\n", (int)success);
  });
  SerialBT.onPassKeyDisplay([](const BTAddress &peer, uint32_t passkey) {
    Serial.printf("[SERVER] Passkey=%06lu peer=%s\n", (unsigned long)passkey, peer.toString().c_str());
  });
  SerialBT.onConfirmRequest([](uint32_t value) {
    bool accept = (bool)confirmAccept;
    Serial.printf("[SERVER] Confirm=%06lu accept=%d\n", (unsigned long)value, (int)accept);
    return accept;
  });
  SerialBT.onConnect([](const BTAddress &addr) {
    onConnectFired = true;
    connectedPeer = addr;
    Serial.printf("[SERVER] onConnect: %s\n", addr.toString().c_str());
  });
  SerialBT.onDisconnect([](const BTAddress &addr) {
    onDisconnectFired = true;
    Serial.printf("[SERVER] onDisconnect: %s\n", addr.toString().c_str());
  });
  SerialBT.onPeerData([](const BTAddress &addr, const uint8_t *data, size_t len) {
    if (len >= 18 && memcmp(data, "SPP_WRITE_TO_PROBE", 18) == 0) {
      Serial.printf("[SERVER] onPeerData: %s\n", addr.toString().c_str());
      SerialBT.writeTo(addr, (const uint8_t *)"SPP_WRITE_TO_ACK", 16);
      writeToProbeDone = true;
      return;
    }
    peerRxAppend(data, len);
  });
}

// Starts the SPP acceptor and waits for the client. Defined with the SPP cases.
static bool startSppAndAccept();

// ---------------------------------------------------------------------------
// Lifecycle cases
// ---------------------------------------------------------------------------

static TestSelectorStatus testBasicLifecycle(const char *args) {
  (void)args;
  stopBluetooth();

  // External host adoption: another component may enable Bluedroid before the
  // Arduino libraries. The shared manager must adopt it and leave it up when
  // each library ends, so only the external owner may tear it down.
  bool extStarted = btStart();
  if (extStarted) {
    (void)esp_bluedroid_init();
    (void)esp_bluedroid_enable();
  }
  BTStatus extBle = BLE.begin(serverName + "_ext");
  BLE.end(false);
  bool extBleKeep = (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED);
  BTStatus extSpp = SerialBT.begin(serverName, false);
  SerialBT.end(false);
  bool extSppKeep = (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED);
  // Only tear down what the external owner started. Calling disable or deinit on
  // an uninitialized host would fail.
  if (extStarted) {
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
      esp_bluedroid_disable();
    }
    if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_UNINITIALIZED) {
      esp_bluedroid_deinit();
    }
    btStop();
  }
  Serial.printf("[SERVER] ExtHost ble=%d bleKeep=%d spp=%d sppKeep=%d\n", (int)(bool)extBle, (int)extBleKeep, (int)(bool)extSpp, (int)extSppKeep);

  TestSelectorStatus result = TEST_SELECTOR_PASS;

  // Start BLE before Classic: BLE owns the shared Bluedroid host and
  // BluetoothSerial adopts it.
  BTStatus bleOwner = BLE.begin(serverName + "_ble");
  if (!bleOwner) {
    Serial.println("[SERVER] BLE owner init FAILED");
    result = TEST_SELECTOR_FAIL;
  }

  BTStatus status = SerialBT.begin(serverName, false);
  if (!status) {
    Serial.println("[SERVER] Init FAILED");
    result = TEST_SELECTOR_FAIL;
  } else {
    Serial.printf("[SERVER] Init OK, addr: %s\n", SerialBT.getAddress().toString().c_str());
  }

  SerialBT.end(false);
  Serial.println("[SERVER] Deinit OK");

  status = SerialBT.begin(serverName, false);
  if (!status) {
    Serial.println("[SERVER] Reinit FAILED");
    result = TEST_SELECTOR_FAIL;
  } else {
    Serial.println("[SERVER] Reinit OK");
  }

  stopBluetooth();
  return finishCase(result);
}

// BLE.end(true) releases BLE until the next SoC reset, so the host must reboot
// the DUT after this case.
static TestSelectorStatus testBleClassicCoexEndRelease(const char *args) {
  (void)args;
  stopBluetooth();

  // BLE first so it owns the shared Bluedroid host and Classic adopts it.
  if (!BLE.begin(serverName + "_ble")) {
    Serial.println("[SERVER] BLE owner init FAILED");
    stopBluetooth();
    return finishCase(TEST_SELECTOR_FAIL);
  }
  if (!startSppAndAccept()) {
    stopBluetooth();
    return finishCase(TEST_SELECTOR_FAIL);
  }

  // BLE alongside the live SPP link. BLE started first, so it owns the shared
  // Bluedroid host, so ending it must leave the host up for Classic.
  // The link is latched via onConnect (not polling alone) so a fast
  // teardown cannot fall between two polls and report connected=0.
  // The server sends COEX_BLE_SEEN over SPP once observed, and the client waits
  // for it before ending BLE, closing the race deterministically.
  {
    BTStatus bs = BLE.begin(serverName + "_ble");
    BLEServer srv = BLE.createServer();
    static volatile bool coexBleSeen = false;
    coexBleSeen = false;
    srv.onConnect([](BLEServer, const BLEConnInfo &) {
      coexBleSeen = true;
    });
    BLEAdvertising adv = BLE.getAdvertising();
    adv.setType(BLEAdvType::ConnectableScannable);
    adv.setName(serverName + "_ble");
    BTStatus as = adv.start();
    unsigned long coexDl = millis() + 30000;
    while (!coexBleSeen && srv.getConnectedCount() == 0 && millis() < coexDl) {
      delay(20);
    }
    bool bleConn = coexBleSeen || srv.getConnectedCount() > 0;
    Serial.printf("[SERVER] Coex ble=%d adv=%d connected=%d spp=%d\n", (int)(bool)bs, (int)(bool)as, (int)bleConn, (int)SerialBT.hasClient());
    SerialBT.print("COEX_BLE_SEEN");
    BLE.end(false);
    Serial.printf("[SERVER] Coex teardown spp=%d\n", (int)SerialBT.hasClient());

    // Now BLE adopts the Classic-owned host and ends as a non-owner.
    bs = BLE.begin(serverName + "_ble_adopt");
    Serial.printf("[SERVER] Coex adopt ble=%d spp=%d\n", (int)(bool)bs, (int)SerialBT.hasClient());
    BLE.end(false);
    Serial.printf("[SERVER] Coex adopt teardown spp=%d\n", (int)SerialBT.hasClient());

    // end(true) while Classic still owns the host: record the BLE terminal
    // contract, leave the host up, and refuse a later BLE begin.
    bs = BLE.begin(serverName + "_ble_endtrue");
    BLE.end(true);
    bool endTrueKeep = SerialBT.hasClient();
    BTStatus endTrueAgain = BLE.begin(serverName + "_ble_endtrue2");
    Serial.printf("[SERVER] Coex endtrue begin=%d keep=%d again=%d\n", (int)(bool)bs, (int)endTrueKeep, (int)(bool)endTrueAgain);
    if (!bleConn || !endTrueKeep || (bool)endTrueAgain) {
      // Close the SPP link before stopping Classic, same as the pass path.
      if (SerialBT.connected()) {
        SerialBT.disconnect();
        waitForPeerDisconnect(5000);
      }
      SerialBT.end(false);
      return finishCase(TEST_SELECTOR_FAIL);
    }
  }

  // The host sends COEX_DONE once the client finished its coex checks, so the
  // SPP teardown does not race the client.
  bool coexDone = testSelectorWaitToken("COEX_DONE", 30000);

  // Drop the SPP link and stop Classic. BLE stays released until the next reset.
  if (SerialBT.connected()) {
    SerialBT.disconnect();
    waitForPeerDisconnect(5000);
  }
  SerialBT.end(false);
  return finishCase(coexDone ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// end(true) releases Classic memory until the next SoC reset. Serial stays
// available, so the CASE_DONE wait still works.
static TestSelectorStatus testMemoryRelease(const char *args) {
  (void)args;
  stopBluetooth();
  if (!SerialBT.begin(serverName, false)) {
    Serial.println("[SERVER] Init FAILED");
    return finishCase(TEST_SELECTOR_FAIL);
  }
  SerialBT.end(true);
  Serial.println("[SERVER] Memory released");
  return finishCase(TEST_SELECTOR_PASS);
}

// ---------------------------------------------------------------------------
// SPP and discovery cases
// ---------------------------------------------------------------------------

// Starts the SPP acceptor and waits for the client. Shared by the SPP data case
// and the coexistence case, which both need a live link.
static bool startSppAndAccept() {
  resetCaseState();
  if (!SerialBT.begin(serverName, false)) {
    Serial.println("[SERVER] Init FAILED");
    return false;
  }
  Serial.println("[SERVER] Waiting for client...");

  uint32_t deadline = millis() + 60000;
  while (!SerialBT.connected() && millis() < deadline) {
    delay(20);
  }
  if (!SerialBT.connected()) {
    Serial.println("[SERVER] Connect timeout");
    return false;
  }
  Serial.println("[SERVER] Client connected");
  return true;
}

static TestSelectorStatus testSppConnectAndData(const char *args) {
  (void)args;
  // Cleared by any timeout or failed step so the case reports FAIL instead of PASS.
  bool ok = true;
  stopBluetooth();
  if (!startSppAndAccept()) {
    stopBluetooth();
    return finishCase(TEST_SELECTOR_FAIL);
  }
  Serial.printf("[SERVER] peerCount=%u\n", SerialBT.peerCount());

  uint32_t deadline = millis() + 5000;
  while (!onConnectFired && millis() < deadline) {
    delay(10);
  }
  if (!onConnectFired) {
    Serial.println("[SERVER] onConnect timeout");
    ok = false;
  }

  {
    auto peerList = SerialBT.peers();
    Serial.printf("[SERVER] peers=%u\n", (unsigned)peerList.size());
    if (!peerList.empty()) {
      Serial.printf("[SERVER] peerAddr=%s\n", peerList[0].toString().c_str());
    }
  }

  // Wait for writeTo probe handled in onPeerData
  deadline = millis() + 15000;
  while (!writeToProbeDone && millis() < deadline) {
    delay(10);
  }
  if (writeToProbeDone) {
    Serial.println("[SERVER] writeTo ack sent");
  } else {
    Serial.println("[SERVER] writeTo probe timeout");
    ok = false;
  }

  // Receive data from client (HELLO and disconnect request via onPeerData)
  deadline = millis() + 15000;
  while (millis() < deadline) {
    if (peerRxContains("HELLO_FROM_CLIENT")) {
      break;
    }
    delay(10);
  }
  if (peerRxContains("HELLO_FROM_CLIENT")) {
    Serial.println("[SERVER] Received: HELLO_FROM_CLIENT");
  } else {
    Serial.println("[SERVER] Receive timeout");
    ok = false;
  }

  // Send response (broadcast write)
  SerialBT.print("HELLO_FROM_SERVER");
  Serial.println("[SERVER] Sent: HELLO_FROM_SERVER");

  // Server-initiated per-peer disconnect
  deadline = millis() + 15000;
  while (millis() < deadline) {
    if (peerRxContains("DISCONNECT_ME")) {
      break;
    }
    delay(10);
  }
  if (peerRxContains("DISCONNECT_ME")) {
    BTStatus disc = SerialBT.disconnect(connectedPeer);
    Serial.printf("[SERVER] disconnect(addr): %s\n", disc ? "OK" : "FAILED");
    if (!disc) {
      ok = false;
    }
    // onDisconnect may fire before or after disconnect() returns, so wait for both
    // so the summary below is deterministic for the test script.
    deadline = millis() + 5000;
    while ((SerialBT.peerCount() > 0 || !onDisconnectFired) && millis() < deadline) {
      delay(10);
    }
    Serial.printf("[SERVER] disconnect done peerCount=%u callback=%d\n", SerialBT.peerCount(), (int)onDisconnectFired);
    if (SerialBT.peerCount() > 0 || !onDisconnectFired) {
      ok = false;
    }
  } else {
    Serial.println("[SERVER] disconnect request timeout");
    ok = false;
  }

  Serial.println("[SERVER] Client disconnected");

  stopBluetooth();
  return finishCase(ok ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

static TestSelectorStatus testInquiryDiscovery(const char *args) {
  (void)args;
  stopBluetooth();
  if (!SerialBT.begin(serverName, false)) {
    Serial.println("[SERVER] Init FAILED");
    return finishCase(TEST_SELECTOR_FAIL);
  }
  // The host relays this address to the client as TARGET_ADDR=<addr>.
  Serial.printf("[SERVER] Discovery ready addr=%s\n", SerialBT.getAddress().toString().c_str());

  // The host sends DISCOVERY_DONE once the client finished its scans.
  bool done = testSelectorWaitToken("DISCOVERY_DONE", 120000);
  stopBluetooth();
  return finishCase(done ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// ---------------------------------------------------------------------------
// Security and bonding cases
// ---------------------------------------------------------------------------

static TestSelectorStatus testBondManagement(const char *args) {
  (void)args;
  stopBluetooth();
  resetCaseState();
  if (!SerialBT.begin(serverName, false)) {
    Serial.println("[SERVER] Init FAILED");
    return finishCase(TEST_SELECTOR_FAIL);
  }

  // Wait for the client to pair over SPP so Bluedroid persists a link key in NVS.
  uint32_t deadline = millis() + 35000;
  while (!SerialBT.connected() && !onConnectFired && millis() < deadline) {
    delay(20);
  }
  uint32_t authDeadline = millis() + 10000;
  while (!authOk && SerialBT.getBondedDevices().empty() && millis() < authDeadline) {
    delay(20);
  }
  waitForPeerDisconnect(10000);

  auto bonds = SerialBT.getBondedDevices();
  Serial.printf("[SERVER] Bonds: %d\n", (int)bonds.size());

  BTStatus deleteStatus = SerialBT.deleteAllBonds();
  Serial.printf("[SERVER] DeleteAllBonds: %s\n", deleteStatus ? "OK" : "FAILED");

  bonds = SerialBT.getBondedDevices();
  Serial.printf("[SERVER] Bonds after delete: %d\n", (int)bonds.size());

  stopBluetooth();
  return finishCase(deleteStatus ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// Shared SSP server flow: wait for the client, exchange probe and ack, wait
// for the client to disconnect.
// Returns true when the client connected, the probe arrived and authentication succeeded.
static bool runSspServerProbe(const char *label, const char *probe, const char *ack) {
  peerRxClear();
  uint32_t deadline = millis() + 60000;
  while (!SerialBT.connected() && millis() < deadline) {
    delay(20);
  }
  Serial.printf("[SERVER] %s connected=%d\n", label, (int)SerialBT.connected());

  bool probeSeen = false;
  if (SerialBT.connected()) {
    deadline = millis() + 20000;
    while (millis() < deadline && !peerRxContains(probe)) {
      delay(10);
    }
    probeSeen = peerRxContains(probe);
    Serial.printf("[SERVER] %s probe=%d\n", label, (int)probeSeen);
    if (probeSeen) {
      SerialBT.print(ack);
    }
    waitForPeerDisconnect(20000);
  }
  Serial.printf("[SERVER] %s done connected=%d auth=%d\n", label, (int)SerialBT.connected(), (int)authOk);
  return probeSeen && authOk && !authFailed;
}

// Clears stale bonds and restarts BluetoothSerial with the requested SSP mode.
static BTStatus startSspServer(bool sspInput, bool sspOutput) {
  stopBluetooth();
  resetCaseState();
  (void)clearBonds();
  SerialBT.end(false);
  SerialBT.enableSSP(sspInput, sspOutput);
  return SerialBT.begin(serverName, false);
}

static TestSelectorStatus testSspPasskeyEntry(const char *args) {
  (void)args;
  BTStatus sspStatus = startSspServer(false, true);  // output only -> DisplayOnly
  Serial.printf("[SERVER] Passkey begin=%d\n", (int)(bool)sspStatus);
  bool probeOk = runSspServerProbe("Passkey", "PASSKEY_PROBE", "PASSKEY_ACK");
  stopBluetooth();
  // Drop the link key created by pairing so it cannot leak into later cases.
  bool bondsCleared = clearBonds();
  stopBluetooth();
  return finishCase((sspStatus && probeOk && bondsCleared) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

static TestSelectorStatus testSspNumericComparison(const char *args) {
  (void)args;
  BTStatus sspStatus = startSspServer(true, true);  // input + output -> DisplayYesNo
  confirmAccept = true;
  Serial.printf("[SERVER] Numeric begin=%d\n", (int)(bool)sspStatus);
  bool probeOk = runSspServerProbe("Numeric", "NUMERIC_PROBE", "NUMERIC_ACK");
  stopBluetooth();
  // Drop the link key created by pairing so it cannot leak into later cases.
  bool bondsCleared = clearBonds();
  stopBluetooth();
  return finishCase((sspStatus && probeOk && bondsCleared) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

static TestSelectorStatus testSspPasskeyReject(const char *args) {
  (void)args;
  BTStatus sspStatus = startSspServer(false, true);  // DisplayOnly, the client is KeyboardOnly
  Serial.printf("[SERVER] Reject begin=%d\n", (int)(bool)sspStatus);

  uint32_t deadline = millis() + 20000;
  while (!authFailed && !SerialBT.connected() && millis() < deadline) {
    delay(20);
  }
  Serial.printf("[SERVER] Reject authFail=%d connected=%d\n", (int)authFailed, (int)SerialBT.connected());

  stopBluetooth();
  return finishCase((sspStatus && authFailed) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// ---------------------------------------------------------------------------
// Case dispatch table
// ---------------------------------------------------------------------------

static const TestSelectorCase kTestCases[] = {
  {"basic_lifecycle", testBasicLifecycle},
  {"ble_classic_coex_end_release", testBleClassicCoexEndRelease},
  {"memory_release", testMemoryRelease},
  {"spp_connect_and_data", testSppConnectAndData},
  {"inquiry_discovery", testInquiryDiscovery},
  {"bond_management", testBondManagement},
  {"ssp_passkey_entry", testSspPasskeyEntry},
  {"ssp_numeric_comparison", testSspNumericComparison},
  {"ssp_passkey_reject", testSspPasskeyReject},
};

// ---------------------------------------------------------------------------
// Arduino entry points
// ---------------------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }

  registerServerCallbacks();

  // Bonds are kept across boots on purpose and cleared by RESET or per case.
  uint8_t mac[6] = {0};
  char addrStr[18];
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(addrStr, sizeof(addrStr), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  testSelectorPrintReady("SERVER", CONFIG_IDF_TARGET, "bluedroid", addrStr, "bt_classic=1");
}

void loop() {
  testSelectorPoll("SERVER", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), onName, onReset);
  delay(10);
}

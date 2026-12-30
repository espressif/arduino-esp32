// BT Classic validation test, CLIENT (SPP initiator).
//
// The host selects one case at a time through the serial protocol in
// tests/validation/common/test_selector.h (NAME, RESET, LIST, RUN <case>).
// Each case sets up its own Bluetooth state and tears it down before
// returning, so cases can run alone, in any order, or repeatedly.
// Cases:
//   basic_lifecycle             begin / end / reinit
//   ble_classic_coex_end_release  BLE and Classic sharing the Bluedroid host
//   memory_release              end(true)
//   spp_connect_and_data        connect, peer APIs, bidirectional data, disconnect
//   inquiry_discovery           sync discover(), discoverAsync() and discoverStop()
//   bond_management             list bonds, delete all, verify empty
//   ssp_passkey_entry           KeyboardOnly: receive the passkey from the test
//                                   script and complete Passkey Entry
//   ssp_numeric_comparison      DisplayYesNo: confirm the numeric value
//   ssp_passkey_reject          reject the passkey and verify the pairing fails

// ---------------------------------------------------------------------------
// Includes
// ---------------------------------------------------------------------------

#include <Arduino.h>
#include <BLE.h>
#include "esp_mac.h"
#include <stdlib.h>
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
String clientName;

volatile bool authOk = false;
volatile bool authFailed = false;
volatile bool rejectPasskey = false;
volatile bool confirmAccept = true;

volatile bool asyncFound = false;
volatile uint32_t asyncCount = 0;
String asyncServerName;
BTAddress asyncTargetAddr;
volatile bool asyncHasTargetAddr = false;

static void resetCaseState() {
  authOk = false;
  authFailed = false;
  rejectPasskey = false;
  confirmAccept = true;
  asyncFound = false;
  asyncCount = 0;
  asyncHasTargetAddr = false;
}

static void waitForDisconnect(uint32_t timeoutMs) {
  uint32_t deadline = millis() + timeoutMs;
  while (SerialBT.connected() && millis() < deadline) {
    delay(20);
  }
}

// Brings BluetoothSerial and BLE back to the stopped state. An active SPP link
// is disconnected and given time to close, and a running inquiry is stopped,
// before end(false). BLE is only ended when it is initialized, so a BLE session
// released with end(true) is not touched.
static void stopBluetooth() {
  if (SerialBT.connected()) {
    SerialBT.disconnect();
    waitForDisconnect(3000);
  }
  SerialBT.discoverStop();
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
  if (!SerialBT.begin(clientName.length() ? clientName : String("BTC_RESET_C"), true)) {
    return false;
  }
  bool ok = (bool)SerialBT.deleteAllBonds();
  SerialBT.end(false);
  if (BLE.isInitialized()) {
    BLE.end(false);
  }
  return ok;
}

// Reads everything currently available on the SPP link into rx.
static void drainSpp(String &rx) {
  while (SerialBT.available()) {
    rx += (char)SerialBT.read();
  }
}

static TestSelectorStatus finishCase(TestSelectorStatus result) {
  if (!testSelectorWaitDone(15000) && result == TEST_SELECTOR_PASS) {
    return TEST_SELECTOR_FAIL;
  }
  return result;
}

// Runs on the Bluetooth host task when the server displays a passkey. The
// test script sends the six digits as "PASSKEY=<value>" once the server has
// printed them.
static uint32_t passkeyRequestHandler(const BTAddress &peer) {
  Serial.printf("[CLIENT] Passkey requested by %s reject=%d\n", peer.toString().c_str(), (int)rejectPasskey);
  if (rejectPasskey) {
    Serial.println("[CLIENT] Passkey rejected");
    return 0xFFFFFFFFu;  // > 999999: explicit negative reply
  }

  char value[16];
  if (testSelectorWaitCmd("PASSKEY=", value, sizeof(value), 20000)) {
    uint32_t passkey = (uint32_t)strtoul(value, nullptr, 10);
    Serial.printf("[CLIENT] Passkey=%06lu\n", (unsigned long)passkey);
    return passkey;
  }

  Serial.println("[CLIENT] Passkey input timeout");
  return 0xFFFFFFFFu;
}

// ---------------------------------------------------------------------------
// Selector hooks
// ---------------------------------------------------------------------------

void onName(const char *name) {
  serverName = name;
  clientName = serverName + "_C";
  Serial.printf("[CLIENT] Server: %s\n", serverName.c_str());
}

TestSelectorStatus onReset() {
  stopBluetooth();
  resetCaseState();
  return clearBonds() ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL;
}

// Callbacks are registered once and persist across end()/begin().
static void registerClientCallbacks() {
  SerialBT.onAuthComplete([](bool success) {
    if (success) {
      authOk = true;
    } else {
      authFailed = true;
    }
    Serial.printf("[CLIENT] AuthComplete=%d\n", (int)success);
  });
  SerialBT.onPassKeyRequest(passkeyRequestHandler);
  SerialBT.onConfirmRequest([](uint32_t value) {
    bool accept = (bool)confirmAccept;
    Serial.printf("[CLIENT] Confirm=%06lu accept=%d\n", (unsigned long)value, (int)accept);
    return accept;
  });
}

// Starts the SPP initiator and connects to the server. Defined with the SPP cases.
static bool startSppAndConnect();

// ---------------------------------------------------------------------------
// Lifecycle cases
// ---------------------------------------------------------------------------

static TestSelectorStatus testBasicLifecycle(const char *args) {
  (void)args;
  stopBluetooth();
  TestSelectorStatus result = TEST_SELECTOR_PASS;

  // Start BLE before Classic: BLE owns the shared Bluedroid host and
  // BluetoothSerial adopts it.
  BTStatus bleOwner = BLE.begin(clientName + "_ble");
  if (!bleOwner) {
    Serial.println("[CLIENT] BLE owner init FAILED");
    result = TEST_SELECTOR_FAIL;
  }

  BTStatus status = SerialBT.begin(clientName, true);
  if (!status) {
    Serial.println("[CLIENT] Init FAILED");
    result = TEST_SELECTOR_FAIL;
  } else {
    Serial.printf("[CLIENT] Init OK, addr: %s\n", SerialBT.getAddress().toString().c_str());
  }

  SerialBT.end(false);
  Serial.println("[CLIENT] Deinit OK");

  status = SerialBT.begin(clientName, true);
  if (!status) {
    Serial.println("[CLIENT] Reinit FAILED");
    result = TEST_SELECTOR_FAIL;
  } else {
    Serial.println("[CLIENT] Reinit OK");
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
  if (!BLE.begin(clientName + "_ble")) {
    Serial.println("[CLIENT] BLE owner init FAILED");
    stopBluetooth();
    return finishCase(TEST_SELECTOR_FAIL);
  }
  if (!startSppAndConnect()) {
    stopBluetooth();
    return finishCase(TEST_SELECTOR_FAIL);
  }

  // BLE alongside the live SPP link (see the server side). BLE started first,
  // so ending it must leave the shared host up for Classic.
  // Wait for the server's COEX_BLE_SEEN over SPP before tearing BLE down,
  // otherwise a fast teardown can fall between the server's polls and report
  // connected=0. Timeout proceeds anyway (the server latches via callback).
  {
    BTStatus bs = BLE.begin(clientName + "_ble");
    bool bleConn = false;
    BLEClient cli;
    BLEScan scn = BLE.getScan();
    scn.setActiveScan(true);
    unsigned long coexDl = millis() + 20000;
    while (!bleConn && millis() < coexDl) {
      for (const auto &dev : scn.startBlocking(3000)) {
        BLEAdvertisedDevice d = dev;
        if (d.getName() == serverName + "_ble") {
          cli = BLE.createClient();
          bleConn = static_cast<bool>(cli.connect(d.getAddress()));
          break;
        }
      }
      scn.clearResults();
    }
    Serial.printf("[CLIENT] Coex ble=%d spp=%d\n", (int)((bool)bs && bleConn), (int)SerialBT.connected());
    if (bleConn) {
      String coexAck;
      unsigned long ackDl = millis() + 10000;
      while (millis() < ackDl) {
        drainSpp(coexAck);
        if (coexAck.indexOf("COEX_BLE_SEEN") >= 0) {
          break;
        }
        delay(20);
      }
    }
    BLE.end(false);
    Serial.printf("[CLIENT] Coex teardown spp=%d\n", (int)SerialBT.connected());

    // Now BLE adopts the Classic-owned host and ends as a non-owner.
    bs = BLE.begin(clientName + "_ble_adopt");
    Serial.printf("[CLIENT] Coex adopt ble=%d spp=%d\n", (int)(bool)bs, (int)SerialBT.connected());
    BLE.end(false);
    Serial.printf("[CLIENT] Coex adopt teardown spp=%d\n", (int)SerialBT.connected());

    // end(true) while Classic still owns the host: record the BLE terminal
    // contract, leave the host up, and refuse a later BLE begin.
    bs = BLE.begin(clientName + "_ble_endtrue");
    BLE.end(true);
    bool endTrueKeep = SerialBT.connected();
    BTStatus endTrueAgain = BLE.begin(clientName + "_ble_endtrue2");
    Serial.printf("[CLIENT] Coex endtrue begin=%d keep=%d again=%d\n", (int)(bool)bs, (int)endTrueKeep, (int)(bool)endTrueAgain);
    if (!bleConn || !endTrueKeep || (bool)endTrueAgain) {
      // Close the SPP link before stopping Classic, same as the pass path.
      if (SerialBT.connected()) {
        SerialBT.disconnect();
        waitForDisconnect(5000);
      }
      SerialBT.end(false);
      return finishCase(TEST_SELECTOR_FAIL);
    }
  }

  // Notify server that client coex checks are complete so server can drop SPP.
  if (SerialBT.connected()) {
    SerialBT.print("COEX_DONE");
    waitForDisconnect(10000);
  }
  if (SerialBT.connected()) {
    SerialBT.disconnect();
    waitForDisconnect(5000);
  }
  SerialBT.end(false);
  return finishCase(TEST_SELECTOR_PASS);
}

// end(true) releases Classic memory until the next SoC reset. Serial stays
// available, so the CASE_DONE wait still works.
static TestSelectorStatus testMemoryRelease(const char *args) {
  (void)args;
  stopBluetooth();
  if (!SerialBT.begin(clientName, true)) {
    Serial.println("[CLIENT] Init FAILED");
    return finishCase(TEST_SELECTOR_FAIL);
  }
  SerialBT.end(true);
  Serial.println("[CLIENT] Memory released");
  return finishCase(TEST_SELECTOR_PASS);
}

// ---------------------------------------------------------------------------
// SPP and discovery cases
// ---------------------------------------------------------------------------

static bool startSppAndConnect() {
  resetCaseState();
  if (!SerialBT.begin(clientName, true)) {
    Serial.println("[CLIENT] Init FAILED");
    return false;
  }
  Serial.println("[CLIENT] Connecting...");
  BTStatus connectStatus = SerialBT.connect(serverName, 30000);
  if (!connectStatus) {
    Serial.printf("[CLIENT] Connect FAILED: %s\n", connectStatus.toString());
    return false;
  }
  Serial.println("[CLIENT] Connected");
  return true;
}

static TestSelectorStatus testSppConnectAndData(const char *args) {
  (void)args;
  // Cleared by any timeout or failed step so the case reports FAIL instead of PASS.
  bool ok = true;
  stopBluetooth();
  if (!startSppAndConnect()) {
    stopBluetooth();
    return finishCase(TEST_SELECTOR_FAIL);
  }
  Serial.printf("[CLIENT] peerCount=%u\n", SerialBT.peerCount());
  {
    auto peerList = SerialBT.peers();
    Serial.printf("[CLIENT] peers=%u\n", (unsigned)peerList.size());
    if (!peerList.empty()) {
      Serial.printf("[CLIENT] peerAddr=%s\n", peerList[0].toString().c_str());
    }
  }

  // Targeted writeTo round-trip
  SerialBT.print("SPP_WRITE_TO_PROBE");
  Serial.println("[CLIENT] Sent: SPP_WRITE_TO_PROBE");

  {
    String rx;
    uint32_t deadline = millis() + 15000;
    while (millis() < deadline) {
      drainSpp(rx);
      if (rx.indexOf("SPP_WRITE_TO_ACK") >= 0) {
        break;
      }
      delay(10);
    }
    if (rx.indexOf("SPP_WRITE_TO_ACK") >= 0) {
      Serial.println("[CLIENT] Received: SPP_WRITE_TO_ACK");
    } else {
      Serial.println("[CLIENT] writeTo ack timeout");
      ok = false;
    }
  }

  // Broadcast path
  SerialBT.print("HELLO_FROM_CLIENT");
  Serial.println("[CLIENT] Sent: HELLO_FROM_CLIENT");

  // Receive response from server
  String rx;
  uint32_t deadline = millis() + 15000;
  while (millis() < deadline) {
    drainSpp(rx);
    if (rx.indexOf("HELLO_FROM_SERVER") >= 0) {
      break;
    }
    delay(10);
  }
  if (rx.indexOf("HELLO_FROM_SERVER") >= 0) {
    Serial.println("[CLIENT] Received: HELLO_FROM_SERVER");
  } else {
    Serial.println("[CLIENT] Receive timeout");
    ok = false;
  }

  // Ask server to disconnect this peer by address
  SerialBT.print("DISCONNECT_ME");
  Serial.println("[CLIENT] Sent: DISCONNECT_ME");

  deadline = millis() + 15000;
  while (SerialBT.connected() && millis() < deadline) {
    delay(20);
  }
  if (!SerialBT.connected()) {
    Serial.println("[CLIENT] Disconnected by server");
  } else {
    // The server did not disconnect this peer within the timeout.
    SerialBT.disconnect();
    Serial.println("[CLIENT] Disconnected");
    ok = false;
  }

  stopBluetooth();
  return finishCase(ok ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// Discovery case. The host relays the server BT MAC as "TARGET_ADDR=AA:BB:...".
static TestSelectorStatus testInquiryDiscovery(const char *args) {
  (void)args;
  stopBluetooth();

  // Wait for the address before starting Bluetooth so a missing relay fails fast.
  char addrBuf[24] = {0};
  if (!testSelectorWaitCmd("TARGET_ADDR=", addrBuf, sizeof(addrBuf), 10000) || strlen(addrBuf) != 17) {
    Serial.printf("[CLIENT] Missing or invalid TARGET_ADDR (%s)\n", addrBuf);
    return finishCase(TEST_SELECTOR_FAIL);
  }
  BTAddress targetAddr(addrBuf);
  bool hasTargetAddr = (bool)targetAddr;

  if (!SerialBT.begin(clientName, true)) {
    Serial.println("[CLIENT] Init FAILED");
    return finishCase(TEST_SELECTOR_FAIL);
  }

  Serial.println("[CLIENT] Discovering...");
  bool found = false;
  uint32_t discoverCount = 0;
  uint8_t discoverAttempts = 0;
  for (; discoverAttempts < 2 && !found; discoverAttempts++) {
    if (discoverAttempts > 0) {
      delay(3000);
    }
    auto results = SerialBT.discover(8000);
    discoverCount = results.size();
    for (const auto &result : results) {
      if (result.name == serverName || (hasTargetAddr && result.address == targetAddr)) {
        found = true;
        break;
      }
    }
  }
  Serial.printf("[CLIENT] Discover found=%d count=%lu attempts=%u\n", (int)found, (unsigned long)discoverCount, discoverAttempts);

  delay(2000);

  // Match on the server address as well: an inquiry result may arrive before
  // its EIR name, and the async path is about the callback, not name
  // resolution (connect(name) already covers that).
  uint8_t asyncAttempts = 0;
  bool asyncStarted = false;
  BTStatus stopStatus = BTStatus::Fail;
  asyncServerName = serverName;
  asyncTargetAddr = targetAddr;
  asyncHasTargetAddr = hasTargetAddr;
  asyncFound = false;
  asyncCount = 0;
  for (; asyncAttempts < 3 && !asyncFound; asyncAttempts++) {
    if (asyncAttempts > 0) {
      delay(3000);
    }
    asyncFound = false;
    asyncCount = 0;
    BTStatus asyncStatus = SerialBT.discoverAsync(
      [](const BluetoothSerial::DiscoveryResult &result) {
        asyncCount = asyncCount + 1;
        if (result.name == asyncServerName || (asyncHasTargetAddr && result.address == asyncTargetAddr)) {
          asyncFound = true;
        }
      },
      20000
    );
    if (!asyncStatus) {
      stopStatus = asyncStatus;
      break;
    }
    asyncStarted = true;
    uint32_t asyncDeadline = millis() + 15000;
    while (!asyncFound && millis() < asyncDeadline) {
      delay(10);
    }
    stopStatus = SerialBT.discoverStop();
    delay(1000);
  }
  Serial.printf(
    "[CLIENT] DiscoverAsync started=%d seen=%d attempts=%u results=%lu\n", (int)asyncStarted, (int)asyncFound, asyncAttempts, (unsigned long)asyncCount
  );
  Serial.printf("[CLIENT] DiscoverStop=%s\n", stopStatus ? "OK" : "FAILED");

  stopBluetooth();
  return finishCase((found && asyncFound && stopStatus) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// ---------------------------------------------------------------------------
// Security and bonding cases
// ---------------------------------------------------------------------------

static TestSelectorStatus testBondManagement(const char *args) {
  (void)args;
  stopBluetooth();
  resetCaseState();
  if (!SerialBT.begin(clientName, true)) {
    Serial.println("[CLIENT] Init FAILED");
    return finishCase(TEST_SELECTOR_FAIL);
  }

  // Pair over SPP so Bluedroid persists a link key in NVS before listing bonds.
  BTStatus cs = SerialBT.connect(serverName, 30000);
  if (cs) {
    uint32_t authDeadline = millis() + 5000;
    while (!authOk && SerialBT.getBondedDevices().empty() && millis() < authDeadline) {
      delay(20);
    }
    SerialBT.disconnect();
    waitForDisconnect(5000);
  }

  auto bonds = SerialBT.getBondedDevices();
  Serial.printf("[CLIENT] Bonds: %d\n", (int)bonds.size());

  BTStatus deleteStatus = SerialBT.deleteAllBonds();
  Serial.printf("[CLIENT] DeleteAllBonds: %s\n", deleteStatus ? "OK" : "FAILED");

  bonds = SerialBT.getBondedDevices();
  Serial.printf("[CLIENT] Bonds after delete: %d\n", (int)bonds.size());

  stopBluetooth();
  return finishCase((cs && deleteStatus) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

// Shared SSP client flow: connect, send the probe, wait for the ack, disconnect.
// Returns true when connect succeeded, the ack arrived and authentication succeeded.
static bool runSspClientProbe(const char *label, const char *probe, const char *ack) {
  Serial.printf("[CLIENT] Connecting (%s)...\n", label);
  BTStatus cs = SerialBT.connect(serverName, 30000);
  String labelCap = label;
  labelCap.setCharAt(0, toupper(labelCap[0]));
  Serial.printf("[CLIENT] %s connect=%s\n", labelCap.c_str(), cs ? "OK" : cs.toString());

  bool ackSeen = false;
  if (cs) {
    SerialBT.print(probe);
    String probeRx;
    uint32_t probeDeadline = millis() + 20000;
    while (millis() < probeDeadline) {
      drainSpp(probeRx);
      if (probeRx.indexOf(ack) >= 0) {
        break;
      }
      delay(10);
    }
    ackSeen = probeRx.indexOf(ack) >= 0;
    if (ackSeen) {
      Serial.printf("[CLIENT] Received: %s\n", ack);
    } else {
      Serial.printf("[CLIENT] %s timeout\n", ack);
    }
    SerialBT.disconnect();
    waitForDisconnect(10000);
  }
  Serial.printf("[CLIENT] %s done connected=%d auth=%d\n", labelCap.c_str(), (int)SerialBT.connected(), (int)authOk);
  return (bool)cs && ackSeen && authOk && !authFailed;
}

// Clears stale bonds and restarts BluetoothSerial with the requested SSP mode.
static BTStatus startSspClient(bool sspInput, bool sspOutput) {
  stopBluetooth();
  resetCaseState();
  (void)clearBonds();
  SerialBT.end(false);
  SerialBT.enableSSP(sspInput, sspOutput);
  return SerialBT.begin(clientName, true);
}

static TestSelectorStatus testSspPasskeyEntry(const char *args) {
  (void)args;
  BTStatus sspStatus = startSspClient(true, false);  // input only -> KeyboardOnly
  Serial.printf("[CLIENT] Passkey begin=%d\n", (int)(bool)sspStatus);
  bool probeOk = runSspClientProbe("passkey", "PASSKEY_PROBE", "PASSKEY_ACK");
  stopBluetooth();
  // Drop the link key created by pairing so it cannot leak into later cases.
  bool bondsCleared = clearBonds();
  stopBluetooth();
  return finishCase((sspStatus && probeOk && bondsCleared) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

static TestSelectorStatus testSspNumericComparison(const char *args) {
  (void)args;
  BTStatus sspStatus = startSspClient(true, true);  // input + output -> DisplayYesNo
  confirmAccept = true;
  Serial.printf("[CLIENT] Numeric begin=%d\n", (int)(bool)sspStatus);
  bool probeOk = runSspClientProbe("numeric", "NUMERIC_PROBE", "NUMERIC_ACK");
  stopBluetooth();
  // Drop the link key created by pairing so it cannot leak into later cases.
  bool bondsCleared = clearBonds();
  stopBluetooth();
  return finishCase((sspStatus && probeOk && bondsCleared) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
}

static TestSelectorStatus testSspPasskeyReject(const char *args) {
  (void)args;
  BTStatus sspStatus = startSspClient(true, false);  // KeyboardOnly
  rejectPasskey = true;
  Serial.printf("[CLIENT] Reject begin=%d\n", (int)(bool)sspStatus);

  Serial.println("[CLIENT] Connecting (reject)...");
  uint32_t startMs = millis();
  BTStatus cs = SerialBT.connect(serverName, 12000);
  uint32_t elapsedMs = millis() - startMs;
  Serial.printf("[CLIENT] Reject connect=%s elapsed=%lu\n", cs ? "OK" : cs.toString(), (unsigned long)elapsedMs);

  stopBluetooth();
  // The rejection must make authentication fail and keep the link down.
  return finishCase((sspStatus && authFailed && !cs) ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL);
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

  registerClientCallbacks();

  // Bonds are kept across boots on purpose and cleared by RESET or per case.
  uint8_t mac[6] = {0};
  char addrStr[18];
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(addrStr, sizeof(addrStr), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  testSelectorPrintReady("CLIENT", CONFIG_IDF_TARGET, "bluedroid", addrStr, "bt_classic=1");
}

void loop() {
  testSelectorPoll("CLIENT", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), onName, onReset);
  delay(10);
}

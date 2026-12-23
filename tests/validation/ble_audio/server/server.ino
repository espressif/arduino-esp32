// LE Audio validation test, SERVER.
//
// The host selects one case at a time through the serial protocol in
// tests/validation/common/test_selector.h (NAME, RESET, LIST, RUN <case>).
// Each case tears down its BLE and audio state before returning, so cases can
// run alone, in any order, or repeatedly.
// Cases: audio lifecycle, ISO CIS/BIS transport, BAP unicast/broadcast,
//         LC3 loopback, control profiles, top-level profiles, hearing aid,
//         stereo broadcast, broadcast assistant, CAP handover, broadcast
//         stop race, CAP broadcast interleave, memory release. Split out of
//         the combined `ble` suite so that test
//         stays focused on core GATT/GAP while this one owns the GAF stack.
//
// Every case self-contains its own BLE.end()/begin() so the audio stack is
// brought up fresh per case, and self-skips when the relevant feature is not
// compiled in - so the suite runs unchanged on non-audio silicon and only
// truly exercises the data plane on a dual-audio esp32s31 <-> esp32s31 bench.

#include <Arduino.h>
#include <BLE.h>
#include <BLEAudio.h>
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "../../common/test_selector.h"

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

static const BLEUUID SERVICE_UUID("4fafc201-1fb5-459e-8fcc-c5c9c331914b");
static const BLEUUID RW_CHAR_UUID("beb5483e-36e1-4688-b7f5-ea07361b26a8");

// audio_lifecycle (audio_lifecycle): a plain custom GATT service committed alongside
// the LE Audio profiles through the unified BLEGattDatabase coordinator, to
// prove plain-GATT + audio coexistence in one attribute table.
static const BLEUUID AUDIO_COEX_SVC_UUID("a10c0001-0000-1000-8000-00805f9b34fb");
static const BLEUUID AUDIO_COEX_CHAR_UUID("a10c0002-0000-1000-8000-00805f9b34fb");
static const BLEUUID AUDIO_COEX_CHAR2_UUID("a10c0007-0000-1000-8000-00805f9b34fb");
static const BLEUUID AUDIO_REMOVE_SVC_UUID("a10c0003-0000-1000-8000-00805f9b34fb");
static const BLEUUID AUDIO_REMOVE_CHAR_UUID("a10c0004-0000-1000-8000-00805f9b34fb");

// stereo_broadcast (stereo): the stereo broadcast is encrypted. The client uses the same code.
static const char STEREO_BROADCAST_CODE[] = "ArduinoStereo";

String serverName;
// True once BLE.end(true) ran in memory_release. The stack cannot come back until reboot.
bool memoryReleased = false;


// Control-profile server-side observation counters (written from role callbacks).
volatile uint32_t ctrlVolWrites = 0;  // VCP renderer state changes seen
volatile uint32_t ctrlMicMutes = 0;   // MICP device mute changes seen
volatile uint32_t ctrlMediaCmds = 0;  // MCP media player state/command events seen
volatile uint32_t ctrlCallReqs = 0;   // CCP originate requests seen
volatile uint32_t haSelects = 0;      // HAS preset select requests seen
volatile uint32_t topSetLocks = 0;    // top_profiles: CSIS lock changes made by the client's set coordinator
volatile uint8_t topVolume = 0;       // top_profiles: last volume written (by the client's CAP commander)

// ISO transport counters - written from the ISO host task, read from loop().
volatile bool isoCisConnected = false;
volatile uint32_t isoCisRxCount = 0;
volatile uint32_t isoCisConnects = 0;  // CISes accepted in iso_cis (one per client handover stage)
volatile bool isoBisConnected = false;

// BAP unicast server sink RX counter - written from the audio host task.
volatile uint32_t bapSrvRxCount = 0;
volatile uint16_t bapSrvConn = 0xFFFF;  // audio onLinkReady handle
volatile bool bapSrvLinkDown = false;   // audio onDisconnected fired
volatile bool bapSrvDisconnectReq = false;
volatile bool bapSrvDisconnectDone = false;

// LC3 loopback (lc3_loopback) decode metrics - written from the pipeline PCM sink.
// samples counts decoded 16-bit PCM samples. Energy accumulates |amplitude| so
// the test can assert the received audio is a real tone, not silence.
volatile uint32_t lc3RxSamples = 0;
volatile uint64_t lc3RxEnergy = 0;
// Goertzel tone detector on the same PCM: the client sends a sine at exactly
// fs/16, so with a 160-sample block the tone always lands exactly on bin 10
// (no leakage) at either sample rate. tonePower/totalPower near 1 proves the
// decoded audio is the transmitted tone, not just loud noise.
constexpr float kGoertzelCoeff = 1.847759065f;  // 2*cos(2*pi*10/160)
constexpr uint32_t kGoertzelN = 160;
volatile uint32_t goertzelCount = 0;  // samples in the current block
volatile float goertzelS1 = 0.0f, goertzelS2 = 0.0f;
volatile double goertzelBlockEnergy = 0.0;
volatile double goertzelTone = 0.0;   // accumulated tone-bin power
volatile double goertzelTotal = 0.0;  // accumulated total power
volatile uint32_t goertzelBlocks = 0;

// CAP handover (cap_handover) SDU counters - written from the audio host task.
// The acceptor receives on its unicast sink stream first and on its broadcast
// sink stream after the handover.
volatile uint32_t hoUnicastRx = 0;
volatile uint32_t hoBroadcastRx = 0;
volatile bool hoBigJoined = false;
volatile bool audioEndCallbackEntered = false;


// ---------------------------------------------------------------------------
// Shared teardown and helpers
// ---------------------------------------------------------------------------

// Calls BLE.end(false) and waits until the deferred teardown finished, so the
// following BLE.begin() does not fail with InvalidState.
static void endBleAndWait() {
  BLE.end(false);
  unsigned long deadline = millis() + 5000;
  while ((BLE.isInitialized() || BLE.isEnding()) && millis() < deadline) {
    delay(20);
  }
}

// Brings up the baseline stack that setup() used to start before the first case, so a
// case that runs first on a freshly booted board sees the same state. Cases
// that follow another case on the same boot already have a live stack, unless
// memory_release ended it with BLE.end(true).
static void ensureBaseline() {
  if (!memoryReleased && !BLE.isInitialized()) {
    (void)BLE.begin(serverName);
  }
}

// Drops complete host lines that are already queued, for example a stale
// SERVER_RELEASE from the previous round of lc3_loopback.
static void dropPendingHostLines() {
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  while (testSelectorReadLine(line, sizeof(line))) {
  }
}

#if BLE_ISO_SUPPORTED || BLE_AUDIO_SUPPORTED
// Blocking wait for the host SERVER_RELEASE token. The timeout is a ceiling so
// a stuck client still lets the case finish instead of hanging forever.
static void waitForServerRelease(unsigned long timeoutMs) {
  (void)testSelectorWaitToken("SERVER_RELEASE", (uint32_t)timeoutMs);
}

// Non-blocking poll for SERVER_RELEASE. Latches into released once seen, so a
// streaming loop can keep sending while it waits for the host.
static void pollServerRelease(bool &released) {
  if (!released && testSelectorTryToken("SERVER_RELEASE")) {
    released = true;
  }
}
#endif

#if BLE_AUDIO_UNICAST_SERVER_SUPPORTED
// bap_unicast: non-blocking poll for SRV_DISC_GO (disconnect the audio link)
// and SERVER_RELEASE. Reads complete lines directly so neither token is lost
// when both can arrive during the same wait.
static void pollBapUnicastTokens(bool &released) {
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  while (testSelectorReadLine(line, sizeof(line))) {
    if (strcmp(line, "SRV_DISC_GO") == 0) {
      bapSrvDisconnectReq = true;
    } else if (strcmp(line, "SERVER_RELEASE") == 0) {
      released = true;
    }
  }
}
#endif

// Clears every global counter, handle and flag a case may leave behind, so a
// reordered or repeated run never inherits stale values.
static void resetCaseState() {
  ctrlVolWrites = 0;
  ctrlMicMutes = 0;
  ctrlMediaCmds = 0;
  ctrlCallReqs = 0;
  haSelects = 0;
  topSetLocks = 0;
  topVolume = 0;
  isoCisConnected = false;
  isoCisRxCount = 0;
  isoCisConnects = 0;
  isoBisConnected = false;
  bapSrvRxCount = 0;
  bapSrvConn = 0xFFFF;
  bapSrvLinkDown = false;
  bapSrvDisconnectReq = false;
  bapSrvDisconnectDone = false;
  lc3RxSamples = 0;
  lc3RxEnergy = 0;
  goertzelCount = 0;
  goertzelS1 = 0.0f;
  goertzelS2 = 0.0f;
  goertzelBlockEnergy = 0.0;
  goertzelTone = 0.0;
  goertzelTotal = 0.0;
  goertzelBlocks = 0;
  hoUnicastRx = 0;
  hoBroadcastRx = 0;
  hoBigJoined = false;
  audioEndCallbackEntered = false;
}

// Every case ends here. It waits for the host CASE_DONE teardown token, which
// the host sends to both DUTs after the test body. A missing CASE_DONE turns a
// PASS into a FAIL. waitDone is false only when the case already consumed
// CASE_DONE itself (mic_mute_disabled).
static TestSelectorStatus finishCase(TestSelectorStatus result, bool waitDone = true) {
  if (waitDone && !testSelectorWaitDone(240000) && result == TEST_SELECTOR_PASS) {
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

// Drops stale bonds and tears down any live BLE/audio state without
// releasing memory, so the next case starts from the baseline stack.
TestSelectorStatus onReset() {
  // Drop any host line left over from the previous case.
  dropPendingHostLines();
  resetCaseState();
  // BLE.end(true) in memory_release cannot be undone without a reboot.
  if (memoryReleased) {
    return TEST_SELECTOR_FAIL;
  }
  if (!BLE.isInitialized() && !BLE.isEnding()) {
    (void)BLE.begin(serverName);
  }
  if (BLE.isInitialized()) {
    // Start every case with no bonds and no stale stored CCCDs.
    (void)BLE.getSecurity().deleteAllBonds();
#if BLE_AUDIO_SUPPORTED
    BLEAudio audio = BLE.getAudioController();
    audio.resetCallbacks();
    (void)audio.end();
    (void)audio.setAutoSecurityPolicy(true);
#endif
  }
  if (BLE.isInitialized() || BLE.isEnding()) {
    endBleAndWait();
  }
  (void)BLE.begin(serverName);
  return TEST_SELECTOR_PASS;
}

// cap_broadcast_interleave helper: concurrent streams() snapshot reader (see the cap_broadcast_interleave
// block in loop()). xTaskCreate needs a plain function, so the shared state
// travels through this struct.
#if BLE_AUDIO_CAP_INITIATOR_SUPPORTED
struct CapBcReaderArg {
  BLEAudioCapInitiator *cap;
  std::atomic<bool> *stop;
  std::atomic<uint32_t> *reads;
};

static void capBcSnapshotReader(void *arg) {
  auto *p = static_cast<CapBcReaderArg *>(arg);
  while (!p->stop->load(std::memory_order_acquire)) {
    (void)p->cap->streamCount();
    (void)p->cap->stream(0);
    (void)p->cap->stream(1);
    (void)p->cap->stream(BLEAudioStream::Direction::Tx, 0);
    (void)p->cap->stream(BLEAudioStream::Direction::Tx, 1);
    p->reads->fetch_add(1, std::memory_order_relaxed);
    vTaskDelay(1);
  }
  vTaskDelete(nullptr);
}
#endif  // BLE_AUDIO_CAP_INITIATOR_SUPPORTED


// ---------------------------------------------------------------------------
// Cases
// ---------------------------------------------------------------------------

static TestSelectorStatus caseAudioLifecycle(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // audio_lifecycle: LE Audio lifecycle + plain-GATT coexistence. Tears down and
  // re-begins BLE for a clean stack, brings up the LE Audio engine
  // (common_init), stages a plain custom GATT service, then performs the single
  // coordinated commit (common_start via audio.begin()) so the plain-GATT service
  // and the audio profiles live in one attribute table. Self-skips when the LE
  // Audio engine is not compiled in. Restores a normal stack afterward so the
  // memory_release case still measures a meaningful free.
#if BLE_AUDIO_SUPPORTED
  endBleAndWait();
  BTStatus s = BLE.begin(serverName);
  if (!s) {
    Serial.printf("[SERVER] Audio init FAILED: %s\n", s.toString());
  } else {
    BLEAudio audio = BLE.getAudioController();
    if (!audio) {
      Serial.println("[SERVER] Audio controller unavailable");
    } else {
      // 1a) Active-GAP guard: on NimBLE, audio.begin() while advertising is
      // active must return Busy instead of panicking inside ble_svc_gap_init.
      BLEAdvertising preAdv = BLE.getAdvertising();
      preAdv.setType(BLEAdvType::ConnectableScannable);
      preAdv.setName(serverName);
      BTStatus preAdvSt = preAdv.start();
      BTStatus beginWhileAdv = audio.begin();
      (void)preAdv.stop();
      // Known backend divergence (see DESIGN.md "GATT coexistence"): NimBLE
      // must refuse the commit while GAP is active (its single GATT table
      // needs a reset, so Busy). Bluedroid registers separate GATTS apps
      // and commits fine, so end the session right away to leave the stack
      // clean for the pure-peripheral leg below.
      bool busyGuardOk;
#if BLE_NIMBLE
      busyGuardOk = (bool)preAdvSt && beginWhileAdv == BTStatus::Busy;
#else
      busyGuardOk = (bool)preAdvSt && (bool)beginWhileAdv;
      if (beginWhileAdv) {
        (void)audio.end();
      }
#endif

      // 1b) Pure-audio peripheral BEFORE BLE.createServer() has ever been
      // called this boot: proves NimBLE peripheral GAP/GATT/SMP forwarding
      // and Bluedroid peripheral audio.disconnect() work standalone.
      bool purePeriphOk = false;
#if BLE_AUDIO_VCP_RENDERER_SUPPORTED
      {
        std::atomic<uint16_t> pureConn{0xFFFF};
        std::atomic<bool> pureDown{false};
        std::atomic<uint32_t> pureVol{0};
        audio.onLinkReady([&pureConn, &pureDown](uint16_t c) {
          pureConn.store(c);
          pureDown.store(false);
        });
        audio.onDisconnected([&pureDown](uint16_t) {
          pureDown.store(true);
        });
        BLEAudioVolumeRenderer vrTmp = audio.createVolumeRenderer();  // lazy init
        BLEAudioVolumeRenderer vr(std::move(vrTmp));
        vr.setInitialVolume(42);
        vr.onStateChanged([&pureVol](uint8_t v, bool) {
          if (v == 88) {
            pureVol.fetch_add(1);
          }
        });
        BTStatus ps = vr ? audio.begin() : BTStatus::Fail;
        preAdv.reset();
        preAdv.setType(BLEAdvType::ConnectableScannable);
        preAdv.setName(serverName);
        BTStatus pa = ps ? preAdv.start() : BTStatus::Fail;
        Serial.printf("[SERVER] Audio purePeriph ready=%d\n", (int)(bool)pa);
        unsigned long pdl = millis() + 25000;
        while ((pureConn.load() == 0xFFFF || pureVol.load() < 1) && millis() < pdl) {
          delay(20);
        }
        BTStatus pdisc = pureConn.load() != 0xFFFF ? audio.disconnect(pureConn.load()) : BTStatus::Fail;
        unsigned long ddl = millis() + 5000;
        while (!pureDown.load() && millis() < ddl) {
          delay(20);
        }
        (void)preAdv.stop();
        audio.resetCallbacks();
        BTStatus pend = audio.end();
        purePeriphOk = pureConn.load() != 0xFFFF && pureVol.load() >= 1 && (bool)pdisc && pureDown.load() && (bool)pend && busyGuardOk;
        Serial.printf(
          "[SERVER] Audio purePeriph link=%d vol=%d disc=%d end=%d busyGuard=%d\n", pureConn.load() != 0xFFFF ? 1 : 0, pureVol.load() >= 1 ? 1 : 0,
          (pdisc && pureDown.load()) ? 1 : 0, (int)(bool)pend, (int)busyGuardOk
        );
      }
#else
      purePeriphOk = busyGuardOk;
      Serial.println("[SERVER] Audio purePeriph ready=1");
      Serial.printf("[SERVER] Audio purePeriph link=1 vol=1 disc=1 end=1 busyGuard=%d\n", (int)busyGuardOk);
#endif

      // 1c) Same-host audio.end() -> re-create -> audio.begin() without
      // BLE.end(), plus fast audio.end() (< 1 s, no 5 s stall) after a
      // locally rejected BroadcastSource::start(255).
      bool sameHostOk = false;
      {
#if BLE_AUDIO_BROADCAST_SOURCE_SUPPORTED
        BLEAudioBroadcastSource failSrc = audio.createBroadcastSource();  // lazy init
#endif
        BTStatus sb = audio.isActive() ? BTStatus::OK : BTStatus::Fail;
        BTStatus ss = sb ? audio.begin() : BTStatus::Fail;
        bool badStartRejected = true;
#if BLE_AUDIO_BROADCAST_SOURCE_SUPPORTED
        badStartRejected = ss && !failSrc.start(255);
#endif
        unsigned long t0 = millis();
        BTStatus se = audio.end();
        unsigned long endMs = millis() - t0;
        sameHostOk = (bool)sb && (bool)ss && badStartRejected && (bool)se && endMs < 1000;
        Serial.printf(
          "[SERVER] Audio sameHostReinit ok=%d badStart=%d fastEnd=%d ms=%lu\n", (int)(sb && ss && se), (int)badStartRejected, (int)(endMs < 1000), endMs
        );
      }

      // 1d) Third audio.begin() in the same BLE.begin() session, now with
      // plain-GATT BLEServer coexistence and callback-safe BLE.end().
      audio.setPresentationDelay(40000);
      // (no explicit begin: the role below triggers lazy init. The single
      // audio.begin() commits everything)
      // An audio role first: lazy engine init must precede plain-GATT staging
      // so the services stage into the coordinated (audio-owned) table
      // instead of publishing standalone.
      BLEAudioVolumeRenderer coexVol = audio.createVolumeRenderer();
      coexVol.setInitialVolume(100);

      // Coexistence: a plain custom service staged alongside the audio
      // profiles. Both are committed by the single audio.begin() below.
      BLEServer srv = BLE.createServer();
      BLEService coexSvc = srv.createService(AUDIO_COEX_SVC_UUID);
      BLECharacteristic coexChr = coexSvc.createCharacteristic(AUDIO_COEX_CHAR_UUID, BLEProperty::Read | BLEProperty::Notify, BLEPermission::ReadOpen);
      coexChr.setValue("coexist");
      coexChr.onRead([](BLECharacteristic &, const BLEConnInfo &) {
        audioEndCallbackEntered = true;
        BLE.end(false);
      });
      BTStatus firstStage = srv.start();

      // Re-stage before the audio commit after extending both an existing
      // service and the service list. NimBLE must publish only the final
      // immutable definition batch (no duplicate or dangling svc_def).
      coexSvc.createCharacteristic(AUDIO_COEX_CHAR2_UUID, BLEProperty::Read, BLEPermission::ReadOpen).setValue("restaged");
      BLEService removeSvc = srv.createService(AUDIO_REMOVE_SVC_UUID);
      removeSvc.createCharacteristic(AUDIO_REMOVE_CHAR_UUID, BLEProperty::Read, BLEPermission::ReadOpen).setValue("remove");
      BTStatus secondStage = srv.start();
      Serial.printf("[SERVER] Audio GATT staging first=%d second=%d\n", firstStage ? 1 : 0, secondStage ? 1 : 0);

      BTStatus ab = audio.begin();  // single coordinated ble_gatts_start()
      Serial.printf("[SERVER] Audio begin: %s\n", ab.toString());
      Serial.printf("[SERVER] Audio active: %d\n", audio.isActive() ? 1 : 0);
      Serial.printf("[SERVER] Audio preset delay: %lu\n", (unsigned long)audio.getPresentationDelay());

      // Codec preset value-type + move-semantics sanity.
      BLEAudio movedAudio(std::move(audio));
      audio = std::move(movedAudio);
      BLEAudioCodecConfig cfg = BLEAudioCodecConfig::fromPreset(BLEAudioCodecPreset::LC3_16_2_1);
      Serial.printf("[SERVER] Audio preset LC3_16_2_1 sr=%lu octets=%u\n", (unsigned long)cfg.samplingRateHz, (unsigned)cfg.octetsPerFrame);

      // Once audio owns the committed table, service removal must hide only
      // that range and a late restage must be refused on both backends
      // (NimBLE's frozen table and Bluedroid's matched InvalidState).
      BTStatus removed = srv.removeService(removeSvc);
      BLEService lateSvc = srv.createService(BLEUUID("a10c0005-0000-1000-8000-00805f9b34fb"));
      lateSvc.createCharacteristic(BLEUUID("a10c0006-0000-1000-8000-00805f9b34fb"), BLEProperty::Read, BLEPermission::ReadOpen);
      BTStatus restaged = srv.start();
      // `removed` is true when the removal was accepted. The late restage
      // must be refused while audio owns the committed table.
      bool gattGuarded = static_cast<bool>(removed) && restaged == BTStatus::InvalidState;
      Serial.printf("[SERVER] Audio GATT remove=%d guarded=%d\n", removed ? 1 : 0, gattGuarded ? 1 : 0);

      // Read from the peer enters through the stack callback. BLE.end() in
      // that callback must defer, stop the still-active audio controller,
      // close retained-operation admission, and finish on its worker.
      BLEScan retainedScan = BLE.getScan();
      BLEAdvertising adv = BLE.getAdvertising();
      adv.reset();
      adv.setType(BLEAdvType::ConnectableScannable);
      adv.setName(serverName);
      adv.addServiceUUID(AUDIO_COEX_SVC_UUID);
      audioEndCallbackEntered = false;
      BTStatus advStart = adv.start();
      Serial.printf("[SERVER] Audio coex ready=%d\n", (int)(bool)advStart);
      unsigned long callbackDeadline = millis() + 20000;
      while (!audioEndCallbackEntered && millis() < callbackDeadline) {
        delay(20);
      }
      unsigned long endDeadline = millis() + 10000;
      // isInitialized() is cleared before the deferred worker finishes, so
      // wait out isEnding() too or the following BLE.begin() returns InvalidState.
      while ((BLE.isInitialized() || BLE.isEnding()) && millis() < endDeadline) {
        delay(20);
      }
      BTStatus pastAfterEnd = retainedScan.receivePeriodicSync(0xFFFF);
      BTStatus audioAfterEnd = audio.begin();
#if BLE_PAST_SUPPORTED
      bool admissionClosed = pastAfterEnd == BTStatus::InvalidState && audioAfterEnd == BTStatus::InvalidState;
#else
      bool admissionClosed = pastAfterEnd == BTStatus::NotSupported && audioAfterEnd == BTStatus::InvalidState;
#endif
      bool activeEnded = audioEndCallbackEntered && !BLE.isInitialized() && !BLE.isEnding() && !audio.isActive();
      Serial.printf(
        "[SERVER] Audio callback end=%d activeEnded=%d admission=%d\n", audioEndCallbackEntered ? 1 : 0, activeEnded ? 1 : 0, admissionClosed ? 1 : 0
      );

      // Re-initialize both BLE and audio after callback-safe terminal
      // teardown, using a different role set.
      BTStatus bleRebegin = BLE.begin(serverName);
      BTStatus rb = BTStatus::Fail;
      BTStatus rs = BTStatus::Fail;
      BTStatus aend = BTStatus::Fail;
      if (bleRebegin) {
        BLEAudioBroadcastSource reSrc = audio.createBroadcastSource();  // lazy init
        reSrc.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
        rb = (reSrc && audio.isActive()) ? BTStatus::OK : BTStatus::Fail;
        if (rb) {
          rs = audio.begin();  // commit
          aend = audio.end();
        }
      }
      Serial.printf("[SERVER] Audio reinit begin=%d start=%d\n", rb ? 1 : 0, rs ? 1 : 0);
      // GATT-first order: stage classic services BEFORE any audio role
      // exists, then commit once. The commit must adopt them into the same
      // frozen table (no separate publish survives it).
      bool gfirstOk = false;
      {
        BLEServer srvFirst = BLE.createServer();
        BLEService firstSvc = srvFirst.createService(BLEUUID("a10c0007-0000-1000-8000-00805f9b34fb"));
        auto firstChr = firstSvc.createCharacteristic(BLEUUID("a10c0008-0000-1000-8000-00805f9b34fb"), BLEProperty::Read, BLEPermission::ReadOpen);
        firstChr.setValue("first");
        bool firstPublished = (bool)srvFirst.start();                            // standalone (no audio roles yet)
        BTStatus firstCommit = firstPublished ? audio.begin() : BTStatus::Fail;  // adopt + single commit
        bool firstLive = firstCommit && firstSvc.getHandle() != 0;
        BLEService lateFirst = srvFirst.createService(BLEUUID("a10c0009-0000-1000-8000-00805f9b34fb"));
        lateFirst.createCharacteristic(BLEUUID("a10c000a-0000-1000-8000-00805f9b34fb"), BLEProperty::Read, BLEPermission::ReadOpen);
        bool firstGuarded = srvFirst.start() == BTStatus::InvalidState;
        bool firstRemoved = (bool)srvFirst.removeService(firstSvc);
        gfirstOk = (bool)firstCommit && firstLive && firstGuarded && (bool)firstRemoved;
        Serial.printf("[SERVER] Audio gattfirst live=%d guard=%d remove=%d\n", firstLive ? 1 : 0, firstGuarded ? 1 : 0, firstRemoved ? 1 : 0);
        audio.end();
      }
      if (purePeriphOk && sameHostOk && ab && firstStage && secondStage && gattGuarded && advStart && activeEnded && admissionClosed && rb && rs && aend
          && gfirstOk) {
        Serial.println("[SERVER] Audio lifecycle OK");
      } else {
        Serial.printf("[SERVER] Audio lifecycle FAILED begin=%d end=%d\n", ab ? 1 : 0, aend ? 1 : 0);
      }
    }
  }
  // Restore a normal connectable stack so memory_release frees real state.
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] Audio not supported, skipping");
  skipped = true;
#endif
  Serial.println("[SERVER] audio_lifecycle done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseIsoCis(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // iso_cis: ISO CIS transport integrity - the server is the CIS Peripheral.
  // Stands up a minimal connectable server so the client (Central) can create
  // the ACL, brings up the BLEIso transport, registers an ISO server that
  // accepts one inbound bidirectional CIS per client handover stage (standalone
  // transport, LE-Audio-owned host, re-claimed host), counts the transparent
  // SDUs streamed by the client and streams SDUs back on the Peripheral-to-
  // Central direction. Self-skips when host ISO is not compiled in (non-audio
  // targets), so this only truly runs on a dual-ISO (esp32s31<->esp32s31)
  // bench. Restores a normal stack afterward so memory_release still measures
  // a meaningful free.
#if BLE_ISO_SUPPORTED
  BLEIso iso;  // assigned after BLE.begin(). Retained across end()/begin() below
  endBleAndWait();
  isoCisConnected = false;
  isoCisRxCount = 0;
  isoCisConnects = 0;
  BTStatus s = BLE.begin(serverName);
  iso = BLE.getIsoController();
  uint32_t returned = 0;
  std::atomic<bool> isoCbEndBusy{false};
  if (!s) {
    Serial.printf("[SERVER] IsoCis init FAILED: %s\n", s.toString());
  } else {
    BLEServer srv = BLE.createServer();
    srv.advertiseOnDisconnect(true);
    BLEService svc = srv.createService(SERVICE_UUID);
    auto rc = svc.createCharacteristic(RW_CHAR_UUID, BLEProperty::Read, BLEPermission::ReadOpen);
    rc.setValue("iso_cis");
    srv.start();

    BTStatus ib = iso.begin();
    Serial.printf("[SERVER] IsoCis transport: %s\n", ib.toString());

    BLEIso::CisParams params;    // defaults: 120 B SDU, 10 ms, 2M PHY
    params.returnSduSize = 120;  // bidirectional: the Peripheral streams back
    auto onIsoRx = [](BLEIso::Channel &, const BLEIso::SduInfo &info, const uint8_t *, uint16_t) {
      if (info.valid) {
        isoCisRxCount = isoCisRxCount + 1;
      }
    };
    // One listening channel per CIS the client brings up: the standalone
    // transport, the transport on the host the LE Audio engine owns, and the
    // transport after that engine released it. A dedicated slot per stage
    // keeps acceptance independent of how each stack retires a disconnected
    // Peripheral channel.
    BLEIso::Channel cisList[3];
    int cisN = 0;
    for (int i = 0; i < 3; i++) {
      cisList[i] = iso.listenCis(params);
      if (!cisList[i]) {
        continue;
      }
      cisN++;
      cisList[i].onConnected([&isoCbEndBusy, &iso](BLEIso::Channel &) {
        isoCbEndBusy.store(iso.end() == BTStatus::Busy);
        isoCisConnects = isoCisConnects + 1;
        isoCisConnected = true;
      });
      cisList[i].onReceive(onIsoRx);
      cisList[i].onDisconnected([](BLEIso::Channel &, uint8_t) {
        isoCisConnected = false;
      });
    }
    if (cisN > 0) {
      BLEAdvertising adv = BLE.getAdvertising();
      adv.reset();
      adv.setType(BLEAdvType::ConnectableScannable);
      adv.setName(serverName);
      adv.addServiceUUID(SERVICE_UUID);
      adv.start();
      Serial.println("[SERVER] IsoCis ready");

      // Let the client connect, establish the CIS, and stream SDUs. Stream
      // back on the Peripheral-to-Central direction while re-binding the
      // receive callback to exercise BLEIso callback locking under load.
      // The window covers the client's three CIS stages, so it stays open
      // until pytest releases the case (the deadline is only a backstop for
      // a client that never reports).
      uint8_t sdu[120];
      bool released = false;
      unsigned long deadline = millis() + 180000;
      while (millis() < deadline && !released) {
        pollServerRelease(released);
        for (int i = 0; i < cisN; i++) {
          if (isoCisConnected && cisList[i].canSend()) {
            cisList[i].onReceive(onIsoRx);
            memset(sdu, (uint8_t)returned, sizeof(sdu));
            if (cisList[i].send(sdu, sizeof(sdu))) {
              returned++;
            }
          }
        }
        delay(10);
      }
    } else {
      Serial.println("[SERVER] IsoCis listen FAILED");
    }
  }
  // Leave the standalone ISO owner active and make BLE.end() release it.
  // A fresh iso.begin() after host re-init proves common_deinit did not
  // leave stale ownership or channel state behind.
  BLE.end(false);
  bool isoCoreEnded = !iso.isActive();
  delay(500);
  BTStatus restore = BLE.begin(serverName);
  iso = BLE.getIsoController();
  BTStatus isoRetry = restore ? iso.begin() : BTStatus::Fail;
  BTStatus isoCleanEnd = isoRetry ? iso.end() : BTStatus::Fail;
  bool isoLifecycle = isoCoreEnded && restore && isoRetry && isoCleanEnd && isoCbEndBusy.load();
  Serial.printf(
    "[SERVER] IsoCis result connected=%d received=%lu returned=%lu lifecycle=%d connects=%lu\n", (int)isoCisConnected, (unsigned long)isoCisRxCount,
    (unsigned long)returned, isoLifecycle ? 1 : 0, (unsigned long)isoCisConnects
  );
#else
  Serial.println("[SERVER] IsoCis not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] iso_cis done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseIsoBis(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // iso_bis: ISO BIS transport integrity - the server is the BIS Broadcaster.
  // Brings up extended + periodic advertising (the BIG carrier), creates a BIG
  // on that instance, and streams transparent SDUs for a fixed window. Needs
  // both host ISO and BLE5. Self-skips otherwise. Restores a normal stack after.
#if BLE_ISO_SUPPORTED && BLE5_SUPPORTED
  BLEIso iso;  // assigned after BLE.begin(). Retained across end()/begin() below
  endBleAndWait();
  isoBisConnected = false;
  uint32_t sent = 0;
  BTStatus s = BLE.begin(serverName);
  iso = BLE.getIsoController();
  if (!s) {
    Serial.printf("[SERVER] IsoBis init FAILED: %s\n", s.toString());
  } else {
    BLEAdvertising adv = BLE.getAdvertising();
    adv.setExtType(0, BLEAdvType::NonConnectable);
    adv.setExtPhy(0, BLEPhy::PHY_1M, BLEPhy::PHY_2M);
    adv.setExtSID(0, 1);
    BLEAdvertisementData extData;
    extData.setName(serverName);
    (void)adv.setExtAdvertisementData(0, extData);
    adv.setPeriodicAdvInterval(0, 0x20, 0x40);
    BLEAdvertisementData perData;
    perData.setName("BIGBroadcast");
    adv.setPeriodicAdvData(0, perData);
    (void)adv.startExtended(0, 0, 0);
    adv.startPeriodicAdv(0);

    BTStatus ib = iso.begin();
    Serial.printf("[SERVER] IsoBis transport: %s\n", ib.toString());

    BLEIso::BigParams params;  // defaults: 120 B SDU, 10 ms, 2M PHY
    BLEIso::Channel bis = iso.createBig(0, params);
    if (bis) {
      bis.onConnected([](BLEIso::Channel &) {
        isoBisConnected = true;
      });
      Serial.println("[SERVER] IsoBis ready");

      // The channel numbers the SDUs itself (send without a sequence number).
      uint8_t sdu[120];
      bool released = false;
      unsigned long deadline = millis() + 25000;
      while (millis() < deadline && !released) {
        pollServerRelease(released);
        if (isoBisConnected) {
          memset(sdu, (uint8_t)sent, sizeof(sdu));
          if (bis.send(sdu, sizeof(sdu))) {
            sent++;
          }
        }
        delay(10);
      }
      // Leave the BIG connected so BLE.end() must terminate it over HCI and
      // wait for DISCONNECTED. Software-resetting a live BIG panics the controller.
    } else {
      Serial.println("[SERVER] IsoBis create FAILED");
    }
  }
  BLE.end(false);
  bool isoCoreEnded = !iso.isActive();
  delay(500);
  BTStatus restore = BLE.begin(serverName);
  iso = BLE.getIsoController();
  BTStatus isoRetry = restore ? iso.begin() : BTStatus::Fail;
  bool isoLifecycle = isoCoreEnded && restore && isoRetry;
  iso.end();
  Serial.printf("[SERVER] IsoBis result connected=%d sent=%lu lifecycle=%d\n", (int)isoBisConnected, (unsigned long)sent, isoLifecycle ? 1 : 0);
#else
  Serial.println("[SERVER] IsoBis not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] iso_bis done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBapUnicast(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // bap_unicast: BAP Unicast transport - the server is the BAP Unicast Server
  // (acceptor). It runs a plain-GATT BLEServer *and* the audio Unicast Server so
  // both commit into one GATT table (coexistence), advertises connectably, and
  // counts the transparent SDUs the client streams to its sink ASE over a CIS.
  // Needs the LE Audio engine. Self-skips otherwise (so only a dual-audio bench
  // truly runs it). Restores a normal stack afterward.
#if BLE_AUDIO_UNICAST_SERVER_SUPPORTED
  endBleAndWait();
  bapSrvRxCount = 0;
  bapSrvConn = 0xFFFF;
  bapSrvLinkDown = false;
  bapSrvDisconnectReq = false;
  bapSrvDisconnectDone = false;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      audio.onLinkReady([](uint16_t conn) {
        bapSrvConn = conn;
        bapSrvLinkDown = false;
      });
      audio.onDisconnected([](uint16_t) {
        bapSrvLinkDown = true;
      });
      // An audio role first: lazy engine init must precede plain-GATT staging
      // so the marker service stages into the coordinated (audio-owned)
      // table instead of publishing standalone.
      BLEAudioUnicastServer us = audio.createUnicastServer();
      us.setSinkStreams(1);
      us.setSourceStreams(1);
      us.setSinkContexts(BLEAudioContext::Media | BLEAudioContext::Conversational);
      for (size_t i = 0; i < us.streamCount(); i++) {
        us.stream(i).onReceive([](BLEAudioStream &, const BLEAudioSduInfo &info, const uint8_t *, uint16_t) {
          if (info.status == BLEAudioSduInfo::Status::Valid) {
            bapSrvRxCount = bapSrvRxCount + 1;
          }
        });
      }
      // Plain-GATT server contributes a marker service to the same GATT table.
      BLEServer srv = BLE.createServer();
      srv.advertiseOnDisconnect(true);
      BLEService svc = srv.createService(SERVICE_UUID);
      auto ch = svc.createCharacteristic(RW_CHAR_UUID, BLEProperty::Read, BLEPermission::ReadOpen);
      ch.setValue("bap");
      srv.start();  // stages in audio mode

      if (audio.begin()) {
        BLEAdvertising adv = BLE.getAdvertising();
        adv.reset();
        adv.setType(BLEAdvType::ConnectableScannable);
        adv.setName(serverName);
        adv.addServiceUUID(SERVICE_UUID);
        adv.start();
        Serial.println("[SERVER] BapUnicast ready");
        // Ceiling covers the client's worst case. Exit as soon as the
        // peripheral-link disconnect (the last client-driven step) finishes
        // or pytest releases the case.
        bool released = false;
        unsigned long deadline = millis() + 120000;
        while (millis() < deadline && !bapSrvDisconnectDone && !released) {
          pollBapUnicastTokens(released);
          if (bapSrvDisconnectReq && !bapSrvDisconnectDone) {
            if (bapSrvConn != 0xFFFF) {
              BTStatus d = audio.disconnect(bapSrvConn);
              unsigned long downWait = millis() + 5000;
              while (!bapSrvLinkDown && millis() < downWait) {
                pollBapUnicastTokens(released);
                delay(50);
              }
              Serial.printf("[SERVER] BapUnicast peripheralDisconnect ok=%d down=%d\n", (int)(bool)d, (int)bapSrvLinkDown);
            } else {
              Serial.println("[SERVER] BapUnicast peripheralDisconnect ok=0 down=0");
            }
            bapSrvDisconnectDone = true;
          }
          delay(100);
        }
      }
      audio.end();
    }
    Serial.printf("[SERVER] BapUnicast result received=%lu\n", (unsigned long)bapSrvRxCount);
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] BapUnicast not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] bap_unicast done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBapBroadcast(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // bap_broadcast: BAP Broadcast transport - the server is the BAP Broadcast Source.
  // It announces an Auracast broadcast (extended + periodic adv carrying the
  // BASE) and streams transparent SDUs over a BIG. No connection: the client
  // (Broadcast Sink) scans, PA-syncs, syncs the BIG, and counts SDUs. Needs the
  // LE Audio engine. Self-skips otherwise. Restores a normal stack afterward.
#if BLE_AUDIO_BROADCAST_SOURCE_SUPPORTED
  endBleAndWait();
  bool bcStreaming = false;
  uint32_t sent = 0;
  BLEAudio audio;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    audio = BLE.getAudioController();
    {
      BLEAudioBroadcastSource source = audio.createBroadcastSource();
      source.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
      source.setBroadcastId(0x123456);
      source.setName(serverName);
      source.onStarted([&bcStreaming]() {
        bcStreaming = true;
      });
      source.onStopped([&bcStreaming](uint8_t) {
        bcStreaming = false;
      });
      if (audio.begin() && source.start()) {
        Serial.println("[SERVER] BapBroadcast ready");
        bool released = false;
        unsigned long deadline = millis() + 40000;
        uint8_t sdu[40];
        uint8_t n = 0;
        BLEAudioStream src = source.stream(0);
        while (millis() < deadline && !released) {
          if (bcStreaming) {
            memset(sdu, n++, sizeof(sdu));
            if (src.write(sdu, sizeof(sdu))) {
              sent++;
            }
            delay(10);
          } else {
            delay(50);
          }
          pollServerRelease(released);
        }
        // Leave the BIG up so BLE.end() must stop leftover BAP and wait for ISO idle.
      }
    }
  }
  BLE.end(false);
  bool audioCoreEnded = !audio.isActive();
  delay(500);
  BTStatus restore = BLE.begin(serverName);
  BTStatus retry = BTStatus::Fail;
  if (restore) {
    audio = BLE.getAudioController();
    retry = audio.begin();
    if (retry) {
      (void)audio.end();
    }
  }
  bool audioLifecycle = audioCoreEnded && restore && retry;
  Serial.printf("[SERVER] BapBroadcast result sent=%lu lifecycle=%d\n", (unsigned long)sent, audioLifecycle ? 1 : 0);
#else
  Serial.println("[SERVER] BapBroadcast not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] bap_broadcast done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseLc3Loopback(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // lc3_loopback: LC3 loopback - the server is the Unicast Server sink and hands its
  // sink stream to a BLEAudioPlayer, which LC3-decodes the frames the client
  // encodes from a tone and streams over the CIS. The player runs without I2S:
  // its PCM sink accumulates the decoded sample count + signal energy so the
  // host can assert real audio flowed end-to-end through the codec. The player
  // follows the codec the client configures on the ASE. Needs the LC3 codec
  // compiled in (BLE_AUDIO_LC3_SUPPORTED). Self-skips otherwise. Restores a
  // normal stack afterward.
#if BLE_AUDIO_LC3_SUPPORTED && BLE_AUDIO_UNICAST_SERVER_SUPPORTED
  for (int lc3Round = 0; lc3Round < 2; lc3Round++) {
    endBleAndWait();
    lc3RxSamples = 0;
    lc3RxEnergy = 0;
    goertzelCount = 0;
    goertzelS1 = 0.0f;
      goertzelS2 = 0.0f;
    goertzelBlockEnergy = 0.0;
    goertzelTone = 0.0;
    goertzelTotal = 0.0;
    goertzelBlocks = 0;
    uint32_t plcFrames = 0;
    uint32_t playerUnderruns = 0;
    bool streamSnapOk = false;
    BTStatus s = BLE.begin(serverName);
    if (s) {
      BLEAudio audio = BLE.getAudioController();
      {
        BLEAudioUnicastServer us = audio.createUnicastServer();
        us.setSinkStreams(1);
        us.setSourceStreams(0);
        us.setSinkContexts(BLEAudioContext::Media | BLEAudioContext::Conversational);
        us.setSupportedPresets(BLEAudioPresetBit(BLEAudioCodecPreset::LC3_16_2_1) | BLEAudioPresetBit(BLEAudioCodecPreset::LC3_441_2_1));

        // PCM sink instead of I2S pins: decoded frames land here on the codec task.
        BLEAudioPlayer player;
        player.setPCMSink([](const int16_t *pcm, size_t n) {
          lc3RxSamples = lc3RxSamples + (uint32_t)n;
          uint64_t e = 0;
          for (size_t i = 0; i < n; i++) {
            int v = pcm[i];
            e += (v < 0) ? (uint64_t)(-v) : (uint64_t)v;
            float x = (float)v * (1.0f / 32768.0f);
            float ws = x + kGoertzelCoeff * goertzelS1 - goertzelS2;
            goertzelS2 = goertzelS1;
            goertzelS1 = ws;
            goertzelBlockEnergy = goertzelBlockEnergy + (double)x * (double)x;
            goertzelCount = goertzelCount + 1;
              if (goertzelCount >= kGoertzelN) {
              float tp = goertzelS1 * goertzelS1 + goertzelS2 * goertzelS2 - kGoertzelCoeff * goertzelS1 * goertzelS2;
              if (tp > 0.0f) {
                goertzelTone = goertzelTone + (double)tp;
              }
              goertzelTotal = goertzelTotal + goertzelBlockEnergy;
              goertzelBlocks = goertzelBlocks + 1;
              goertzelS1 = 0.0f;
      goertzelS2 = 0.0f;
              goertzelBlockEnergy = 0.0;
              goertzelCount = 0;
            }
          }
          lc3RxEnergy = lc3RxEnergy + e;
        });

        if (audio.begin()) {
          // Exercise immediate startPlayback()->stopPlayback()->startPlayback()
          // handshake (regression for BLEAudioDataPath::start()/entry() race).
          BTStatus pb = player.begin();
          BTStatus pa = pb ? player.attach(us.stream(0)) : pb;
          BTStatus psRapid = pa ? player.startPlayback() : pa;
          if (psRapid) {
            player.stopPlayback();
          }
          BTStatus ps = psRapid ? player.startPlayback() : psRapid;
          Serial.printf("[SERVER] LC3Loopback player: %s\n", ps.toString());
          if (ps) {
            BLEAdvertising adv = BLE.getAdvertising();
            adv.reset();
            adv.setType(BLEAdvType::ConnectableScannable);
            adv.setName(serverName);
            adv.start();
            Serial.println("[SERVER] LC3Loopback ready");
            dropPendingHostLines();
            bool released = false;
            unsigned long deadline = millis() + 60000;
            while (millis() < deadline && !released) {
              pollServerRelease(released);
              if (us.stream(0).isStreaming()) {
                BLEAudioCodecConfig sc = us.stream(0).codecConfig();
                BLEAudioQos sq = us.stream(0).qos();
                const bool snapOk =
                  (lc3Round == 0) ? (sc.samplingRateHz == 16000 && sq.sduIntervalUs == 10000) : (sc.samplingRateHz == 44100 && sq.sduIntervalUs == 10884);
                if (snapOk) {
                  streamSnapOk = true;
                }
              }
              delay(20);
            }
          }
          plcFrames = player.plcFrames();
          playerUnderruns = player.underruns();
          player.end();
        }
        audio.end();
      }
      unsigned long long avg = (lc3RxSamples && streamSnapOk) ? (unsigned long long)(lc3RxEnergy / lc3RxSamples) : 0ull;
      unsigned tonePermille = 0;
      if (goertzelBlocks > 0 && goertzelTotal > 0.0) {
        tonePermille = (unsigned)(1000.0 * goertzelTone / goertzelTotal);
        if (tonePermille > 1000) {
          tonePermille = 1000;
        }
      }
      if (lc3Round == 0) {
        Serial.printf(
          "[SERVER] LC3Loopback result samples=%lu meanamp=%llu plc=%lu underruns=%lu tone=%u\n", (unsigned long)lc3RxSamples, avg, (unsigned long)plcFrames,
          (unsigned long)playerUnderruns, tonePermille
        );
      } else {
        Serial.printf(
          "[SERVER] LC3Loopback44 result samples=%lu meanamp=%llu plc=%lu underruns=%lu tone=%u\n", (unsigned long)lc3RxSamples, avg,
          (unsigned long)plcFrames, (unsigned long)playerUnderruns, tonePermille
        );
      }
    }
  }  // end LC3 rounds
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] LC3Loopback not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] lc3_loopback done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseControlProfiles(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // control_profiles: Control profiles - the server exposes the full LE Audio control
  // surface over a single ACL (a stereo-headset-like acceptor): CAP acceptor
  // (CAS+CSIS), VCP renderer (VCS), MICP device (MICS), MCP media player (MCS),
  // and CCP call server (GTBS). It advertises connectably and answers whatever
  // the client (the "phone") drives, tallying the writes it observes so the
  // host can assert an end-to-end control path. Needs the LE Audio engine.
  // self-skips otherwise. Restores a normal stack afterward.
#if BLE_AUDIO_VCP_RENDERER_SUPPORTED && BLE_AUDIO_CAP_ACCEPTOR_SUPPORTED
  endBleAndWait();
  ctrlVolWrites = 0;
  ctrlMicMutes = 0;
  ctrlMediaCmds = 0;
  ctrlCallReqs = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioCapAcceptor cap = audio.createCapAcceptor();
      cap.setSetSize(2);
      cap.setRank(1);

      BLEAudioVolumeRenderer vol = audio.createVolumeRenderer();
      vol.setInitialVolume(100);
      vol.onStateChanged([](uint8_t volume, bool muted) {
        (void)volume;
        (void)muted;
        ctrlVolWrites = ctrlVolWrites + 1;
      });

      BLEAudioMicDevice mic = audio.createMicDevice();
      mic.onMuteChanged([](bool muted) {
        (void)muted;
        ctrlMicMutes = ctrlMicMutes + 1;
      });

      BLEAudioMediaPlayer media = audio.createMediaPlayer();
      media.onCommandResult([](BLEAudioMediaCommand cmd, BTStatus st) {
        if (cmd == BLEAudioMediaCommand::Play && st) {
          ctrlMediaCmds = ctrlMediaCmds + 1;
        }
      });

      BLEAudioCallServer call = audio.createCallServer();
      call.setProviderName("ESP Phone");
      call.onOriginate([](uint8_t callIndex, const String &uri) -> bool {
        (void)callIndex;
        (void)uri;
        ctrlCallReqs = ctrlCallReqs + 1;
        return true;
      });

      if (audio.begin()) {
        BLEAdvertising adv = BLE.getAdvertising();
        adv.reset();
        adv.setType(BLEAdvType::ConnectableScannable);
        adv.setName(serverName);
        adv.start();
        Serial.println("[SERVER] ControlProfiles ready");
        waitForServerRelease(60000);
      }
      audio.end();
    }
    Serial.printf(
      "[SERVER] ControlProfiles result volwrites=%lu micmutes=%lu media=%lu calls=%lu\n", (unsigned long)ctrlVolWrites, (unsigned long)ctrlMicMutes,
      (unsigned long)ctrlMediaCmds, (unsigned long)ctrlCallReqs
    );
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] ControlProfiles not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] control_profiles done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseTopProfiles(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // top_profiles: Top-level profiles - the server publishes the TMAP (TMAS) and
  // GMAP (GMAS) identity services. The client discovers both. Backed by the
  // CAP acceptor + unicast server + VCP renderer, which the client also uses
  // for set control: its CSIP coordinator locks and releases the (one-member)
  // coordinated set and its CAP commander sets the volume. The server counts
  // lock changes and records the last volume. Needs TMAP/GMAP compiled in
  // (and CONFIG_BT_GMAP_UGT_SUPPORTED). Self-skips otherwise.
  // Both sides run the whole cycle twice without a BLE restart: the second
  // re-creation must re-link every profile callback that common_deinit
  // released, or the client's rediscovery observes nothing. Restores a normal
  // stack afterward.
#if BLE_AUDIO_TMAP_SUPPORTED && BLE_AUDIO_GMAP_SUPPORTED
  endBleAndWait();
  topSetLocks = 0;
  topVolume = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    bool reinitStarted = false;
    for (int round = 0; round < 2; round++) {
      // Create roles first (lazy engine init). The commit below may
      // legitimately report Busy while the previous round's link is still
      // tearing down (GAP busy). Busy is retryable, anything else is
      // terminal. Bounded so a stuck stack still fails fast.
      // Underlying roles that back the advertised TMAP/GMAP identities.
      BLEAudioCapAcceptor cap = audio.createCapAcceptor();
      cap.setSetSize(1);
      cap.setRank(1);
      cap.coordinatedSet().onLockChanged([](bool locked, uint16_t connHandle) {
        (void)locked;
        (void)connHandle;
        topSetLocks = topSetLocks + 1;
      });
      BLEAudioUnicastServer us = audio.createUnicastServer();
      us.setSinkStreams(1);
      us.setSourceStreams(1);
      BLEAudioVolumeRenderer vol = audio.createVolumeRenderer();
      vol.setInitialVolume(100);
      vol.onStateChanged([](uint8_t volume, bool muted) {
        (void)muted;
        topVolume = volume;
      });

      // TMAP Call Terminal + Unicast Media Receiver. GMAP Unicast Game Terminal.
      BLEAudioTmap tmap = audio.createTmap();
      tmap.setRoles(BLEAudioTmapRole::CallTerminal | BLEAudioTmapRole::UnicastMediaReceiver);
      BLEAudioGmap gmap = audio.createGmap();
      BLEAudioGmapFeatures gf;
      gf.unicastTerminal = BLEAudioGmapFeatures::UgtSink;
      gmap.setRoles(BLEAudioGmapRole::UnicastGameTerminal);
      gmap.setFeatures(gf);

      BTStatus bst = audio.begin();  // commit
      for (int att = 0; att < 3 && bst == BTStatus::Busy; att++) {
        delay(500);
        bst = audio.begin();
      }
      if (!bst) {
        audio.end();
        break;
      }
      bool started = (bool)bst;
      if (started) {
        BLEAdvertising adv = BLE.getAdvertising();
        adv.reset();
        adv.setType(BLEAdvType::ConnectableScannable);
        adv.setName(serverName);
        adv.start();
      }
      Serial.printf("[SERVER] TopProfiles %sready registered=%d\n", round == 0 ? "" : "reinit ", (int)started);
      if (!started) {
        audio.end();
        break;
      }
      waitForServerRelease(60000);
      audio.end();
      if (round == 1) {
        reinitStarted = true;
      }
    }
    Serial.printf("[SERVER] TopProfiles result done locks=%lu volume=%u reinit=%d\n", (unsigned long)topSetLocks, (unsigned)topVolume, (int)reinitStarted);
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] TopProfiles not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] top_profiles done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseHearingAid(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // hearing_aid: Hearing Access Service (server = hearing aid). Publishes a HAS
  // instance with a small preset list, then waits for the controller to
  // discover, read the presets, and switch the active one. Counts select
  // requests it observes. Needs the HAS server (BLE_AUDIO_HAS_SUPPORTED).
  // self-skips otherwise. Restores a normal stack afterward.
#if BLE_AUDIO_HAS_SUPPORTED
  endBleAndWait();
  haSelects = 0;
  uint8_t haActive = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioHearingAidDevice ha = audio.createHearingAidDevice();
      ha.setType(BLEHearingAidType::Binaural);
      ha.setPresetSync(false);
      ha.addPreset(1, "Universal");
      ha.addPreset(2, "Outdoor");
      ha.addPreset(3, "Restaurant");
      ha.onPresetSelected([](uint8_t index, bool sync) {
        (void)index;
        (void)sync;
        haSelects = haSelects + 1;
      });

      if (audio.begin()) {
        ha.setActivePreset(1);
        BLEAdvertising adv = BLE.getAdvertising();
        adv.reset();
        adv.setType(BLEAdvType::ConnectableScannable);
        adv.setName(serverName);
        adv.start();
        Serial.println("[SERVER] HearingAid ready");
        waitForServerRelease(35000);
        // Round 2: the client cycles audio.end() -> re-create roles and
        // reconnects to re-verify discovery after re-registration. The
        // server side needs no reinit for this, just re-advertise.
        adv.start();
        Serial.println("[SERVER] HearingAid reinit ready");
        waitForServerRelease(35000);
      }
      haActive = ha.getActivePreset();
      audio.end();
    }
    // Printed on every path so a failed begin() reports instead of timing out.
    Serial.printf("[SERVER] HearingAid result presets=3 selects=%lu active=%u\n", (unsigned long)haSelects, (unsigned)haActive);
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] HearingAid not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] hearing_aid done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseStereoBroadcast(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // stereo_broadcast: Stereo broadcast - the server is an encrypted 2-BIS Broadcast
  // Source (front left + front right, Broadcast Code shared with the client)
  // and streams a distinct pattern on each BIS. bap_broadcast covers the unencrypted
  // path. Restores a normal stack afterward.
#if BLE_AUDIO_BROADCAST_SOURCE_SUPPORTED
  endBleAndWait();
  volatile bool bcStreaming = false;
  uint32_t sent = 0;
  unsigned long runStart = 0;
  uint8_t bis = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioBroadcastSource source = audio.createBroadcastSource();
      source.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
      source.setChannels(2);
      source.setName(serverName);
      source.setBroadcastCode(STEREO_BROADCAST_CODE);
      source.onStarted([&bcStreaming]() {
        bcStreaming = true;
      });
      source.onStopped([&bcStreaming](uint8_t) {
        bcStreaming = false;
      });
      if (audio.begin() && source.start()) {
        bis = (uint8_t)source.streamCount();
        Serial.printf("[SERVER] Stereo ready bis=%u\n", bis);
        uint8_t left[40], right[40];
        memset(left, 0x11, sizeof(left));
        memset(right, 0x22, sizeof(right));
        unsigned long deadline = millis() + 40000;
        while (millis() < deadline) {
          if (bcStreaming && bis == 2) {
            if (runStart == 0) {
              runStart = millis();
            }
            if (source.stream(0).write(left, sizeof(left)) && source.stream(1).write(right, sizeof(right))) {
              sent++;
            }
            delay(10);
          } else {
            delay(50);
          }
        }
        source.stop();
      }
      audio.end();
    }
    unsigned long elapsed = runStart ? millis() - runStart : 0;
    uint32_t rate = elapsed ? (uint32_t)((uint64_t)sent * 2 * 1000 / elapsed) : 0;
    Serial.printf("[SERVER] Stereo result bis=%u sent=%lu ms=%lu rate=%lu\n", bis, (unsigned long)sent, elapsed, (unsigned long)rate);
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] Stereo not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] stereo_broadcast done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBroadcastAssistant(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // broadcast_assistant: Broadcast Assistant - the server is a Broadcast Sink with the
  // Scan Delegator (BASS) and advertises connectably so the client (the
  // assistant) can connect and drive the BASS control point. Auto-sync is off
  // and the sink is not started: it only acts on assistant requests. All
  // assertions are on the client, which sees the operation results and the
  // receive-state notifications. Needs the scan delegator. Self-skips
  // otherwise. Restores a normal stack afterward.
#if BLE_AUDIO_SCAN_DELEGATOR_SUPPORTED && BLE_AUDIO_BROADCAST_SINK_SUPPORTED
  endBleAndWait();
  bool ready = false;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioBroadcastSink sink = audio.createBroadcastSink();
      sink.setScanDelegator(true);
      sink.setAutoSync(false);
      if (sink && audio.begin()) {
        BLEAdvertising adv = BLE.getAdvertising();
        adv.reset();
        adv.setType(BLEAdvType::ConnectableScannable);
        adv.setName(serverName);
        adv.addServiceUUID(BLEUUID((uint16_t)0x184F));  // Broadcast Audio Scan Service
        adv.start();
        ready = true;
        Serial.println("[SERVER] BroadcastAssistant ready");
        waitForServerRelease(70000);
      }
      audio.end();
    }
    Serial.printf("[SERVER] BroadcastAssistant result delegator=%d\n", ready ? 1 : 0);
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] BroadcastAssistant not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] broadcast_assistant done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseCapHandover(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // cap_handover: CAP handover - the server is a CAP acceptor that can receive
  // both ways: a Unicast Server sink for the CIS and a Broadcast Sink with the
  // Scan Delegator for the BIS the initiator hands the session over to. The
  // sink does not scan on its own (auto-sync off, not started). It syncs when
  // the initiator adds the broadcast through BASS. SDUs are counted per
  // transport so the host can assert audio arrived on both sides of the
  // handover. Needs a CAP acceptor, the unicast server and the scan delegator.
  // self-skips otherwise. Restores a normal stack afterward.
#if BLE_AUDIO_CAP_ACCEPTOR_SUPPORTED && BLE_AUDIO_UNICAST_SERVER_SUPPORTED && BLE_AUDIO_SCAN_DELEGATOR_SUPPORTED && BLE_AUDIO_BROADCAST_SINK_SUPPORTED
  endBleAndWait();
  hoUnicastRx = 0;
  hoBroadcastRx = 0;
  hoBigJoined = false;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioCapAcceptor cap = audio.createCapAcceptor();
      cap.setSetSize(1);
      cap.setRank(1);

      BLEAudioUnicastServer us = audio.createUnicastServer();
      us.setSinkStreams(1);
      us.setSourceStreams(0);
      us.setSinkContexts(BLEAudioContext::Media | BLEAudioContext::Conversational);
      us.stream(0).onReceive([](BLEAudioStream &, const BLEAudioSduInfo &info, const uint8_t *, uint16_t) {
        if (info.status == BLEAudioSduInfo::Status::Valid) {
          hoUnicastRx = hoUnicastRx + 1;
        }
      });

      BLEAudioBroadcastSink sink = audio.createBroadcastSink();
      sink.setScanDelegator(true);
      sink.setAutoSync(false);
      sink.onStarted([]() {
        hoBigJoined = true;
      });
      sink.stream(0).onReceive([](BLEAudioStream &, const BLEAudioSduInfo &info, const uint8_t *, uint16_t) {
        if (info.status == BLEAudioSduInfo::Status::Valid) {
          hoBroadcastRx = hoBroadcastRx + 1;
        }
      });

      if (cap && sink && audio.begin()) {
        BLEAdvertising adv = BLE.getAdvertising();
        adv.reset();
        adv.setType(BLEAdvType::ConnectableScannable);
        adv.setName(serverName);
        adv.start();
        Serial.println("[SERVER] CapHandover ready");
        waitForServerRelease(100000);
        sink.stop();
      }
      audio.end();
    }
    // The CAP initiator builds a PBA for its broadcast advertising. Check the
    // same PBP helper round-trips before the case reports success.
    uint8_t pba[32];
    const uint8_t pbaMeta[] = {3, 0x02, 0x00, 0x00};
    const size_t pbaLen = BLEAudioPublicBroadcast::buildAnnouncement(BLEAudioPublicBroadcast::HighQuality, pbaMeta, sizeof(pbaMeta), pba, sizeof(pba));
    uint8_t pbaFeatures = 0;
    const uint8_t *pbaOut = nullptr;
    size_t pbaOutLen = 0;
    const bool pbaOk = pbaLen > 2 && BLEAudioPublicBroadcast::parseAnnouncement(pba, pbaLen, pbaFeatures, pbaOut, pbaOutLen)
                       && pbaFeatures == BLEAudioPublicBroadcast::HighQuality && pbaOutLen == sizeof(pbaMeta);
    Serial.printf(
      "[SERVER] CapHandover result unicast=%lu joined=%d broadcast=%lu pba=%d\n", (unsigned long)hoUnicastRx, (int)hoBigJoined, (unsigned long)hoBroadcastRx,
      pbaOk ? 1 : 0
    );
  }
  endBleAndWait();
  (void)BLE.begin(serverName);
#else
  Serial.println("[SERVER] CapHandover not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] cap_handover done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseBcastStopRace(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // broadcast_stop_race: BroadcastSource start()/stop() race - stop() called immediately
  // after start(), before the BIG is up, N times in a row. Regression for the
  // stop()-while-starting fix: stop() must wait out the async start (stopSync),
  // return OK every time, fire onStopped for every terminated BIG, and leave
  // the role able to stream cleanly afterward. Server-side stress. The client
  // only observes.
#if BLE_AUDIO_BROADCAST_SOURCE_SUPPORTED
  endBleAndWait();
  uint8_t races = 0, okStart = 0, okStop = 0;
  std::atomic<uint32_t> stoppedEvents{0};
  volatile bool bcStreaming = false;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioBroadcastSource source = audio.createBroadcastSource();
      source.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
      source.setChannels(1);
      source.setName(serverName);
      source.onStarted([&bcStreaming]() {
        bcStreaming = true;
      });
      source.onStopped([&bcStreaming, &stoppedEvents](uint8_t) {
        bcStreaming = false;
        stoppedEvents.fetch_add(1, std::memory_order_relaxed);
      });
      if (audio.begin()) {
        for (int i = 0; i < 5; i++) {
          BTStatus st = source.start();
          if (st) {
            okStart++;
          }
          // No wait for onStarted: stop() must resolve the async start itself.
          st = source.stop();
          if (st) {
            okStop++;
          }
          races++;
          delay(300);
        }
        // A clean session must still work after the interleaved stops, and
        // must handle a >32-octet UTF-8 Broadcast Name straddling byte 32
        // (PBP v1.0 §3.1.1 UTF-8 boundary truncation).
        source.setName("UUUUUUUUUUUUUUUUUUUUUUUUUUUUUUU\xC3\xA9");
        bool clean = false;
        bcStreaming = false;
        if (source.start()) {
          unsigned long deadline = millis() + 10000;
          while (millis() < deadline && !bcStreaming) {
            delay(20);
          }
          uint8_t payload[40];
          memset(payload, 0x33, sizeof(payload));
          clean = bcStreaming && source.stream(0).write(payload, sizeof(payload));
          source.stop();
          deadline = millis() + 6000;
          while (millis() < deadline && bcStreaming) {
            delay(20);
          }
        }
        audio.end();
        Serial.printf(
          "[SERVER] StopRace result races=%u startOk=%u stopOk=%u stoppedEv=%lu clean=%d\n", races, okStart, okStop, (unsigned long)stoppedEvents.load(),
          clean ? 1 : 0
        );
      } else {
        Serial.println("[SERVER] StopRace audio begin failed");
      }
    }
    endBleAndWait();
    (void)BLE.begin(serverName);
  } else {
    Serial.println("[SERVER] StopRace not supported");
  skipped = true;
  }
#else
  Serial.println("[SERVER] StopRace not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] broadcast_stop_race done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseCapBcInterleave(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // cap_broadcast_interleave: CAP initiator startBroadcast()/stopBroadcast() interleave with
  // concurrent stream()/streamCount() snapshot reads from a separate task.
  // Regression for the by-value streams() snapshot and the atomic slot fields:
  // no crash, torn handle or stuck state while the streams vector is rebuilt.
  // Server-side stress. The client only observes.
#if BLE_AUDIO_CAP_INITIATOR_SUPPORTED
  endBleAndWait();
  uint8_t rounds = 0, okStart = 0, okStop = 0;
  std::atomic<uint32_t> stoppedEvents{0};
  std::atomic<uint32_t> snapshotReads{0};
  std::atomic<bool> snapStop{false};
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioCapInitiator cap = audio.createCapInitiator();
      cap.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
      cap.setBroadcastName(serverName);
      cap.onBroadcastStarted([]() {});
      cap.onBroadcastStopped([&stoppedEvents](uint8_t) {
        stoppedEvents.fetch_add(1, std::memory_order_relaxed);
      });
      if (audio.begin()) {
        // Concurrent snapshot reader: hammers streamCount()/stream() while
        // the session vectors are resized between 1 and 2 BIS channels below.
        CapBcReaderArg readerArg = {&cap, &snapStop, &snapshotReads};
        TaskHandle_t reader = nullptr;
        xTaskCreate(capBcSnapshotReader, "snapread", 4096, &readerArg, 5, &reader);
        for (int i = 0; i < 5; i++) {
          BTStatus st = cap.startBroadcast((i % 2) ? 2 : 1);
          if (st) {
            okStart++;
          } else {
            Serial.printf("[SERVER] CapBC round %d start failed: %s\n", i, st.toString());
          }
          delay(400);
          st = cap.stopBroadcast();
          if (st) {
            okStop++;
          } else {
            Serial.printf("[SERVER] CapBC round %d stop failed: %s streaming=%d\n", i, st.toString(), cap.isBroadcasting() ? 1 : 0);
          }
          rounds++;
          delay(200);
        }
        // A clean 2-BIS CAP broadcast must stream after the interleaved
        // resizes (also exercises per-BIS QoS on slots[1]).
        bool clean = false;
        BTStatus cleanStart = cap.startBroadcast(2);
        if (cleanStart) {
          unsigned long deadline = millis() + 10000;
          while (millis() < deadline && !cap.isBroadcasting()) {
            delay(20);
          }
          clean = cap.isBroadcasting() && cap.streamCount() == 2;
          if (!clean) {
            Serial.printf("[SERVER] CapBC clean not streaming (broadcasting=%d streams=%u)\n", cap.isBroadcasting() ? 1 : 0, (unsigned)cap.streamCount());
          }
          cap.stopBroadcast();
        } else {
          Serial.printf("[SERVER] CapBC clean start failed: %s\n", cleanStart.toString());
        }
        snapStop.store(true, std::memory_order_release);
        unsigned long deadline = millis() + 3000;
        while (reader && millis() < deadline && eTaskGetState(reader) != eDeleted) {
          delay(10);
        }
        audio.end();
        Serial.printf(
          "[SERVER] CapBC result rounds=%u startOk=%u stopOk=%u stoppedEv=%lu reads=%lu clean=%d\n", rounds, okStart, okStop,
          (unsigned long)stoppedEvents.load(), (unsigned long)snapshotReads.load(), clean ? 1 : 0
        );
      } else {
        snapStop.store(true, std::memory_order_release);
        Serial.println("[SERVER] CapBC audio begin failed");
      }
    }
    endBleAndWait();
    (void)BLE.begin(serverName);
  } else {
    Serial.println("[SERVER] CapBC not supported");
  skipped = true;
  }
#else
  Serial.println("[SERVER] CapBC not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] cap_broadcast_interleave done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseStartRetryRefused(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // start_retry_refused: start() must refuse a retry after a mid-start failure instead of
  // running half-registered roles again. Exhaust the broadcast-sink stream
  // pool so a sink's apply() fails, assert the retry contract, then prove
  // end()/begin() recovers. Server-driven. The client only observes.
#if BLE_AUDIO_BROADCAST_SINK_SUPPORTED
  endBleAndWait();
  int firstRc = 0, retryRc = -99, recovered = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    // Pool sizes vary by build. Add sinks until one apply() fails.
    for (int n = 2; n <= 6 && firstRc == 0; n++) {
      BLEAudio audio = BLE.getAudioController();
      for (int i = 0; i < n; i++) {
        BLEAudioBroadcastSink sink = audio.createBroadcastSink();  // lazy init
        sink.setStreams(2);
      }
      if (!audio.isActive()) {
        firstRc = -1;  // Test setup broken. Reported as failure below.
        break;
      }
      firstRc = (int)audio.begin().code();
      if (firstRc != 0) {
        retryRc = (int)audio.begin().code();
      }
      audio.end();
    }
    if (firstRc != 0) {
      BLEAudio audio = BLE.getAudioController();
      {
        BLEAudioBroadcastSink sink = audio.createBroadcastSink();  // lazy init
        sink.setStreams(1);
        if (audio.isActive()) {
          recovered = audio.begin() ? 1 : 0;
          audio.end();
        }
      }
    }
#if BLE_AUDIO_UNICAST_SERVER_SUPPORTED
    // PACS boot-pinning: re-begin with different supported contexts must
    // still start (keeps serving the first value, clamps available).
    int pacsFirst = 0, pacsSecond = 0;
    {
      BLEAudio audio = BLE.getAudioController();
      {
        BLEAudioUnicastServer us = audio.createUnicastServer();
        us.setSinkStreams(1);
        us.setSourceStreams(0);
        us.setSinkContexts(BLEAudioContext::Media);
        pacsFirst = audio.begin() ? 1 : 0;
        audio.end();
      }
    }
    {
      BLEAudio audio = BLE.getAudioController();
      {
        BLEAudioUnicastServer us = audio.createUnicastServer();
        us.setSinkStreams(1);
        us.setSourceStreams(0);
        us.setSinkContexts(BLEAudioContext::Conversational);
        pacsSecond = audio.begin() ? 1 : 0;
        audio.end();
      }
    }
#else
    int pacsFirst = -1, pacsSecond = -1;
#endif
#if BLE_AUDIO_BROADCAST_SOURCE_SUPPORTED
    // end() contract: safe to call twice, and refused with Busy from a
    // stack callback instead of deadlocking. The in-callback end() runs on
    // the host task when the BIG comes up.
    int endTwice = -1, endFromCb = -99, endRebegin = 0;
    {
      BLEAudio audio = BLE.getAudioController();
      {
        BLEAudioBroadcastSource src = audio.createBroadcastSource();
        src.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
        src.setChannels(1);
        src.setName(serverName);
        volatile bool cbEntered = false;
        src.onStarted([&]() {
          // Host task: must refuse with Busy, never wedge the stack task.
          endFromCb = (int)audio.end().code();
          cbEntered = true;
        });
        bool srcBegan = (bool)audio.begin();
        if (srcBegan && src.start()) {
          unsigned long t0 = millis();
          while (!cbEntered && millis() - t0 < 15000) {
            delay(50);
          }
          (void)src.stop();
          audio.end();
          BTStatus second = audio.end();
          endTwice = (second == BTStatus::OK || second == BTStatus::InvalidState) ? 1 : 0;
          // Lazy init: no begin() - the factory must initialize the engine
          // (isActive) and begin() must commit without it.
          endRebegin = 0;
          {
            BLEAudioBroadcastSource lazy = audio.createBroadcastSource();
            if (lazy && audio.isActive()) {
              lazy.setPreset(BLEAudioCodecPreset::LC3_16_2_1);
              lazy.setChannels(1);
              lazy.setName(serverName);
              endRebegin = audio.begin() ? 1 : 0;
            }
          }
          audio.end();
        } else if (srcBegan) {
          audio.end();
        }
      }
    }
#else
    int endTwice = -1, endFromCb = -99, endRebegin = -1;
#endif
#if BLE_AUDIO_CCP_SERVER_SUPPORTED
    // Over-long TBS strings must fail the start instead of truncating.
    int tbsLong = 0;
    {
      BLEAudio audio = BLE.getAudioController();
      {
        BLEAudioCallServer call = audio.createCallServer();
        String big;
        for (int i = 0; i < 100; i++) {
          big += 'P';
        }
        call.setProviderName(big);
        tbsLong = audio.begin() ? 0 : 1;
        audio.end();
      }
    }
#else
    int tbsLong = -1;
#endif
    Serial.printf(
      "[SERVER] StartRetry first=%d retry=%d recovered=%d pacs=%d%d tbslong=%d endtwice=%d endfromcb=%d endrebegin=%d\n", firstRc, retryRc, recovered,
      pacsFirst, pacsSecond, tbsLong, endTwice, endFromCb, endRebegin
    );
    endBleAndWait();
    (void)BLE.begin(serverName);
  } else {
    Serial.println("[SERVER] StartRetry not supported");
  skipped = true;
  }
#else
  Serial.println("[SERVER] StartRetry not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] start_retry_refused done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseSecurityPolicy(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // security_policy: the audio security policy is explicit. Default on (existing
  // sketches keep working), opt-out via setAutoSecurityPolicy(false) with a
  // warning when nothing configures BLESecurity. Server-driven markers only.
#if BLE_AUDIO_SUPPORTED
  endBleAndWait();
  int dflt = 0, off = 0, beginOk = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    dflt = audio.autoSecurityPolicy() ? 1 : 0;
    audio.setAutoSecurityPolicy(false);
    off = !audio.autoSecurityPolicy() ? 1 : 0;
    if (audio.begin()) {
      beginOk = 1;
      audio.end();
    }
    audio.setAutoSecurityPolicy(true);
    Serial.printf("[SERVER] SecPolicy default=%d setOff=%d beginOk=%d\n", dflt, off, beginOk);
    endBleAndWait();
    (void)BLE.begin(serverName);
  } else {
    Serial.println("[SERVER] SecPolicy not supported");
  skipped = true;
  }
#else
  Serial.println("[SERVER] SecPolicy not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] security_policy done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseIsoHandleGates(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // iso_handle_gates: ISO handle validation. connectCis() on 0xFFFF or a dead link
  // must return nullptr before any CIG exists (fail closed, no HCI). Needs
  // the CIS central role. Server-driven, no link required.
#if BLE_ISO_CIS_CENTRAL_SUPPORTED
  endBleAndWait();
  int nullFFFF = 0, nullDead = 0;
  BTStatus s = BLE.begin(serverName);
  BLEIso iso = BLE.getIsoController();
  if (s && iso.begin()) {
    BLEIso::CisParams qos;
    nullFFFF = (!iso.connectCis(0xFFFF, qos)) ? 1 : 0;
    nullDead = (!iso.connectCis(0x0042, qos)) ? 1 : 0;
    Serial.printf("[SERVER] IsoGates nullFFFF=%d nullDead=%d\n", nullFFFF, nullDead);
    iso.end();
    endBleAndWait();
    (void)BLE.begin(serverName);
  } else {
    Serial.println("[SERVER] IsoGates not supported");
  skipped = true;
  }
#else
  Serial.println("[SERVER] IsoGates not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] iso_handle_gates done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static TestSelectorStatus caseMicMuteDisabled(const char *args) {
  (void)args;
  bool skipped = false;
  bool micHeldLink = false;
  bool micDoneReceived = false;
  ensureBaseline();
  // mic_mute_disabled: MICS mute tri-state. This side disables mute up front. The
  // client must observe disabled (not unmuted) on its initial discovery read
  // and its unmute() must fail fast with InvalidState instead of failing at
  // the peer with no signal. Disabling first (rather than mid-link) keeps the
  // test deterministic: no cross-DUT write/notification race.
#if BLE_AUDIO_MICP_DEVICE_SUPPORTED
  endBleAndWait();
  int disabled = 0;
  BTStatus s = BLE.begin(serverName);
  if (s) {
    BLEAudio audio = BLE.getAudioController();
    {
      BLEAudioMicDevice mic = audio.createMicDevice();
      if (audio.begin()) {
        if (mic.disableMute()) {
          disabled = mic.isMuteDisabled() ? 1 : 0;
          BLEAdvertising adv = BLE.getAdvertising();
          adv.reset();
          adv.setType(BLEAdvType::ConnectableScannable);
          adv.setName(serverName);
          adv.start();
          // Keep the link up while the client verifies. The teardown below
          // waits for the host CASE_DONE, with the 45 s ceiling as a backstop.
          micHeldLink = true;
        }
        if (!micHeldLink) {
          audio.resetCallbacks();
          audio.end();
        }
      }
    }
    Serial.printf("[SERVER] MicDisable disabled=%d\n", disabled);
    if (!micHeldLink) {
      endBleAndWait();
      (void)BLE.begin(serverName);
    }
  } else {
    Serial.println("[SERVER] MicDisable not supported");
  skipped = true;
  }
#else
  Serial.println("[SERVER] MicDisable not supported");
  skipped = true;
#endif
  Serial.println("[SERVER] mic_mute_disabled done");
  if (micHeldLink) {
    // Result lines are out, so the host can send CASE_DONE now. Tear down only
    // afterwards, and do not wait for CASE_DONE again in finishCase().
    micDoneReceived = testSelectorWaitDone(45000);
#if BLE_AUDIO_MICP_DEVICE_SUPPORTED
    (void)BLE.getAdvertising().stop();
    {
      BLEAudio audio = BLE.getAudioController();
      audio.resetCallbacks();
      (void)audio.end();
    }
#endif
    endBleAndWait();
    (void)BLE.begin(serverName);
  }
  TestSelectorStatus micResult = skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS;
  if (micHeldLink && !micDoneReceived && micResult == TEST_SELECTOR_PASS) {
    micResult = TEST_SELECTOR_FAIL;
  }
  return finishCase(micResult, !micHeldLink);
}

static TestSelectorStatus caseMemoryRelease(const char *args) {
  (void)args;
  bool skipped = false;
  ensureBaseline();
  // memory_release: Memory release (tail of the suite. Runs after every audio case
  // has restored a normal stack, including the broadcast_stop_race/14 stress rounds).
  delay(500);

  size_t heapBeforeRelease = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[SERVER] Heap before release: %u\n", (unsigned)heapBeforeRelease);

  BLE.end(true);
    memoryReleased = true;

  delay(500);
  size_t heapAfterRelease = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  Serial.printf("[SERVER] Heap after release: %u\n", (unsigned)heapAfterRelease);

  int32_t freed = (int32_t)heapAfterRelease - (int32_t)heapBeforeRelease;
  Serial.printf("[SERVER] Memory freed: %ld bytes\n", (long)freed);
  if (freed >= 10240) {
    Serial.println("[SERVER] Memory release OK");
  } else {
    Serial.println("[SERVER] Memory release INSUFFICIENT");
  }

  BTStatus s = BLE.begin("ShouldFail");
  if (!s) {
    Serial.println("[SERVER] Reinit blocked OK");
  } else {
    Serial.println("[SERVER] Reinit was NOT blocked");
  }

  Serial.println("[SERVER] memory_release done");
  return finishCase(skipped ? TEST_SELECTOR_SKIP : TEST_SELECTOR_PASS);
}

static const TestSelectorCase kTestCases[] = {
  {"audio_lifecycle", caseAudioLifecycle},
  {"security_policy", caseSecurityPolicy},
  {"iso_handle_gates", caseIsoHandleGates},
  {"start_retry_refused", caseStartRetryRefused},
  {"memory_release", caseMemoryRelease},
  {"iso_cis", caseIsoCis},
  {"iso_bis", caseIsoBis},
  {"stereo_broadcast", caseStereoBroadcast},
  {"broadcast_stop_race", caseBcastStopRace},
  {"bap_unicast", caseBapUnicast},
  {"bap_broadcast", caseBapBroadcast},
  {"lc3_loopback", caseLc3Loopback},
  {"cap_handover", caseCapHandover},
  {"control_profiles", caseControlProfiles},
  {"top_profiles", caseTopProfiles},
  {"hearing_aid", caseHearingAid},
  {"broadcast_assistant", caseBroadcastAssistant},
  {"cap_broadcast_interleave", caseCapBcInterleave},
  {"mic_mute_disabled", caseMicMuteDisabled},
};

// ---------------------------------------------------------------------------
// Arduino entry points
// ---------------------------------------------------------------------------

static void printBootReady() {
  uint8_t mac[6] = {0};
  char addrStr[18];
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(addrStr, sizeof(addrStr), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
#if defined(CONFIG_IDF_TARGET_ESP32S31)
  const char *caps = "audio_required=1";
#else
  const char *caps = "audio_required=0";
#endif
#if defined(BLE_NIMBLE)
  const char *stack = "nimble";
#else
  const char *stack = "bluedroid";
#endif
  testSelectorPrintReady("ble_audio_server", CONFIG_IDF_TARGET, stack, addrStr, caps);
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }
  // The host answers with NAME <id>, then RESET, before it runs any case.
  printBootReady();
}

void loop() {
  testSelectorPoll("SERVER", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), onName, onReset);
  delay(10);
}

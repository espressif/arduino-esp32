/*
 * LE Audio Unicast Receiver with USB microphone output
 *
 * The RECEIVER side of a unicast link: accepts one stream from a phone/PC (or
 * UnicastUSBTransmitter) and forwards the decoded audio to the PC over
 * USB, where this board shows up as a USB microphone. No I2S hardware needed.
 *
 * Pair with: a phone/PC with LE Audio, or UnicastUSBTransmitter.
 * Hardware: any LE Audio-capable board with native USB (e.g. ESP32-H4, ESP32-S31).
 * Wiring: connect the board's native USB port (not the UART bridge) to the PC
 * and open the "USB Audio" microphone in a recorder (or set it to "listen").
 */

#include <Arduino.h>
#include <BLE.h>
#include <BLEAudio.h>
#include <atomic>
#include "USB.h"
#include "USBAudioCard.h"

SET_LOOP_TASK_STACK_SIZE(4096);

// --- Tweakables -----------------------------------------------------------
static const char *DEVICE_NAME = "LE Audio USB Rx";

// Match the nominal BLE and USB rates. The card handles small clock differences.
static constexpr uint32_t kUsbRateHz = 24000;
static constexpr size_t kUsbSamplesPerFrame = kUsbRateHz / 1000;
static constexpr uint8_t kMaxUsbGain = 255;

// --- LE Audio roles -------------------------------------------------------
BLEAudio audio;
BLEAudioCapAcceptor capAcceptor;
BLEAudioUnicastServer unicastServer;
BLEAudioVolumeRenderer volumeRenderer;
BLEAudioPlayer player;

// The USB microphone and the LC3 stream both use 16-bit mono PCM.
USBAudioCard uac(kUsbRateHz, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
// Select the descriptor before USB starts, including when CDC starts at boot.
static const bool usbMicSynchronous = uac.enableSynchronousMic();

// Set on the Bluetooth task when the client configures our sink stream.
static volatile bool sinkReady = false;

static std::atomic<uint8_t> usbGain{kMaxUsbGain};  // 0 when muted
static int16_t usbScratch[kUsbSamplesPerFrame];

// Queue decoded mono PCM for USB IN without waiting for the host.
void onPlayerPcm(const int16_t *pcm, size_t sampleCount) {
  if (pcm == nullptr || sampleCount == 0) {
    return;
  }

  const uint8_t gain = usbGain.load(std::memory_order_relaxed);
  if (gain == kMaxUsbGain) {
    uac.write(pcm, sampleCount * sizeof(*pcm));
    return;
  }
  while (sampleCount > 0) {
    const size_t samples = min(sampleCount, kUsbSamplesPerFrame);
    for (size_t i = 0; i < samples; i++) {
      usbScratch[i] = (int32_t(pcm[i]) * gain) / kMaxUsbGain;
    }
    const uint16_t bytes = samples * sizeof(*pcm);
    if (uac.write(usbScratch, bytes) != bytes) {
      return;  // The host is idle or the queue is full. Don't stall the decoder.
    }
    pcm += samples;
    sampleCount -= samples;
  }
}

void halt(const char *what, const char *reason) {
  Serial.printf("%s failed: %s\n", what, reason);
  while (true) {
    delay(1000);
  }
}

void halt(const char *what, BTStatus st) {
  halt(what, st.toString());
}

// Runs on the Bluetooth task: just remember the stream is ready.
void onSinkConfigured(BLEAudioStream &stream) {
  // codecConfig() = the LC3 codec the client picked for this stream.
  BLEAudioCodecConfig codec = stream.codecConfig();
  Serial.printf("Sender configured %lu Hz, %u ch\n", (unsigned long)codec.samplingRateHz, codec.channels());
  sinkReady = true;
}

static void usbEventCallback(void *, esp_event_base_t, int32_t, void *eventData) {
  const auto &event = static_cast<const arduino_usb_audio_card_event_data_t *>(eventData)->interface_enable;
  if (event.interface == UAC_INTERFACE_MIC) {
    Serial.printf("USB mic %s\n", event.enable ? "opened by PC" : "closed");
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== LE Audio Unicast USB Receiver ===");

  if (!usbMicSynchronous) {
    halt("enableSynchronousMic", "Use native USB (OTG) and build with the example's build_opt.h");
  }

  // 1. Bring up the Bluetooth host.

  // BLE.begin() powers up the controller + host and sets the GAP device name.
  BTStatus st = BLE.begin(DEVICE_NAME);
  if (!st) {
    halt("BLE.begin", st);
  }

  // 2. Create the roles (engine starts lazily on the first create*()).

  // getAudioController() returns the handle to the shared LE Audio engine.
  audio = BLE.getAudioController();
  if (!audio) {
    halt("getAudioController", BTStatus::InvalidState);
  }

  // onLinkReady() fires on the Bluetooth task once a peer link is encrypted and usable.
  audio.onLinkReady([](uint16_t conn) {
    Serial.printf("Sender connected (link %u)\n", conn);
  });

  // onDisconnected() fires when the link drops (or a connect() attempt fails).
  audio.onDisconnected([](uint16_t conn) {
    Serial.printf("Sender disconnected (link %u)\n", conn);
  });

  // One standalone bridge is a coordinated set of one.
  // createCapAcceptor() publishes CAS (+ included CSIS): the CAP identity of this device.
  capAcceptor = audio.createCapAcceptor();
  if (!capAcceptor) {
    halt("createCapAcceptor", BTStatus::InvalidState);
  }

  // setSetSize()/setRank() publish our coordinated-set identity: a set of 1, we are rank 1.
  if (!capAcceptor.setSetSize(1)) {
    halt("setSetSize", BTStatus::InvalidState);
  }
  if (!capAcceptor.setRank(1)) {
    halt("setRank", BTStatus::InvalidState);
  }

  // One mono sink stream at 24 kHz so PCM always matches the USB format.
  // createUnicastServer() publishes PACS + ASCS: it accepts streams a client configures.
  unicastServer = audio.createUnicastServer();
  if (!unicastServer) {
    halt("createUnicastServer", BTStatus::InvalidState);
  }

  // configureMediaSink() helper: 1 sink ASE, media + conversational contexts.
  st = unicastServer.configureMediaSink();
  if (!st) {
    halt("configureMediaSink", st);
  }

  st = unicastServer.setMaxChannelsPerStream(1);
  if (!st) {
    halt("setMaxChannelsPerStream", st);
  }
  st = unicastServer.setSinkLocation(BLEAudioLocation::Mono);
  if (!st) {
    halt("setSinkLocation", st);
  }
  st = unicastServer.setSupportedPresets(BLEAudioCodecPreset::LC3_24_1_1 | BLEAudioCodecPreset::LC3_24_2_1);
  if (!st) {
    halt("setSupportedPresets", st);
  }

  // stream(0) is our only ASE. onConfigured() fires when the client picks a codec for it.
  unicastServer.stream(0).onConfigured(onSinkConfigured);

  // onStarted() fires when the CIS starts streaming. connHandle() is the ACL link it runs on.
  unicastServer.stream(0).onStarted([](BLEAudioStream &s) {
    Serial.printf("Playing (link %u)\n", s.connHandle());
  });

  // onStopped() fires when streaming ends. Reason is the HCI/ASCS code.
  unicastServer.stream(0).onStopped([](BLEAudioStream &, uint8_t reason) {
    Serial.printf("Stopped (reason 0x%02X)\n", reason);
  });

  // Let the sender change our volume. Applied as software gain in onPlayerPcm().
  // createVolumeRenderer() publishes VCS: the volume service the peer drives.
  volumeRenderer = audio.createVolumeRenderer();
  if (!volumeRenderer) {
    halt("createVolumeRenderer", BTStatus::InvalidState);
  }

  // Unity default: a sender that never touches volume leaves the USB gain at 1.0.
  st = volumeRenderer.setInitialVolume(kMaxUsbGain);
  if (!st) {
    halt("setInitialVolume", st);
  }

  // onStateChanged() fires on every volume/mute change, local or from the peer.
  volumeRenderer.onStateChanged([](uint8_t volume, bool muted) {
    usbGain.store(muted ? 0 : volume, std::memory_order_relaxed);
    Serial.printf("Volume %u%s\n", volume, muted ? " (muted)" : "");
  });

  // 3. Publish all roles into one GATT table (starts no audio by itself).

  // audio.begin() commits the staged roles and freezes the GATT table for this session.
  st = audio.begin();
  if (!st) {
    halt("audio.begin", st);
  }

  // 4. Send decoded PCM to USB instead of I2S: no I2S hardware needed.

  // setPCMSink() delivers decoded frames to our callback instead of I2S pins (before begin()).
  st = player.setPCMSink(onPlayerPcm);
  if (!st) {
    halt("setPCMSink", st);
  }

  // player.begin() with no pins is only valid after setPCMSink(). The LC3 task is still stopped.
  st = player.begin();
  if (!st) {
    halt("player.begin", st);
  }

  uac.onEvent(ARDUINO_USB_AUDIO_CARD_INTERFACE_ENABLE_EVENT, usbEventCallback);
  if (!uac.begin()) {
    halt("uac.begin", "USB audio initialization error");
  }

  if (!USB.begin()) {
    halt("USB.begin", "Could not start the USB device");
  }

  // 5. Advertise so a sender can find and connect to us.

  // getAdvertising() returns the handle to the legacy advertising instance.
  BLEAdvertising adv = BLE.getAdvertising();

  // ConnectableScannable = peers may connect to us and read scan-response data.
  adv.setType(BLEAdvType::ConnectableScannable);

  // setName() puts DEVICE_NAME in the advertising payload.
  adv.setName(DEVICE_NAME);

  // setAppearance() publishes the Assigned Number: a generic audio sink (USB mic, no speaker).
  adv.setAppearance(BLE_APPEARANCE_GENERIC_AUDIO_SINK);
  st = adv.start();
  if (!st) {
    halt("advertising", st);
  }

  Serial.printf("Ready. Connect to \"%s\", then open the USB microphone on the PC.\n", DEVICE_NAME);
}

void loop() {
  // The sink stream was configured on the Bluetooth task: bind it to the
  // player here. Direction reminder: Rx = we receive audio on this stream.
  if (sinkReady) {
    sinkReady = false;
    player.stopPlayback();  // no-op unless a previous stream was attached
    // attach() binds the Rx stream: the player will decode whatever the client sends on it.
    BTStatus st = player.attach(unicastServer.stream(BLEAudioStream::Direction::Rx));
    if (st) {
      // startPlayback() spawns the LC3 decode task. Playback follows the stream's start/stop.
      st = player.startPlayback();
    }
    if (!st) {
      Serial.printf("player: %s\n", st.toString());
    }
  }
  delay(100);
}

/*
 * OTA Validation Test (unsigned workflow)
 *
 * Covers: HTTPUpdate (download, verify success/failure, MD5 check),
 *         Update API (begin, write, end, abort, error handling),
 *         ArduinoOTA (begin/end, hostname, espota upload IPv4/IPv6, with/without auth,
 *         onPrepare-before-onStart ordering, prepare skipped on AUTH failure).
 *
 * The sketch uses the shared test_selector.h dispatcher. Each pytest test runs
 * one named case from kTestCases[], and a case runs one or more Unity tests.
 * Offline cases run without any network configuration. Online cases read six
 * config lines after BEGIN: SSID=, PASS=, URL=, URL6=, HOST_IPV6= and
 * HOST_IPV6_SOCK=. The pytest harness serves firmware binaries over HTTP and
 * drives espota.py when the DUT prints ARDUINO_OTA_BEGIN.
 *
 * Note: signed_ota/ (separate test) covers RSA-PSS and ECDSA-DER
 * signature verification. This suite covers the unsigned path only.
 *
 * Runner: wifi_router or wifi_high_traffic
 */

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <Update.h>
#include <ArduinoOTA.h>
#include <unity.h>

#define TEST_SELECTOR_LINE_BUF_SIZE 256
#include "../common/test_selector.h"

#define HOST_CMD_TIMEOUT_MS 30000
#define CASE_DONE_TIMEOUT_MS 30000

#define WIFI_TIMEOUT_MS        15000
#define IPV6_WAIT_MS           10000
#define ARDUINO_OTA_PORT       3232
#define ARDUINO_OTA_TIMEOUT_MS 120000

static String wifi_ssid;
static String wifi_pass;
static String server_url;
// Host IPv6 capability from pytest: NONE | MAPPED | FULL
static String host_ipv6_mode;
static String server_host_v6;  // bare IPv6 host when mode is FULL
static uint16_t server_port_v6 = 0;
// False when URL6 was empty, so the IPv6 HTTP download is skipped instead of using a placeholder port.
static bool server_url6_present = false;

static bool hostSupportsMappedIPv6() {
  return host_ipv6_mode == "MAPPED" || host_ipv6_mode == "FULL";
}

static bool hostSupportsGlobalIPv6() {
  return host_ipv6_mode == "FULL" && server_host_v6.length() > 0 && server_port_v6 != 0;
}

static volatile bool s_ota_done = false;
static volatile bool s_ota_ok = false;
static volatile int s_ota_error = -1;
static volatile bool s_ota_prepare_seen = false;
static volatile bool s_ota_start_seen = false;
static volatile bool s_ota_prepare_before_start = false;

void setUp(void) {}
void tearDown(void) {
  httpUpdate.setMD5sum("");
  httpUpdate.setSHA256sum("");
  httpUpdate.setSHA512sum("");
  httpUpdate.setMD5sumUrl("");
  httpUpdate.setSHA256sumUrl("");
  httpUpdate.setSHA512sumUrl("");
  httpUpdate.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  httpUpdate.setAuthorization("", "");
  httpUpdate.setAuthorization("");
  if (Update.isRunning()) {
    Update.abort();
  }
}

static bool connectWiFi() {
  if (WiFi.STA.status() == WL_CONNECTED) {
    return true;
  }
  if (!WiFi.STA.begin()) {
    return false;
  }
  if (!WiFi.STA.connect(wifi_ssid.c_str(), wifi_pass.c_str())) {
    return false;
  }
  unsigned long start = millis();
  while (WiFi.STA.status() != WL_CONNECTED && millis() - start < WIFI_TIMEOUT_MS) {
    delay(100);
  }
  return WiFi.STA.status() == WL_CONNECTED;
}

#if CONFIG_LWIP_IPV6
static bool ensureIPv6Enabled() {
  if (!WiFi.enableIPv6()) {
    return false;
  }
  // Link-local is created immediately; global needs RA, wait briefly.
  unsigned long start = millis();
  while (!WiFi.STA.hasGlobalIPv6() && (millis() - start) < IPV6_WAIT_MS) {
    delay(100);
  }
  return true;
}

static bool hasGlobalIPv6() {
  return WiFi.STA.hasGlobalIPv6();
}
#endif

static void resetArduinoOtaFlags() {
  s_ota_done = false;
  s_ota_ok = false;
  s_ota_error = -1;
  s_ota_prepare_seen = false;
  s_ota_start_seen = false;
  s_ota_prepare_before_start = false;
}

static void configureArduinoOtaCallbacks() {
  ArduinoOTA.onPrepare([]() {
    Serial.println("ArduinoOTA prepare");
    s_ota_prepare_seen = true;
    if (!s_ota_start_seen) {
      s_ota_prepare_before_start = true;
    }
  });
  ArduinoOTA.onStart([]() {
    Serial.println("ArduinoOTA starting");
    s_ota_start_seen = true;
  });
  ArduinoOTA.onEnd([]() {
    Serial.println("ArduinoOTA finished");
    s_ota_ok = true;
    s_ota_done = true;
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("ArduinoOTA error %u\n", (unsigned)error);
    s_ota_error = (int)error;
    s_ota_ok = false;
    s_ota_done = true;
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    if (total == 0) {
      return;
    }
    static unsigned last_pct = 0xFFFF;
    unsigned pct = progress * 100 / total;
    if (pct != last_pct && (pct % 25 == 0 || pct == 100)) {
      Serial.printf("ArduinoOTA progress %u%%\n", pct);
      last_pct = pct;
    }
  });
}

static bool arduinoOtaPrepareOrderOk() {
  if (!s_ota_prepare_seen) {
    Serial.println("ArduinoOTA onPrepare was not called");
    return false;
  }
  if (!s_ota_start_seen || !s_ota_prepare_before_start) {
    Serial.println("ArduinoOTA onPrepare did not run before onStart");
    return false;
  }
  return true;
}

static bool runArduinoOtaUpload(const char *auth, const IPAddress &listen_ip) {
  resetArduinoOtaFlags();

  ArduinoOTA.setPort(ARDUINO_OTA_PORT);
  ArduinoOTA.setHostname("ota-validation");
  ArduinoOTA.setMdnsEnabled(false);
  ArduinoOTA.setRebootOnSuccess(false);
  if (auth && auth[0] != '\0') {
    ArduinoOTA.setPassword(auth);
  }
  configureArduinoOtaCallbacks();
  ArduinoOTA.begin();

  // Pytest watches for this line and runs tools/espota.py.
  // IPv6 addresses may contain ':', fields are space-separated.
  Serial.printf("ARDUINO_OTA_BEGIN %s %u %s\n", listen_ip.toString().c_str(), ARDUINO_OTA_PORT, (auth && auth[0]) ? auth : "NONE");

  unsigned long start = millis();
  while (!s_ota_done && (millis() - start) < ARDUINO_OTA_TIMEOUT_MS) {
    ArduinoOTA.handle();
    delay(1);
  }

  ArduinoOTA.end();

  if (!s_ota_done) {
    Serial.println("ArduinoOTA timed out waiting for upload");
    return false;
  }
  if (!s_ota_ok) {
    Serial.printf("ArduinoOTA failed with error %d\n", s_ota_error);
    return false;
  }
  return arduinoOtaPrepareOrderOk();
}

// ==================== Update API Tests ====================

void test_update_begin_abort(void) {
  TEST_ASSERT_TRUE(Update.begin(0x100000));
  Update.abort();
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_update_error_no_begin(void) {
  Update.abort();
  uint8_t buf[4] = {0};
  size_t written = Update.write(buf, sizeof(buf));
  TEST_ASSERT_EQUAL(0, written);
}

void test_update_md5_check(void) {
  TEST_ASSERT_TRUE(Update.begin(1024));
  Update.setMD5("d41d8cd98f00b204e9800998ecf8427e");
  Update.abort();
}

void test_update_sha256_format(void) {
  TEST_ASSERT_TRUE(Update.begin(1024));
  TEST_ASSERT_FALSE(Update.setSHA256("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b85z"));
  TEST_ASSERT_TRUE(Update.setSHA256("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  Update.abort();
}

// Local (network-independent) round trip for the write -> end -> digest-compare path.
// Uses U_SPIFFS so the payload does not need to be a valid/bootable ESP app image.
void test_update_sha256_roundtrip(void) {
  static const uint8_t data[64] = {0xE9, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
                                   0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F,
                                   0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F,
                                   0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F};
  // sha256sum/md5sum of the 64 bytes above, precomputed offline.
  const char *correctSha256 = "ac4a16884561961261469a1a0d7dd650eb0beb0e7dd9ade9d85d0af56bcdb061";
  const char *wrongSha256 = "0000000000000000000000000000000000000000000000000000000000000000";
  const char *correctMd5 = "89f3ce2a19779ce37dc6b27f3f57eb18";

  // Correct digest: full write+end succeeds and exposes the right hash.
  TEST_ASSERT_TRUE(Update.begin(sizeof(data), U_SPIFFS));
  TEST_ASSERT_TRUE(Update.setSHA256(correctSha256));
  TEST_ASSERT_EQUAL(sizeof(data), Update.write((uint8_t *)data, sizeof(data)));
  TEST_ASSERT_TRUE(Update.end());
  TEST_ASSERT_TRUE(String(correctSha256).equalsIgnoreCase(Update.sha256String()));

  // Wrong digest: end() fails, error code set, no digest exposed.
  TEST_ASSERT_TRUE(Update.begin(sizeof(data), U_SPIFFS));
  Update.setSHA256(wrongSha256);
  Update.write((uint8_t *)data, sizeof(data));
  TEST_ASSERT_FALSE(Update.end());
  TEST_ASSERT_EQUAL(UPDATE_ERROR_SHA256, Update.getError());
  TEST_ASSERT_TRUE(Update.sha256String().isEmpty());

  // MD5 + SHA-256 together: both verified independently.
  TEST_ASSERT_TRUE(Update.begin(sizeof(data), U_SPIFFS));
  TEST_ASSERT_TRUE(Update.setMD5(correctMd5));
  TEST_ASSERT_TRUE(Update.setSHA256(correctSha256));
  TEST_ASSERT_EQUAL(sizeof(data), Update.write((uint8_t *)data, sizeof(data)));
  TEST_ASSERT_TRUE(Update.end());
  TEST_ASSERT_TRUE(String(correctMd5).equalsIgnoreCase(Update.md5String()));
  TEST_ASSERT_TRUE(String(correctSha256).equalsIgnoreCase(Update.sha256String()));
}

void test_update_sha512_format(void) {
  TEST_ASSERT_TRUE(Update.begin(1024));
  TEST_ASSERT_FALSE(
    Update.setSHA512("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3z")
  );
  TEST_ASSERT_TRUE(
    Update.setSHA512("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e")
  );
  Update.abort();
}

void test_update_sha512_roundtrip(void) {
  static const uint8_t data[64] = {0xE9, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
                                   0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F,
                                   0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F,
                                   0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F};
  // sha512sum/sha256sum/md5sum of the 64 bytes above, precomputed offline.
  const char *correctSha512 =
    "8e07336f5f9e9fdef71ecca9624b26f47918fe27078b541479e0c94cb8610137f2f30a5e80a2ea5c1890e60f2854f4217f964eebe270cc94881c2d2688c05250";
  const char *wrongSha512 = "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000";
  const char *correctSha256 = "ac4a16884561961261469a1a0d7dd650eb0beb0e7dd9ade9d85d0af56bcdb061";
  const char *correctMd5 = "89f3ce2a19779ce37dc6b27f3f57eb18";

  TEST_ASSERT_TRUE(Update.begin(sizeof(data), U_SPIFFS));
  TEST_ASSERT_TRUE(Update.setSHA512(correctSha512));
  TEST_ASSERT_EQUAL(sizeof(data), Update.write((uint8_t *)data, sizeof(data)));
  TEST_ASSERT_TRUE(Update.end());
  TEST_ASSERT_TRUE(String(correctSha512).equalsIgnoreCase(Update.sha512String()));

  TEST_ASSERT_TRUE(Update.begin(sizeof(data), U_SPIFFS));
  Update.setSHA512(wrongSha512);
  Update.write((uint8_t *)data, sizeof(data));
  TEST_ASSERT_FALSE(Update.end());
  TEST_ASSERT_EQUAL(UPDATE_ERROR_SHA512, Update.getError());
  TEST_ASSERT_TRUE(Update.sha512String().isEmpty());

  // MD5 + SHA-256 + SHA-512 together: all verified independently.
  TEST_ASSERT_TRUE(Update.begin(sizeof(data), U_SPIFFS));
  TEST_ASSERT_TRUE(Update.setMD5(correctMd5));
  TEST_ASSERT_TRUE(Update.setSHA256(correctSha256));
  TEST_ASSERT_TRUE(Update.setSHA512(correctSha512));
  TEST_ASSERT_EQUAL(sizeof(data), Update.write((uint8_t *)data, sizeof(data)));
  TEST_ASSERT_TRUE(Update.end());
  TEST_ASSERT_TRUE(String(correctMd5).equalsIgnoreCase(Update.md5String()));
  TEST_ASSERT_TRUE(String(correctSha256).equalsIgnoreCase(Update.sha256String()));
  TEST_ASSERT_TRUE(String(correctSha512).equalsIgnoreCase(Update.sha512String()));
}

// ==================== ArduinoOTA Tests ====================

void test_arduino_ota_begin_end(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  ArduinoOTA.setPort(ARDUINO_OTA_PORT);
  ArduinoOTA.setHostname("ota-validation");
  ArduinoOTA.setMdnsEnabled(false);
  ArduinoOTA.setRebootOnSuccess(false);
  ArduinoOTA.begin();

  TEST_ASSERT_EQUAL_STRING("ota-validation", ArduinoOTA.getHostname().c_str());

  ArduinoOTA.end();
}

void test_arduino_ota_upload_no_auth(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload(nullptr, WiFi.localIP()), "ArduinoOTA upload without auth failed");
}

void test_arduino_ota_upload_with_auth(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload("test-ota", WiFi.localIP()), "ArduinoOTA upload with auth failed");
}

void test_arduino_ota_upload_ipv6(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  if (!hostSupportsGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("Host has no global IPv6");
  }
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }
  if (!hasGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("No global IPv6 address (router RA unavailable)");
  }

  IPAddress v6 = WiFi.globalIPv6();
  Serial.printf("Using global IPv6: %s\n", v6.toString().c_str());
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload(nullptr, v6), "ArduinoOTA IPv6 upload failed");
#endif
}

// Dual-stack bind (::) must still accept IPv4 invites after IPv6 is enabled on STA.
void test_arduino_ota_ipv4_with_ipv6_enabled(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload(nullptr, WiFi.localIP()), "IPv4 ArduinoOTA failed while IPv6 was enabled");
#endif
}

// After a successful IPv6 session, a fresh begin() must still accept IPv4 invites.
void test_arduino_ota_ipv4_after_ipv6(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  if (!hostSupportsGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("Host has no global IPv6");
  }
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }
  if (!hasGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("No global IPv6 address (router RA unavailable)");
  }

  IPAddress v6 = WiFi.globalIPv6();
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload(nullptr, v6), "IPv6 upload (setup for v4-after-v6) failed");
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload(nullptr, WiFi.localIP()), "IPv4 ArduinoOTA failed after a prior IPv6 upload");
#endif
}

void test_arduino_ota_ipv6_with_auth(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  if (!hostSupportsGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("Host has no global IPv6");
  }
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }
  if (!hasGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("No global IPv6 address (router RA unavailable)");
  }

  IPAddress v6 = WiFi.globalIPv6();
  TEST_ASSERT_TRUE_MESSAGE(runArduinoOtaUpload("test-ota-v6", v6), "ArduinoOTA IPv6 upload with auth failed");
#endif
}

// Host uses IPv4-mapped IPv6 literals (::ffff:a.b.c.d) while the DUT listens dual-stack.
void test_arduino_ota_ipv4_mapped(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  if (!hostSupportsMappedIPv6()) {
    TEST_IGNORE_MESSAGE("Host has no IPv6 socket support for mapped addresses");
  }
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }

  resetArduinoOtaFlags();
  ArduinoOTA.setPort(ARDUINO_OTA_PORT);
  ArduinoOTA.setHostname("ota-validation");
  ArduinoOTA.setMdnsEnabled(false);
  ArduinoOTA.setRebootOnSuccess(false);
  configureArduinoOtaCallbacks();
  ArduinoOTA.begin();

  // Pytest maps both DUT and host IPv4 into ::ffff: form for espota.
  Serial.printf("ARDUINO_OTA_BEGIN_MAPPED %s %u NONE\n", WiFi.localIP().toString().c_str(), ARDUINO_OTA_PORT);

  unsigned long start = millis();
  while (!s_ota_done && (millis() - start) < ARDUINO_OTA_TIMEOUT_MS) {
    ArduinoOTA.handle();
    delay(1);
  }
  ArduinoOTA.end();

  TEST_ASSERT_TRUE_MESSAGE(s_ota_done, "ArduinoOTA IPv4-mapped upload timed out");
  TEST_ASSERT_TRUE_MESSAGE(s_ota_ok, "ArduinoOTA IPv4-mapped upload failed");
  TEST_ASSERT_TRUE_MESSAGE(arduinoOtaPrepareOrderOk(), "ArduinoOTA IPv4-mapped onPrepare order failed");
#endif
}

void test_arduino_ota_prepare_not_called_on_auth_fail(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  resetArduinoOtaFlags();
  ArduinoOTA.setPort(ARDUINO_OTA_PORT);
  ArduinoOTA.setHostname("ota-validation");
  ArduinoOTA.setMdnsEnabled(false);
  ArduinoOTA.setRebootOnSuccess(false);
  ArduinoOTA.setPassword("test-ota");
  configureArduinoOtaCallbacks();
  ArduinoOTA.begin();

  // Pytest sends a wrong password so authentication must fail before onPrepare.
  Serial.printf("ARDUINO_OTA_BEGIN_BADAUTH %s %u test-ota\n", WiFi.localIP().toString().c_str(), ARDUINO_OTA_PORT);

  unsigned long start = millis();
  while (!s_ota_done && (millis() - start) < ARDUINO_OTA_TIMEOUT_MS) {
    ArduinoOTA.handle();
    delay(1);
  }

  // Keep the UDP listener up so espota can finish its SHA256-then-MD5 retry
  // before we stop the service. Otherwise pytest blocks on a 120s timeout.
  unsigned long drain = millis();
  while ((millis() - drain) < 5000) {
    ArduinoOTA.handle();
    delay(1);
  }
  ArduinoOTA.end();

  TEST_ASSERT_TRUE_MESSAGE(s_ota_done, "ArduinoOTA wrong-auth timed out");
  TEST_ASSERT_EQUAL_MESSAGE(OTA_AUTH_ERROR, s_ota_error, "Expected OTA_AUTH_ERROR");
  TEST_ASSERT_FALSE_MESSAGE(s_ota_prepare_seen, "onPrepare must not run before authentication succeeds");
  TEST_ASSERT_FALSE_MESSAGE(s_ota_start_seen, "onStart must not run before authentication succeeds");
}

// ==================== HTTPUpdate Tests ====================

void test_httpupdate_invalid_url(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  HTTPUpdateResult ret = httpUpdate.update(client, "http://192.0.2.1:9999/nonexistent.bin");
  TEST_ASSERT_NOT_EQUAL(HTTP_UPDATE_OK, ret);
}

void test_httpupdate_invalid_url_ipv6(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }

  // RFC 3986 bracketed IPv6 URL (documentation address, must not succeed).
  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  HTTPUpdateResult ret = httpUpdate.update(client, "http://[2001:db8::1]:9999/nonexistent.bin");
  TEST_ASSERT_NOT_EQUAL(HTTP_UPDATE_OK, ret);
#endif
}

void test_httpupdate_invalid_checksums_abort(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  String url = server_url + "/ota.ino.bin";

  httpUpdate.setMD5sum("invalid");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, url));
  TEST_ASSERT_FALSE(Update.isRunning());
  httpUpdate.setMD5sum("");

  httpUpdate.setSHA256sum("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b85z");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, url));
  TEST_ASSERT_FALSE(Update.isRunning());
  httpUpdate.setSHA256sum("");

  httpUpdate.setSHA512sum("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3z");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, url));
  TEST_ASSERT_FALSE(Update.isRunning());
  httpUpdate.setSHA512sum("");
}

void test_httpupdate_wrong_sha256_has_no_digest(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sum("0000000000000000000000000000000000000000000000000000000000000000");
  String url = server_url + "/ota.ino.bin";
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, url));
  TEST_ASSERT_FALSE(Update.isRunning());
  TEST_ASSERT_TRUE(Update.sha256String().isEmpty());
  httpUpdate.setSHA256sum("");
}

void test_httpupdate_wrong_sha512_has_no_digest(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sum("00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
  String url = server_url + "/ota.ino.bin";
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, url));
  TEST_ASSERT_FALSE(Update.isRunning());
  TEST_ASSERT_TRUE(Update.sha512String().isEmpty());
  httpUpdate.setSHA512sum("");
}

void test_httpupdate_sidecar_missing(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/missing.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_SHA256, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_sidecar_md5_missing(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setMD5sumUrl(server_url + "/missing.md5");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_MD5, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_sidecar_invalid(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/bad.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_SHA256, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_sidecar_wrong_sha256(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/wrong.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(UPDATE_ERROR_SHA256, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
  TEST_ASSERT_TRUE(Update.sha256String().isEmpty());
}

void test_httpupdate_sidecar_sha512_missing(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sumUrl(server_url + "/missing.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_SHA512, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_sidecar_sha512_invalid(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sumUrl(server_url + "/bad.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_SHA512, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_sidecar_wrong_sha512(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sumUrl(server_url + "/wrong.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(UPDATE_ERROR_SHA512, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
  TEST_ASSERT_TRUE(Update.sha512String().isEmpty());
}

void test_httpupdate_sidecar_wrong_md5(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setMD5sumUrl(server_url + "/wrong.md5");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(UPDATE_ERROR_MD5, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_header_overrides_sidecar(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  // ota.ino.bin sends a correct x-SHA256 header; wrong sidecar must be ignored.
  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/wrong.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/ota.ino.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_header_overrides_sidecar_sha512(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  // ota.ino.bin sends a correct x-SHA512 header; wrong sidecar must be ignored.
  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sumUrl(server_url + "/wrong.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/ota.ino.bin"));
  TEST_ASSERT_EQUAL(128, Update.sha512String().length());
}

void test_httpupdate_setter_overrides_sidecar(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  // Fetch the correct digest via sidecar first, then reuse it as an explicit setter
  // while pointing the URL at a wrong sidecar, setter must win.
  httpUpdate.setSHA256sumUrl(server_url + "/ota.ino.bin.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  String correct = Update.sha256String();
  TEST_ASSERT_EQUAL(64, correct.length());

  httpUpdate.setSHA256sum(correct);
  httpUpdate.setSHA256sumUrl(server_url + "/wrong.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_TRUE(correct.equalsIgnoreCase(Update.sha256String()));
}

void test_httpupdate_setter_overrides_sidecar_sha512(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sumUrl(server_url + "/ota.ino.bin.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  String correct = Update.sha512String();
  TEST_ASSERT_EQUAL(128, correct.length());

  httpUpdate.setSHA512sum(correct);
  httpUpdate.setSHA512sumUrl(server_url + "/wrong.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_TRUE(correct.equalsIgnoreCase(Update.sha512String()));
}

void test_httpupdate_sidecar_sha256(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/ota.ino.bin.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_sha512(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA512sumUrl(server_url + "/ota.ino.bin.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(128, Update.sha512String().length());
}

void test_httpupdate_sidecar_slow_fragmented(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/slow.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_unknown_length(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/unknown-length.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_chunked(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/chunked.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_large_body(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/large.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_scan_boundary(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/boundary.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_body_timeout(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  HTTPUpdate fastUpdate(200);
  fastUpdate.rebootOnUpdate(false);
  fastUpdate.setSHA256sumUrl(server_url + "/stalled.sha256");
  NetworkClient client;
  uint32_t startedAt = millis();
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, fastUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_SHA256, fastUpdate.getLastError());
  TEST_ASSERT_LESS_THAN_UINT32(1000, millis() - startedAt);
}

void test_httpupdate_sidecar_httpclient_overload(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  HTTPClient http;
  TEST_ASSERT_TRUE(http.begin(client, server_url + "/firmware-noheader.bin"));
  // Leave a firmware response open. Sidecar fetching must close this socket
  // instead of reusing it for a potentially different origin.
  TEST_ASSERT_EQUAL(HTTP_CODE_OK, http.GET());
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/ota.ino.bin.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(http));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_httpclient_compatible_overload(void) {
#ifndef HTTPCLIENT_1_1_COMPATIBLE
  TEST_IGNORE_MESSAGE("HTTPClient compatibility API is disabled");
#else
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  HTTPClient http;
  TEST_ASSERT_TRUE(http.begin(server_url + "/firmware-noheader.bin"));
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/ota.ino.bin.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(http));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
#endif
}

void test_httpupdate_sidecar_copy_is_independent(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  HTTPUpdate source;
  source.setSHA256sumUrl(server_url + "/ota.ino.bin.sha256");
  HTTPUpdate copied = source;
  HTTPUpdate assigned;
  assigned = copied;
  source.setSHA256sumUrl("");
  copied.setSHA256sumUrl("");
  assigned.rebootOnUpdate(false);
  NetworkClient client;
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, assigned.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_does_not_receive_firmware_credentials(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  int callbackCalls = 0;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setAuthorization("firmware-user", "firmware-password");
  httpUpdate.setSHA256sumUrl(server_url + "/no-firmware-credentials.sha256");
  HTTPUpdateRequestCB requestCB = [&callbackCalls](HTTPClient *http) {
    callbackCalls++;
    http->addHeader("X-Firmware-Only", "true");
  };
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin", "", requestCB));
  TEST_ASSERT_EQUAL(1, callbackCalls);
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_md5(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setMD5sumUrl(server_url + "/ota.ino.bin.md5");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(32, Update.md5String().length());
}

void test_httpupdate_both_sidecars(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setMD5sumUrl(server_url + "/ota.ino.bin.md5");
  httpUpdate.setSHA256sumUrl(server_url + "/ota.ino.bin.sha256");
  httpUpdate.setSHA512sumUrl(server_url + "/ota.ino.bin.sha512");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(32, Update.md5String().length());
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
  TEST_ASSERT_EQUAL(128, Update.sha512String().length());
}

void test_httpupdate_sidecar_uppercase(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/upper.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_redirect(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.setSHA256sumUrl(server_url + "/redirect-sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_OK, httpUpdate.update(client, server_url + "/firmware-noheader.bin"));
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
}

void test_httpupdate_sidecar_redirect_limit(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  HTTPClient http;
  TEST_ASSERT_TRUE(http.begin(client, server_url + "/firmware-noheader.bin"));
  http.setRedirectLimit(0);
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.setSHA256sumUrl(server_url + "/redirect-sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_FAILED, httpUpdate.update(http));
  TEST_ASSERT_EQUAL(HTTP_UE_SERVER_FAULTY_SHA256, httpUpdate.getLastError());
  TEST_ASSERT_FALSE(Update.isRunning());
}

void test_httpupdate_sidecar_failure_does_not_mask_not_modified(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setSHA256sumUrl(server_url + "/missing.sha256");
  TEST_ASSERT_EQUAL(HTTP_UPDATE_NO_UPDATES, httpUpdate.update(client, server_url + "/not-modified.bin", "1.0.0"));
}

void test_httpupdate_download(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE_MESSAGE(server_url.length() > 0, "No server URL provided");

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  String url = server_url + "/ota.ino.bin";
  HTTPUpdateResult ret = httpUpdate.update(client, url);

  TEST_ASSERT_EQUAL_MESSAGE(HTTP_UPDATE_OK, ret, "HTTPUpdate could not connect to server or download failed");
  TEST_ASSERT_EQUAL(64, Update.sha256String().length());
  TEST_ASSERT_EQUAL(128, Update.sha512String().length());
}

void test_httpupdate_download_ipv6(void) {
#if !CONFIG_LWIP_IPV6
  TEST_IGNORE_MESSAGE("IPv6 not enabled in this build");
#else
  if (!hostSupportsGlobalIPv6() || !server_url6_present) {
    TEST_IGNORE_MESSAGE("Host has no global IPv6 HTTP server");
  }
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  if (!ensureIPv6Enabled()) {
    TEST_IGNORE_MESSAGE("Failed to enable IPv6 on DUT");
  }
  if (!hasGlobalIPv6()) {
    TEST_IGNORE_MESSAGE("No global IPv6 address (router RA unavailable)");
  }

  NetworkClient client;
  httpUpdate.rebootOnUpdate(false);
  String url = "http://[" + server_host_v6 + "]:" + String(server_port_v6) + "/ota.ino.bin";
  HTTPUpdateResult ret = httpUpdate.update(client, url);
  TEST_ASSERT_TRUE_MESSAGE(ret == HTTP_UPDATE_OK || ret == HTTP_UPDATE_NO_UPDATES, "HTTPUpdate IPv6 download failed");
#endif
}


// ==================== Selector cases ====================

#define CONFIG_VALUE_SIZE TEST_SELECTOR_LINE_BUF_SIZE

typedef void (*UnityTestFn)(void);

struct UnityCase {
  UnityTestFn fn;
  const char *name;
  int line;
};

static const UnityCase kUpdateBeginAbort[] = {{test_update_begin_abort, "test_update_begin_abort", __LINE__}};
static const UnityCase kUpdateErrorNoBegin[] = {{test_update_error_no_begin, "test_update_error_no_begin", __LINE__}};
static const UnityCase kUpdateMd5Check[] = {{test_update_md5_check, "test_update_md5_check", __LINE__}};
static const UnityCase kUpdateSha256Format[] = {{test_update_sha256_format, "test_update_sha256_format", __LINE__}};
static const UnityCase kUpdateSha256Roundtrip[] = {{test_update_sha256_roundtrip, "test_update_sha256_roundtrip", __LINE__}};
static const UnityCase kUpdateSha512Format[] = {{test_update_sha512_format, "test_update_sha512_format", __LINE__}};
static const UnityCase kUpdateSha512Roundtrip[] = {{test_update_sha512_roundtrip, "test_update_sha512_roundtrip", __LINE__}};

static const UnityCase kArduinoOtaBeginEnd[] = {{test_arduino_ota_begin_end, "test_arduino_ota_begin_end", __LINE__}};
static const UnityCase kArduinoOtaUploadNoAuth[] = {{test_arduino_ota_upload_no_auth, "test_arduino_ota_upload_no_auth", __LINE__}};
static const UnityCase kArduinoOtaIpv4WithIpv6[] = {{test_arduino_ota_ipv4_with_ipv6_enabled, "test_arduino_ota_ipv4_with_ipv6_enabled", __LINE__}};
static const UnityCase kArduinoOtaUploadIpv6[] = {{test_arduino_ota_upload_ipv6, "test_arduino_ota_upload_ipv6", __LINE__}};
static const UnityCase kArduinoOtaIpv4AfterIpv6[] = {{test_arduino_ota_ipv4_after_ipv6, "test_arduino_ota_ipv4_after_ipv6", __LINE__}};
static const UnityCase kArduinoOtaIpv4Mapped[] = {{test_arduino_ota_ipv4_mapped, "test_arduino_ota_ipv4_mapped", __LINE__}};
static const UnityCase kArduinoOtaPrepareAuthFail[] = {{test_arduino_ota_prepare_not_called_on_auth_fail, "test_arduino_ota_prepare_not_called_on_auth_fail", __LINE__}};
static const UnityCase kArduinoOtaIpv6WithAuth[] = {{test_arduino_ota_ipv6_with_auth, "test_arduino_ota_ipv6_with_auth", __LINE__}};
static const UnityCase kArduinoOtaUploadWithAuth[] = {{test_arduino_ota_upload_with_auth, "test_arduino_ota_upload_with_auth", __LINE__}};

static const UnityCase kHttpInvalidUrl[] = {{test_httpupdate_invalid_url, "test_httpupdate_invalid_url", __LINE__}};
static const UnityCase kHttpInvalidUrlIpv6[] = {{test_httpupdate_invalid_url_ipv6, "test_httpupdate_invalid_url_ipv6", __LINE__}};
static const UnityCase kHttpChecksumErrors[] = {
  {test_httpupdate_invalid_checksums_abort, "test_httpupdate_invalid_checksums_abort", __LINE__},
  {test_httpupdate_wrong_sha256_has_no_digest, "test_httpupdate_wrong_sha256_has_no_digest", __LINE__},
  {test_httpupdate_wrong_sha512_has_no_digest, "test_httpupdate_wrong_sha512_has_no_digest", __LINE__},
};
static const UnityCase kHttpSidecarSha256Errors[] = {
  {test_httpupdate_sidecar_missing, "test_httpupdate_sidecar_missing", __LINE__},
  {test_httpupdate_sidecar_invalid, "test_httpupdate_sidecar_invalid", __LINE__},
  {test_httpupdate_sidecar_wrong_sha256, "test_httpupdate_sidecar_wrong_sha256", __LINE__},
};
static const UnityCase kHttpSidecarSha512Errors[] = {
  {test_httpupdate_sidecar_sha512_missing, "test_httpupdate_sidecar_sha512_missing", __LINE__},
  {test_httpupdate_sidecar_sha512_invalid, "test_httpupdate_sidecar_sha512_invalid", __LINE__},
  {test_httpupdate_sidecar_wrong_sha512, "test_httpupdate_sidecar_wrong_sha512", __LINE__},
};
static const UnityCase kHttpSidecarMd5Errors[] = {
  {test_httpupdate_sidecar_md5_missing, "test_httpupdate_sidecar_md5_missing", __LINE__},
  {test_httpupdate_sidecar_wrong_md5, "test_httpupdate_sidecar_wrong_md5", __LINE__},
};
static const UnityCase kHttpPrecedenceOverrides[] = {
  {test_httpupdate_header_overrides_sidecar, "test_httpupdate_header_overrides_sidecar", __LINE__},
  {test_httpupdate_header_overrides_sidecar_sha512, "test_httpupdate_header_overrides_sidecar_sha512", __LINE__},
  {test_httpupdate_setter_overrides_sidecar, "test_httpupdate_setter_overrides_sidecar", __LINE__},
  {test_httpupdate_setter_overrides_sidecar_sha512, "test_httpupdate_setter_overrides_sidecar_sha512", __LINE__},
};
static const UnityCase kHttpSidecarHappyPaths[] = {
  {test_httpupdate_sidecar_sha256, "test_httpupdate_sidecar_sha256", __LINE__},
  {test_httpupdate_sidecar_sha512, "test_httpupdate_sidecar_sha512", __LINE__},
  {test_httpupdate_sidecar_md5, "test_httpupdate_sidecar_md5", __LINE__},
  {test_httpupdate_both_sidecars, "test_httpupdate_both_sidecars", __LINE__},
  {test_httpupdate_sidecar_uppercase, "test_httpupdate_sidecar_uppercase", __LINE__},
};
static const UnityCase kHttpSidecarTransportEdges[] = {
  {test_httpupdate_sidecar_slow_fragmented, "test_httpupdate_sidecar_slow_fragmented", __LINE__},
  {test_httpupdate_sidecar_unknown_length, "test_httpupdate_sidecar_unknown_length", __LINE__},
  {test_httpupdate_sidecar_chunked, "test_httpupdate_sidecar_chunked", __LINE__},
  {test_httpupdate_sidecar_large_body, "test_httpupdate_sidecar_large_body", __LINE__},
  {test_httpupdate_sidecar_scan_boundary, "test_httpupdate_sidecar_scan_boundary", __LINE__},
  {test_httpupdate_sidecar_body_timeout, "test_httpupdate_sidecar_body_timeout", __LINE__},
};
static const UnityCase kHttpSidecarOverloads[] = {
  {test_httpupdate_sidecar_httpclient_overload, "test_httpupdate_sidecar_httpclient_overload", __LINE__},
  {test_httpupdate_sidecar_httpclient_compatible_overload, "test_httpupdate_sidecar_httpclient_compatible_overload", __LINE__},
  {test_httpupdate_sidecar_copy_is_independent, "test_httpupdate_sidecar_copy_is_independent", __LINE__},
  {test_httpupdate_sidecar_does_not_receive_firmware_credentials, "test_httpupdate_sidecar_does_not_receive_firmware_credentials", __LINE__},
};
static const UnityCase kHttpSidecarRedirects[] = {
  {test_httpupdate_sidecar_redirect, "test_httpupdate_sidecar_redirect", __LINE__},
  {test_httpupdate_sidecar_redirect_limit, "test_httpupdate_sidecar_redirect_limit", __LINE__},
  {test_httpupdate_sidecar_failure_does_not_mask_not_modified, "test_httpupdate_sidecar_failure_does_not_mask_not_modified", __LINE__},
};
static const UnityCase kHttpDownload[] = {{test_httpupdate_download, "test_httpupdate_download", __LINE__}};
static const UnityCase kHttpDownloadIpv6[] = {{test_httpupdate_download_ipv6, "test_httpupdate_download_ipv6", __LINE__}};

// Waits for the next "<prefix><value>" line. Returns false on timeout, on an
// early CASE_DONE, or when the value is empty and empty values are not allowed.
static bool waitConfig(const char *prefix, char *out, size_t outSize, bool allowEmpty) {
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  size_t plen = strlen(prefix);
  uint32_t start = millis();
  for (;;) {
    if (testSelectorReadLine(line, sizeof(line))) {
      if (strcmp(line, "CASE_DONE") == 0) {
        Serial.printf("Config aborted by CASE_DONE while waiting for %s\n", prefix);
        return false;
      }
      if (strncmp(line, prefix, plen) == 0) {
        const char *value = line + plen;
        while (testSelectorIsSpace(*value)) {
          value++;
        }
        testSelectorCopy(out, outSize, value);
        if (!allowEmpty && out[0] == '\0') {
          Serial.printf("Empty config value for %s\n", prefix);
          return false;
        }
        return true;
      }
      Serial.printf("Unexpected config line while waiting for %s\n", prefix);
      return false;
    }
    if ((uint32_t)(millis() - start) >= HOST_CMD_TIMEOUT_MS) {
      Serial.printf("Config timeout waiting for %s\n", prefix);
      return false;
    }
    delay(1);
  }
}

// Splits "http://[host]:port" into server_host_v6 and server_port_v6.
// An empty or malformed URL clears both.
static void parseUrl6(const char *url6) {
  server_host_v6 = "";
  server_port_v6 = 0;
  server_url6_present = false;
  const char *open = strchr(url6, '[');
  const char *close = (open != nullptr) ? strchr(open, ']') : nullptr;
  if (close == nullptr || close[1] != ':') {
    return;
  }
  server_host_v6 = String(open + 1).substring(0, close - open - 1);
  server_port_v6 = (uint16_t)atoi(close + 2);
  server_url6_present = server_host_v6.length() > 0 && server_port_v6 != 0;
}

// Reads the six online config lines in order and maps them to the globals the
// Unity tests use. host_ipv6_mode is FULL when HOST_IPV6 is set, MAPPED when
// only HOST_IPV6_SOCK=1 is set, otherwise NONE.
static bool readOnlineConfig() {
  char ssid[CONFIG_VALUE_SIZE];
  char pass[CONFIG_VALUE_SIZE];
  char url[CONFIG_VALUE_SIZE];
  char url6[CONFIG_VALUE_SIZE];
  char host6[CONFIG_VALUE_SIZE];
  char sock[CONFIG_VALUE_SIZE];
  if (!waitConfig("SSID=", ssid, sizeof(ssid), false) || !waitConfig("PASS=", pass, sizeof(pass), true) || !waitConfig("URL=", url, sizeof(url), true)
      || !waitConfig("URL6=", url6, sizeof(url6), true) || !waitConfig("HOST_IPV6=", host6, sizeof(host6), true)
      || !waitConfig("HOST_IPV6_SOCK=", sock, sizeof(sock), true)) {
    return false;
  }
  wifi_ssid = ssid;
  wifi_pass = pass;
  server_url = url;
  if (server_url == "NONE") {
    server_url = "";
  }
  parseUrl6(url6);
  if (host6[0] != '\0') {
    host_ipv6_mode = "FULL";
    // ArduinoOTA cases send an empty URL6 but still need hostSupportsGlobalIPv6().
    // The placeholder port only satisfies that check and marks no IPv6 HTTP server.
    if (!server_url6_present) {
      server_host_v6 = host6;
      server_port_v6 = 1;
    }
  } else if (strcmp(sock, "1") == 0) {
    host_ipv6_mode = "MAPPED";
  } else {
    host_ipv6_mode = "NONE";
  }
  Serial.println("CONFIG_OK");
  return true;
}

// Connects to wifi_ssid unless STA is already connected to the same SSID.
static bool connectConfiguredWiFi() {
  if (WiFi.STA.status() == WL_CONNECTED) {
    if (WiFi.STA.SSID() == wifi_ssid) {
      return true;
    }
    WiFi.STA.disconnect();
  }
  return connectWiFi();
}

// Runs one case group through Unity so setUp() and tearDown() run per Unity test.
static TestSelectorStatus runUnityGroup(const UnityCase *tests, size_t count) {
  UnityBegin(__FILE__);
  Unity.TestFailures = 0;
  Unity.TestIgnores = 0;
  Unity.NumberOfTests = 0;
  for (size_t i = 0; i < count; i++) {
    UnityDefaultTestRun(tests[i].fn, tests[i].name, tests[i].line);
  }
  unsigned failures = (unsigned)Unity.TestFailures;
  unsigned ignores = (unsigned)Unity.TestIgnores;
  UnityEnd();

  Serial.printf("UNITY_CASE_DONE failures=%u ignores=%u\n", failures, ignores);
  bool done = testSelectorWaitDone(CASE_DONE_TIMEOUT_MS);
  // A failure always wins over an ignore in the same group.
  if (!done || failures > 0) {
    return TEST_SELECTOR_FAIL;
  }
  if (ignores > 0) {
    return TEST_SELECTOR_SKIP;
  }
  return TEST_SELECTOR_PASS;
}

static TestSelectorStatus failBeforeTests(const char *reason) {
  if (reason != nullptr) {
    Serial.println(reason);
  }
  testSelectorWaitDone(CASE_DONE_TIMEOUT_MS);
  return TEST_SELECTOR_FAIL;
}

template <size_t N> static TestSelectorStatus runOfflineCase(const UnityCase (&tests)[N]) {
  return runUnityGroup(tests, N);
}

template <size_t N> static TestSelectorStatus runOnlineCase(const UnityCase (&tests)[N]) {
  if (!readOnlineConfig()) {
    return failBeforeTests(nullptr);
  }
  if (!connectConfiguredWiFi()) {
    return failBeforeTests("WiFi connection timeout");
  }
  Serial.println("WiFi connected");
#if CONFIG_LWIP_IPV6
  // Give SLAAC time to finish so the IPv6 tests do not race the router advertisement.
  if (host_ipv6_mode == "FULL") {
    ensureIPv6Enabled();
  }
#endif
  return runUnityGroup(tests, N);
}

// ArduinoOTA has no API to clear a password, so a password set by an earlier
// case stays until reboot. pytest-embedded resets the DUT before every test.
static TestSelectorStatus onReset() {
  if (Update.isRunning()) {
    Update.abort();
  }
  tearDown();
  httpUpdate.rebootOnUpdate(true);
  ArduinoOTA.end();
  wifi_ssid = "";
  wifi_pass = "";
  server_url = "";
  host_ipv6_mode = "NONE";
  server_host_v6 = "";
  server_port_v6 = 0;
  server_url6_present = false;
  WiFi.disconnect(false);
  WiFi.mode(WIFI_OFF);
  return TEST_SELECTOR_PASS;
}

static const TestSelectorCase kTestCases[] = {
  {"update_begin_abort", [](const char *) { return runOfflineCase(kUpdateBeginAbort); }},
  {"update_error_no_begin", [](const char *) { return runOfflineCase(kUpdateErrorNoBegin); }},
  {"update_md5_check", [](const char *) { return runOfflineCase(kUpdateMd5Check); }},
  {"update_sha256_format", [](const char *) { return runOfflineCase(kUpdateSha256Format); }},
  {"update_sha256_roundtrip", [](const char *) { return runOfflineCase(kUpdateSha256Roundtrip); }},
  {"update_sha512_format", [](const char *) { return runOfflineCase(kUpdateSha512Format); }},
  {"update_sha512_roundtrip", [](const char *) { return runOfflineCase(kUpdateSha512Roundtrip); }},
  // begin_end calls connectWiFi(), so it needs the online config.
  {"arduino_ota_begin_end", [](const char *) { return runOnlineCase(kArduinoOtaBeginEnd); }},
  {"arduino_ota_upload_no_auth", [](const char *) { return runOnlineCase(kArduinoOtaUploadNoAuth); }},
  {"arduino_ota_ipv4_with_ipv6_enabled", [](const char *) { return runOnlineCase(kArduinoOtaIpv4WithIpv6); }},
  {"arduino_ota_upload_ipv6", [](const char *) { return runOnlineCase(kArduinoOtaUploadIpv6); }},
  {"arduino_ota_ipv4_after_ipv6", [](const char *) { return runOnlineCase(kArduinoOtaIpv4AfterIpv6); }},
  {"arduino_ota_ipv4_mapped", [](const char *) { return runOnlineCase(kArduinoOtaIpv4Mapped); }},
  {"arduino_ota_prepare_not_called_on_auth_fail", [](const char *) { return runOnlineCase(kArduinoOtaPrepareAuthFail); }},
  {"arduino_ota_ipv6_with_auth", [](const char *) { return runOnlineCase(kArduinoOtaIpv6WithAuth); }},
  {"arduino_ota_upload_with_auth", [](const char *) { return runOnlineCase(kArduinoOtaUploadWithAuth); }},
  {"httpupdate_invalid_url", [](const char *) { return runOnlineCase(kHttpInvalidUrl); }},
  {"httpupdate_invalid_url_ipv6", [](const char *) { return runOnlineCase(kHttpInvalidUrlIpv6); }},
  {"httpupdate_checksum_errors", [](const char *) { return runOnlineCase(kHttpChecksumErrors); }},
  {"httpupdate_sidecar_sha256_errors", [](const char *) { return runOnlineCase(kHttpSidecarSha256Errors); }},
  {"httpupdate_sidecar_sha512_errors", [](const char *) { return runOnlineCase(kHttpSidecarSha512Errors); }},
  {"httpupdate_sidecar_md5_errors", [](const char *) { return runOnlineCase(kHttpSidecarMd5Errors); }},
  {"httpupdate_precedence_overrides", [](const char *) { return runOnlineCase(kHttpPrecedenceOverrides); }},
  {"httpupdate_sidecar_happy_paths", [](const char *) { return runOnlineCase(kHttpSidecarHappyPaths); }},
  {"httpupdate_sidecar_transport_edges", [](const char *) { return runOnlineCase(kHttpSidecarTransportEdges); }},
  {"httpupdate_sidecar_overloads_and_isolation", [](const char *) { return runOnlineCase(kHttpSidecarOverloads); }},
  {"httpupdate_sidecar_redirects_and_status", [](const char *) { return runOnlineCase(kHttpSidecarRedirects); }},
  {"httpupdate_download", [](const char *) { return runOnlineCase(kHttpDownload); }},
  {"httpupdate_download_ipv6", [](const char *) { return runOnlineCase(kHttpDownloadIpv6); }},
};

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }
  testSelectorPrintReady("ota", CONFIG_IDF_TARGET, "none", "", "");
}

void loop() {
  testSelectorPoll("DUT", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), nullptr, onReset);
}

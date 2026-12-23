/*
 * Validation harness for signed OTA (RSA-PSS / ECDSA-DER).
 *
 * All keys are generated at test runtime by the pytest harness.
 * The public key PEM for each case is received over serial, nothing is hardcoded.
 *
 * The sketch uses the shared test_selector.h dispatcher. Each pytest test runs
 * one named case from kTestCases[].
 *
 * Serial protocol (per case):
 *   Host -> RUN <case>
 *   DUT  -> "BEGIN <case>"
 *   Host -> "SSID=<ssid>"
 *   Host -> "PASS=<password>"      (may be empty)
 *   Host -> "URL=<full firmware URL>"
 *   Host -> PEM lines of the public key
 *   Host -> "KEY_END"
 *   DUT  -> "GOT_KEY len=N"
 *   DUT  -> WiFi and OTA result lines
 *   Host -> "CASE_DONE"
 *   DUT  -> "RESULT <case> PASS|FAIL"
 *
 * A case reports PASS when the OTA outcome matches what the case expects.
 * Negative cases pass only when the full image was written and Update.end()
 * failed with UPDATE_ERROR_SIGN.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Update.h>
#include <SHA2Builder.h>

#define TEST_SELECTOR_LINE_BUF_SIZE 256
#include "../common/test_selector.h"

#define MAX_PEM_SIZE        1024
#define MAX_SSID_SIZE       33
#define MAX_PASS_SIZE       65
#define MAX_URL_SIZE        256
#define HOST_CMD_TIMEOUT_MS 30000
#define WIFI_TIMEOUT_MS     30000

static UpdaterVerifyClass *prevVerifier = NULL;

// Update keeps its verifier pointer after abort() and end(), and
// installSignature(nullptr) is rejected, so a released verifier is replaced by
// this static one before it is deleted. Update never holds a dangling pointer.
class DetachedVerifier : public UpdaterVerifyClass {
public:
  bool verify(SHA2Builder *, const void *, size_t) override {
    return false;
  }
  int getHashType() const override {
    return HASH_SHA256;
  }
};
static DetachedVerifier detachedVerifier;

// Aborts any running update, detaches the previous verifier from Update, then frees it.
static void releaseVerifier() {
  Update.abort();
  if (prevVerifier != NULL) {
    Update.installSignature(&detachedVerifier);
    delete prevVerifier;
    prevVerifier = NULL;
  }
}

static TestSelectorStatus onReset() {
  releaseVerifier();
  WiFi.disconnect(false);
  return TEST_SELECTOR_PASS;
}

// Returns false on timeout, on CASE_DONE, or when the value is empty and not allowed.
static bool waitConfig(const char *prefix, char *out, size_t outSize, bool allowEmpty) {
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  size_t plen = strlen(prefix);
  uint32_t start = millis();
  for (;;) {
    if (testSelectorReadLine(line, sizeof(line))) {
      if (strcmp(line, "CASE_DONE") == 0) {
        return false;
      }
      if (strncmp(line, prefix, plen) == 0) {
        const char *value = line + plen;
        while (testSelectorIsSpace(*value)) {
          value++;
        }
        testSelectorCopy(out, outSize, value);
        return allowEmpty || out[0] != '\0';
      }
    } else {
      if ((uint32_t)(millis() - start) >= HOST_CMD_TIMEOUT_MS) {
        return false;
      }
      delay(1);
    }
  }
}

// Reads PEM lines until KEY_END. Each non-empty line is stored with a trailing
// newline, then a trailing NUL is added and counted in pemLen for the mbedTLS parser.
// Returns false on timeout, overflow, or CASE_DONE.
static bool readPemKey(uint8_t *pemBuf, size_t &pemLen) {
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  pemLen = 0;
  uint32_t start = millis();
  for (;;) {
    if (testSelectorReadLine(line, sizeof(line))) {
      if (strcmp(line, "KEY_END") == 0) {
        break;
      }
      if (strcmp(line, "CASE_DONE") == 0) {
        return false;
      }
      size_t ll = strlen(line);
      if (pemLen + ll + 1 >= MAX_PEM_SIZE) {
        Serial.println("PEM key too large");
        return false;
      }
      memcpy(pemBuf + pemLen, line, ll);
      pemLen += ll;
      pemBuf[pemLen++] = '\n';
    } else {
      if ((uint32_t)(millis() - start) >= HOST_CMD_TIMEOUT_MS) {
        return false;
      }
      delay(1);
    }
  }
  pemBuf[pemLen] = '\0';
  pemLen++;
  return true;
}

static bool connectWiFi(const char *ssid, const char *password) {
  if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == ssid) {
    return true;
  }
  WiFi.disconnect(false);
  delay(100);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  Serial.println("Connecting to WiFi...");
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
    if ((uint32_t)(millis() - start) > WIFI_TIMEOUT_MS) {
      return false;
    }
  }
  return true;
}

// Downloads the signed image and applies it. Transport, setup, and write errors
// always fail. Only the Update.end() result is judged against expectPass.
static TestSelectorStatus doOTA(bool isRSA, int hashType, bool expectPass, const char *url, uint8_t *pemKey, size_t pemKeyLen) {
  releaseVerifier();

  HTTPClient http;
  if (!http.begin(url)) {
    Serial.println("HTTP begin failed");
    return TEST_SELECTOR_FAIL;
  }
  int httpCode = http.GET();

  if (httpCode != HTTP_CODE_OK) {
    Serial.printf("HTTP GET failed: %s\n", http.errorToString(httpCode).c_str());
    http.end();
    return TEST_SELECTOR_FAIL;
  }

  int contentLength = http.getSize();
  if (contentLength <= 512) {
    Serial.println("Content too small");
    http.end();
    return TEST_SELECTOR_FAIL;
  }

  Serial.printf("Firmware size: %d bytes\n", contentLength);
  Serial.printf("Actual firmware size: %lu bytes\n", (unsigned long)(contentLength - 512));

  UpdaterVerifyClass *verifier;
  if (isRSA) {
    verifier = new UpdaterRSAVerifier(pemKey, pemKeyLen, hashType);
    Serial.println("Using RSA signature verification");
  } else {
    verifier = new UpdaterECDSAVerifier(pemKey, pemKeyLen, hashType);
    Serial.println("Using ECDSA signature verification");
  }

  TestSelectorStatus status = TEST_SELECTOR_FAIL;
  bool fullyWritten = false;

  do {
    if (!Update.installSignature(verifier)) {
      Serial.println("Failed to install signature verification");
      delete verifier;
      break;
    }
    prevVerifier = verifier;
    Serial.println("Signature verification installed");

    if (!Update.begin(contentLength)) {
      Serial.printf("Update.begin failed: %s\n", Update.errorString());
      break;
    }

    WiFiClient *stream = http.getStreamPtr();
    Serial.println("Writing firmware...");
    size_t written = 0;
    uint8_t buff[1024];
    bool writeOk = true;

    while (http.connected() && written < (size_t)contentLength) {
      size_t avail = stream->available();
      if (avail) {
        int nr = stream->readBytes(buff, min(avail, sizeof(buff)));
        if (nr > 0) {
          size_t nw = Update.write(buff, nr);
          if (nw > 0) {
            written += nw;
          } else {
            Serial.printf("Update.write failed: %s\n", Update.errorString());
            writeOk = false;
            break;
          }
        }
      }
      delay(1);
    }

    if (!writeOk) {
      break;
    }
    Serial.printf("Written: %lu bytes\n", (unsigned long)written);

    if (written != (size_t)contentLength) {
      Serial.printf("Incomplete download: %lu of %d bytes\n", (unsigned long)written, contentLength);
      break;
    }
    fullyWritten = true;

    bool ended = Update.end();
    if (ended) {
      Serial.println(isRSA ? "RSA signature verified successfully" : "ECDSA signature verified successfully");
      Serial.println("OTA update completed successfully!");
      if (expectPass) {
        status = TEST_SELECTOR_PASS;
      } else {
        Serial.println("OTA unexpectedly accepted a firmware that should be rejected");
      }
    } else {
      uint8_t err = Update.getError();
      Serial.printf("Update.end failed: %s\n", Update.errorString());
      if (err == UPDATE_ERROR_SIGN) {
        Serial.println(isRSA ? "RSA signature verification failed" : "ECDSA signature verification failed");
      }
      if (!expectPass && err == UPDATE_ERROR_SIGN) {
        status = TEST_SELECTOR_PASS;
      }
    }
  } while (false);

  if (!fullyWritten && Update.isRunning()) {
    Update.abort();
  }
  http.end();
  releaseVerifier();
  return status;
}

static TestSelectorStatus failCase(const char *reason) {
  Serial.println(reason);
  testSelectorWaitDone(HOST_CMD_TIMEOUT_MS);
  return TEST_SELECTOR_FAIL;
}

static TestSelectorStatus runSignedOtaCase(bool isRSA, int hashType, bool expectPass) {
  char ssidBuf[MAX_SSID_SIZE];
  char passBuf[MAX_PASS_SIZE];
  char urlBuf[MAX_URL_SIZE];
  uint8_t pemBuf[MAX_PEM_SIZE];
  size_t pemLen = 0;

  if (!waitConfig("SSID=", ssidBuf, sizeof(ssidBuf), false)) {
    return failCase("SSID not received");
  }
  if (!waitConfig("PASS=", passBuf, sizeof(passBuf), true)) {
    return failCase("PASS not received");
  }
  if (!waitConfig("URL=", urlBuf, sizeof(urlBuf), false)) {
    return failCase("URL not received");
  }
  if (!readPemKey(pemBuf, pemLen) || pemLen <= 1) {
    return failCase("Public key not received");
  }
  Serial.printf("GOT_KEY len=%u\n", (unsigned)pemLen);

  if (!connectWiFi(ssidBuf, passBuf)) {
    return failCase("WiFi connection timeout");
  }
  Serial.println("WiFi connected");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());

  Serial.printf("Starting OTA URL: %s\n", urlBuf);
  TestSelectorStatus status = doOTA(isRSA, hashType, expectPass, urlBuf, pemBuf, pemLen);

  if (!testSelectorWaitDone(HOST_CMD_TIMEOUT_MS)) {
    Serial.println("CASE_DONE timeout");
    status = TEST_SELECTOR_FAIL;
  }
  return status;
}

// One wrapper per case so kTestCases[] carries the case parameters without a name ladder.
static TestSelectorStatus caseRsa2048Sha256(const char *) {
  return runSignedOtaCase(true, HASH_SHA256, true);
}
static TestSelectorStatus caseRsa3072Sha256(const char *) {
  return runSignedOtaCase(true, HASH_SHA256, true);
}
static TestSelectorStatus caseRsa4096Sha256(const char *) {
  return runSignedOtaCase(true, HASH_SHA256, true);
}
static TestSelectorStatus caseRsa2048Sha384(const char *) {
  return runSignedOtaCase(true, HASH_SHA384, true);
}
static TestSelectorStatus caseRsa2048Sha512(const char *) {
  return runSignedOtaCase(true, HASH_SHA512, true);
}
static TestSelectorStatus caseEcdsa256Sha256(const char *) {
  return runSignedOtaCase(false, HASH_SHA256, true);
}
static TestSelectorStatus caseEcdsa384Sha256(const char *) {
  return runSignedOtaCase(false, HASH_SHA256, true);
}
static TestSelectorStatus caseEcdsa256Sha384(const char *) {
  return runSignedOtaCase(false, HASH_SHA384, true);
}
static TestSelectorStatus caseEcdsa256Sha512(const char *) {
  return runSignedOtaCase(false, HASH_SHA512, true);
}
static TestSelectorStatus caseEcdsa384Sha384(const char *) {
  return runSignedOtaCase(false, HASH_SHA384, true);
}
static TestSelectorStatus caseEcdsa384Sha512(const char *) {
  return runSignedOtaCase(false, HASH_SHA512, true);
}
static TestSelectorStatus caseWrongRsaKey(const char *) {
  return runSignedOtaCase(true, HASH_SHA256, false);
}
static TestSelectorStatus caseWrongEcdsaKey(const char *) {
  return runSignedOtaCase(false, HASH_SHA256, false);
}
// Hash mismatch cases verify with SHA384 while the firmware was signed with SHA256.
static TestSelectorStatus caseHashMismatchRsa(const char *) {
  return runSignedOtaCase(true, HASH_SHA384, false);
}
static TestSelectorStatus caseHashMismatchEcdsa(const char *) {
  return runSignedOtaCase(false, HASH_SHA384, false);
}
static TestSelectorStatus caseCorruptFirmware(const char *) {
  return runSignedOtaCase(true, HASH_SHA256, false);
}
// The corrupted signature case uses an ECDSA P-256 key.
static TestSelectorStatus caseCorruptSignature(const char *) {
  return runSignedOtaCase(false, HASH_SHA256, false);
}

static const TestSelectorCase kTestCases[] = {
  {"rsa2048_sha256", caseRsa2048Sha256},
  {"rsa3072_sha256", caseRsa3072Sha256},
  {"rsa4096_sha256", caseRsa4096Sha256},
  {"rsa2048_sha384", caseRsa2048Sha384},
  {"rsa2048_sha512", caseRsa2048Sha512},
  {"ecdsa256_sha256", caseEcdsa256Sha256},
  {"ecdsa384_sha256", caseEcdsa384Sha256},
  {"ecdsa256_sha384", caseEcdsa256Sha384},
  {"ecdsa256_sha512", caseEcdsa256Sha512},
  {"ecdsa384_sha384", caseEcdsa384Sha384},
  {"ecdsa384_sha512", caseEcdsa384Sha512},
  {"wrong_rsa_key", caseWrongRsaKey},
  {"wrong_ecdsa_key", caseWrongEcdsaKey},
  {"hash_mismatch_rsa", caseHashMismatchRsa},
  {"hash_mismatch_ecdsa", caseHashMismatchEcdsa},
  {"corrupt_firmware", caseCorruptFirmware},
  {"corrupt_signature", caseCorruptSignature},
};

void setup() {
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }
  testSelectorPrintReady("signed_ota", CONFIG_IDF_TARGET, "none", "", "");
}

void loop() {
  testSelectorPoll("DUT", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), nullptr, onReset);
}

/*
 * TLS / HTTP Client Validation Test
 *
 * Covers:
 *   NetworkClientSecure: TLS handshake with CA cert, reject invalid cert,
 *                        setInsecure(), send/receive over TLS, setCiphers()
 *   HTTPClient: GET (200 + body), POST (echo payload), custom headers,
 *               timeout, HTTPS via NetworkClientSecure, begin("https://")
 *               refused without a trust anchor, HTTPClient::useBuiltinCACertBundle(),
 *               HTTPClient::setInsecure()
 *
 * WiFi credentials and CA certificate PEM are received from the
 * Python test driver via serial. No keys or certs are hardcoded.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HTTPClient.h>
#include <StreamString.h>
#include <unity.h>

#define WIFI_TIMEOUT_MS   15000
#define MAX_CERT_SIZE     2048
#define TLS_CONNECT_TRIES 3
#define TLS_DATA_WAIT_MS  30000
#define HANDSHAKE_TIMEOUT 30
#define HTTP_TIMEOUT      30000

static String wifi_ssid;
static String wifi_pass;
static char ca_cert[MAX_CERT_SIZE];
static size_t ca_cert_len = 0;
void setUp(void) {}
void tearDown(void) {}

#ifdef ARDUINO_TEST_TLS13_TICKET_IO
void test_tls13_ticket_read();
void test_tls13_ticket_write();
void test_tls_empty_record_keeps_connection();
void test_tls_eof_preserves_peeked_byte();
void test_tls_reconnect_discards_peeked_byte();
#endif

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

static bool tlsConnect(NetworkClientSecure &client, const char *host, uint16_t port) {
  for (int attempt = 0; attempt < TLS_CONNECT_TRIES; attempt++) {
    if (client.connect(host, port)) {
      return true;
    }
    delay(1000);
  }
  return false;
}

/* Best-effort warmup: prime the network path to postman-echo.com so that
   subsequent test connections are more likely to succeed on first try. */
static void warmupGateway() {
  if (!connectWiFi()) {
    return;
  }
  NetworkClientSecure client;
  client.setInsecure();
  tlsConnect(client, "postman-echo.com", 443);
  client.stop();
}

// ==================== TLS Tests ====================

void test_tls_with_ca(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure client;
  client.setCACert(ca_cert);
  TEST_ASSERT_NULL(client.getProtocolVersion());
  TEST_ASSERT_NULL(client.getCipherSuite());
  uint32_t heap_before = ESP.getFreeHeap();
  bool ok = tlsConnect(client, "postman-echo.com", 443);
  bool connected = ok && client.connected();
  if (connected) {
    Serial.printf("TLS_HEAP %s before=%" PRIu32 " connected=%" PRIu32 "\n", client.getProtocolVersion(), heap_before, ESP.getFreeHeap());
  }
  client.stop();
  TEST_ASSERT_TRUE_MESSAGE(ok, "TLS connect with CA failed");
  TEST_ASSERT_TRUE(connected);
  TEST_ASSERT_NULL(client.getProtocolVersion());
  TEST_ASSERT_NULL(client.getCipherSuite());
}

void test_tls_insecure(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure client;
  client.setInsecure();
  bool ok = tlsConnect(client, "postman-echo.com", 443);
  bool connected = ok && client.connected();
  client.stop();
  TEST_ASSERT_TRUE_MESSAGE(ok, "TLS insecure connect failed");
  TEST_ASSERT_TRUE(connected);
}

void test_tls_send_receive(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure client;
  client.setCACert(ca_cert);
  bool connected = tlsConnect(client, "postman-echo.com", 443);
  if (!connected) {
    client.stop();
    TEST_FAIL_MESSAGE("TLS connect failed");
    return;
  }

  client.print("GET /get HTTP/1.1\r\nHost: postman-echo.com\r\nConnection: close\r\n\r\n");

  unsigned long start = millis();
  while (!client.available() && millis() - start < TLS_DATA_WAIT_MS) {
    delay(10);
  }
  bool has_data = client.available();

  String line;
  if (has_data) {
    line = client.readStringUntil('\n');
  }
  client.stop();

  TEST_ASSERT_TRUE_MESSAGE(has_data, "No response data received");
  TEST_ASSERT_TRUE(line.startsWith("HTTP/1.1 200"));
}

// ==================== setCiphers Tests ====================

// Include both ECDSA and RSA AES-GCM suites so dual-cert servers (e.g. postman-echo.com)
// can serve the same chain verified by the CA cert probed with default ciphers.
static const int cipher_list_standard[] = {
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
  0,
};

// 0xFFFF is a reserved/unassigned ciphersuite ID: mbedTLS accepts it in the list but never offers
// it, so this leaves the client with no ciphersuite it can actually propose during the handshake.
static const int cipher_list_unsupported[] = {0xFFFF, 0};

void test_tls_ciphers_restrict_connect(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  bool ok, connected, tls12, has_suite;
  {
    NetworkClientSecure client;
    client.setCACert(ca_cert);
    client.setCiphers(cipher_list_standard);
    ok = tlsConnect(client, "postman-echo.com", 443);
    connected = ok && client.connected();
    const char *version = client.getProtocolVersion();
    tls12 = version && strcmp(version, "TLSv1.2") == 0;
    has_suite = client.getCipherSuite() != nullptr;
  }
  TEST_ASSERT_TRUE_MESSAGE(ok, "TLS connect with restricted ciphersuite list failed");
  TEST_ASSERT_TRUE(connected);
  TEST_ASSERT_TRUE_MESSAGE(tls12, "TLS 1.2-only cipher list negotiated the wrong protocol");
  TEST_ASSERT_TRUE(has_suite);
}

void test_tls_ciphers_unsupported_fails(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure client;
  client.setCACert(ca_cert);
  client.setCiphers(cipher_list_unsupported);
  bool ok = tlsConnect(client, "postman-echo.com", 443);
  client.stop();
  TEST_ASSERT_FALSE_MESSAGE(ok, "TLS connect unexpectedly succeeded with no usable ciphersuite offered");
}

void test_tls_ciphers_reset_to_default(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure client;
  client.setCACert(ca_cert);

  client.setCiphers(cipher_list_unsupported);
  bool restricted_ok = tlsConnect(client, "postman-echo.com", 443);
  client.stop();
  TEST_ASSERT_FALSE_MESSAGE(restricted_ok, "Restricted connect unexpectedly succeeded");

  client.setCiphers(nullptr);
  bool default_ok = tlsConnect(client, "postman-echo.com", 443);
  bool connected = default_ok && client.connected();
  client.stop();
  TEST_ASSERT_TRUE_MESSAGE(default_ok, "TLS connect after resetting ciphersuites to default failed");
  TEST_ASSERT_TRUE(connected);
}

#ifdef MBEDTLS_SSL_PROTO_TLS1_3
void test_tls13_negotiation_and_http(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  // Count connects so an HTTPClient reconnect cannot hide loss of the original session.
  class TrackingClient : public NetworkClientSecure {
  public:
    using NetworkClientSecure::connect;
    int connects = 0;
    int connect(const char *host, uint16_t port, int32_t timeout) override {
      ++connects;
      return NetworkClientSecure::connect(host, port, timeout);
    }
  };
  bool begun, ok, tls13, has_suite, connected;
  int available, byte;
  int status[2] = {};
  bool has_body[2] = {};
  bool reused[2] = {};
  {
    TrackingClient client;
    client.setCACert(ca_cert);
    client.setHandshakeTimeout(HANDSHAKE_TIMEOUT);
    HTTPClient http;
    http.setReuse(true);
    http.setTimeout(HTTP_TIMEOUT);
    begun = http.begin(client, "https://postman-echo.com/get");
    ok = begun && tlsConnect(client, "postman-echo.com", 443);
    const char *version = client.getProtocolVersion();
    tls13 = version && strcmp(version, "TLSv1.3") == 0;
    has_suite = client.getCipherSuite() != nullptr;
    available = ok ? client.available() : -1;
    byte = ok ? client.read() : -1;
    connected = ok && client.connected();
    if (connected) {
      int connects = client.connects;
      for (int request = 0; request < 2; ++request) {
        status[request] = http.GET();
        has_body[request] = status[request] == 200 && http.getString().indexOf("postman-echo.com") >= 0;
        reused[request] = connects == client.connects;
      }
    }
    http.end();
  }
  TEST_ASSERT_TRUE(begun);
  TEST_ASSERT_TRUE_MESSAGE(ok, "TLS 1.3 connect failed");
  TEST_ASSERT_TRUE_MESSAGE(tls13, "Expected to negotiate TLS 1.3");
  TEST_ASSERT_TRUE(has_suite);
  TEST_ASSERT_EQUAL(0, available);
  TEST_ASSERT_EQUAL(-1, byte);  // Single-byte read() keeps its no-data sentinel.
  TEST_ASSERT_TRUE(connected);
  for (int request = 0; request < 2; ++request) {
    TEST_ASSERT_EQUAL(200, status[request]);
    TEST_ASSERT_TRUE(has_body[request]);
    TEST_ASSERT_TRUE_MESSAGE(reused[request], "HTTPClient reopened the TLS connection");
  }
}

void test_tls13_ciphers_restrict(void) {
  static const int cipher_list[] = {MBEDTLS_TLS1_3_AES_128_GCM_SHA256, MBEDTLS_TLS1_3_AES_256_GCM_SHA384, 0};
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  bool ok, tls13;
  int id;
  {
    NetworkClientSecure client;
    client.setCACert(ca_cert);
    client.setCiphers(cipher_list);
    ok = tlsConnect(client, "postman-echo.com", 443);
    const char *version = client.getProtocolVersion();
    tls13 = version && strcmp(version, "TLSv1.3") == 0;
    const char *suite = client.getCipherSuite();
    id = suite ? mbedtls_ssl_get_ciphersuite_id(suite) : 0;
  }
  TEST_ASSERT_TRUE_MESSAGE(ok, "TLS 1.3-only cipher list failed");
  TEST_ASSERT_TRUE_MESSAGE(tls13, "TLS 1.3-only cipher list negotiated the wrong protocol");
  TEST_ASSERT_TRUE(id == cipher_list[0] || id == cipher_list[1]);
}
#endif

#ifdef MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
void test_tls_peer_certificate_fingerprint(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  bool ok, has_cert, has_fingerprint;
  {
    NetworkClientSecure client;
    client.setCACert(ca_cert);
    ok = tlsConnect(client, "postman-echo.com", 443);
    has_cert = ok && client.getPeerCertificate() != nullptr;
    uint8_t fingerprint[32];
    has_fingerprint = has_cert && client.getFingerprintSHA256(fingerprint);
  }
  TEST_ASSERT_TRUE_MESSAGE(ok, "TLS connect failed");
  TEST_ASSERT_TRUE(has_cert);
  TEST_ASSERT_TRUE(has_fingerprint);
}
#endif

// ==================== HTTP Client Tests ====================

void test_http_streams_partial_body(void) {
  class FragmentedClient : public NetworkClient {
  public:
    explicit FragmentedClient(const StreamString &dest) : _dest(dest) {}
    int available() override {
      return _offset < 2;
    }
    uint8_t connected() override {
      return available();
    }
    int read(uint8_t *buf, size_t size) override {
      if (!size || !available()) {
        return 0;
      }
      if (_offset == 1) {
        forwarded_first_byte = _dest == "A";
      }
      buf[0] = 'A' + _offset++;
      return 1;
    }
    bool forwarded_first_byte = false;

  private:
    const StreamString &_dest;
    int _offset = 0;
  };
  class StreamingClient : public HTTPClient {
  public:
    using HTTPClient::writeToStreamDataBlock;
  };

  int written;
  bool forwarded_first_byte, complete_body;
  {
    StreamString dest;
    FragmentedClient source(dest);
    StreamingClient http;
    http.begin(source, "http://example.test");
    written = http.writeToStreamDataBlock(&dest, 2);
    forwarded_first_byte = source.forwarded_first_byte;
    complete_body = dest == "AB";
  }
  TEST_ASSERT_EQUAL(2, written);
  TEST_ASSERT_TRUE_MESSAGE(forwarded_first_byte, "The first fragment was not forwarded before reading the next one");
  TEST_ASSERT_TRUE(complete_body);
}

void test_http_get(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure sslClient;
  sslClient.setCACert(ca_cert);
  sslClient.setHandshakeTimeout(HANDSHAKE_TIMEOUT);

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin(sslClient, "https://postman-echo.com/get"));
  int code = http.GET();
  String body = http.getString();
  http.end();

  TEST_ASSERT_EQUAL(200, code);
  TEST_ASSERT_TRUE(body.indexOf("postman-echo.com") >= 0);
}

void test_http_post(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure sslClient;
  sslClient.setCACert(ca_cert);
  sslClient.setHandshakeTimeout(HANDSHAKE_TIMEOUT);

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin(sslClient, "https://postman-echo.com/post"));
  http.addHeader("Content-Type", "application/json");
  int code = http.POST("{\"key\":\"value\"}");
  String body = http.getString();
  http.end();

  TEST_ASSERT_EQUAL(200, code);
  TEST_ASSERT_TRUE(body.indexOf("\"key\"") >= 0);
}

void test_http_custom_header(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure sslClient;
  sslClient.setCACert(ca_cert);
  sslClient.setHandshakeTimeout(HANDSHAKE_TIMEOUT);

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin(sslClient, "https://postman-echo.com/headers"));
  http.addHeader("X-Custom-Test", "Arduino123");
  int code = http.GET();
  String body = http.getString();
  http.end();

  TEST_ASSERT_EQUAL(200, code);
  TEST_ASSERT_TRUE(body.indexOf("Arduino123") >= 0);
}

void test_https_get(void) {
  TEST_ASSERT_TRUE_MESSAGE(ca_cert_len > 0, "No CA cert received from test driver");
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkClientSecure sslClient;
  sslClient.setCACert(ca_cert);
  sslClient.setHandshakeTimeout(HANDSHAKE_TIMEOUT);

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin(sslClient, "https://postman-echo.com/get"));
  int code = http.GET();
  http.end();

  TEST_ASSERT_EQUAL(200, code);
}

void test_http_timeout(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  HTTPClient http;
  http.setConnectTimeout(2000);
  http.setTimeout(2000);
  bool ok = http.begin("http://192.0.2.1/timeout");
  if (ok) {
    int code = http.GET();
    http.end();
    TEST_ASSERT_LESS_THAN(0, code);
  } else {
    http.end();
  }
}

void test_https_begin_url_no_trust_fails(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin("https://postman-echo.com/get"));
  int code = http.GET();
  http.end();

  TEST_ASSERT_EQUAL(HTTPC_ERROR_CONNECTION_REFUSED, code);
}

void test_https_begin_url_uses_bundle(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  HTTPClient http;
  http.useBuiltinCACertBundle();
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin("https://postman-echo.com/get"));
  int code = http.GET();
  String body = http.getString();
  http.end();

  TEST_ASSERT_EQUAL(200, code);
  TEST_ASSERT_TRUE(body.indexOf("postman-echo.com") >= 0);
}

void test_https_set_insecure(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  HTTPClient http;
  http.setInsecure();
  http.setConnectTimeout(HTTP_TIMEOUT);
  http.setTimeout(HTTP_TIMEOUT);
  TEST_ASSERT_TRUE(http.begin("https://postman-echo.com/get"));
  int code = http.GET();
  http.end();

  TEST_ASSERT_EQUAL(200, code);
}

// ==================== Setup ====================

static void flushSerial() {
  while (Serial.available()) {
    Serial.read();
  }
}

static void readCredentialsAndCert() {
  Serial.println("TLS_HTTP_READY");
  flushSerial();

  Serial.println("Send SSID:");
  {
    unsigned long timeout = millis() + 10000;
    while (wifi_ssid.length() == 0 && millis() < timeout) {
      if (Serial.available()) {
        wifi_ssid = Serial.readStringUntil('\n');
        wifi_ssid.trim();
      }
      delay(10);
    }
  }
  flushSerial();

  Serial.println("Send Password:");
  unsigned long timeout = millis() + 10000;
  bool received = false;
  while (!received && millis() < timeout) {
    if (Serial.available()) {
      wifi_pass = Serial.readStringUntil('\n');
      wifi_pass.trim();
      received = true;
    }
    delay(10);
  }
  flushSerial();

  Serial.println("SEND_CA_CERT");
  ca_cert_len = 0;
  {
    bool cert_overflow = false;
    unsigned long cert_timeout = millis() + 15000;
    bool cert_done = false;
    while (!cert_done && millis() < cert_timeout) {
      if (Serial.available()) {
        String line = Serial.readStringUntil('\n');
        line.trim();
        if (line == "CERT_END") {
          cert_done = true;
          break;
        }
        if (line.length() > 0) {
          if (ca_cert_len + line.length() + 1 < MAX_CERT_SIZE) {
            memcpy(ca_cert + ca_cert_len, line.c_str(), line.length());
            ca_cert_len += line.length();
            ca_cert[ca_cert_len++] = '\n';
          } else {
            cert_overflow = true;
          }
        }
      }
      delay(10);
    }
    if (!cert_done) {
      Serial.println("CERT_TIMEOUT");
    }
    if (cert_overflow) {
      Serial.printf("CERT_OVERFLOW max=%d\n", MAX_CERT_SIZE);
    }
  }
  ca_cert[ca_cert_len] = '\0';
  Serial.printf("GOT_CERT len=%d\n", (int)ca_cert_len);
}

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);
  while (!Serial) {
    delay(10);
  }

  readCredentialsAndCert();
#ifdef MBEDTLS_SSL_PROTO_TLS1_3
  Serial.println("TLS13_ENABLED=1");
#else
  Serial.println("TLS13_ENABLED=0");
#endif
#ifdef ARDUINO_TEST_TLS13_TICKET_IO
  Serial.println("TLS13_TICKET_IO=1");
#else
  Serial.println("TLS13_TICKET_IO=0");
#endif
  warmupGateway();

  UNITY_BEGIN();

  RUN_TEST(test_tls_with_ca);
  RUN_TEST(test_tls_insecure);
  RUN_TEST(test_tls_send_receive);
  RUN_TEST(test_tls_ciphers_restrict_connect);
  RUN_TEST(test_tls_ciphers_unsupported_fails);
  RUN_TEST(test_tls_ciphers_reset_to_default);
#ifdef MBEDTLS_SSL_PROTO_TLS1_3
  RUN_TEST(test_tls13_negotiation_and_http);
  RUN_TEST(test_tls13_ciphers_restrict);
#endif
#ifdef ARDUINO_TEST_TLS13_TICKET_IO
  RUN_TEST(test_tls13_ticket_read);
  RUN_TEST(test_tls13_ticket_write);
  RUN_TEST(test_tls_empty_record_keeps_connection);
  RUN_TEST(test_tls_eof_preserves_peeked_byte);
  RUN_TEST(test_tls_reconnect_discards_peeked_byte);
#endif
#ifdef MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
  RUN_TEST(test_tls_peer_certificate_fingerprint);
#endif
  RUN_TEST(test_http_streams_partial_body);
  RUN_TEST(test_http_get);
  RUN_TEST(test_http_post);
  RUN_TEST(test_http_custom_header);
  RUN_TEST(test_https_get);
  RUN_TEST(test_http_timeout);
  RUN_TEST(test_https_begin_url_no_trust_fails);
  RUN_TEST(test_https_begin_url_uses_bundle);
  RUN_TEST(test_https_set_insecure);

  UNITY_END();
}

void loop() {}

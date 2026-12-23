/*
  client.ino - HTTP client device for multi-DUT WebServer validation test.

  Connects to the server's WiFi AP, then makes HTTP requests to test the
  WebServer::send(code, content_type, Stream&) overload and a set of
  request-parsing and sendHeader robustness properties (see server.ino).
  Malicious/malformed requests are crafted as raw bytes over WiFiClient so the
  server's parser and header writer are exercised directly.

  The host selects one case per test through the commands in
  tests/validation/common/test_selector.h. The SoftAP SSID comes from the
  NAME command, the password is "PW_" plus that name, and the server IP
  arrives as SERVER_IP=<ip> after RUN.

  Communicates with the Python test runner via serial protocol.
*/

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <HTTPClient.h>
#include <MD5Builder.h>
#include <atomic>
#include <sys/time.h>
#include "../../common/test_selector.h"

#define SERVER_PORT           80
#define DERIVED_SERVER_PORT   8081
#define SECONDARY_SERVER_PORT 8082
#define TEST_TIMEOUT          5000
// Time to let the server task settle / recover after each robustness probe.
#define SETTLE_MS 1000

// Basic auth header value for admin:SuperSecurePassword (see server.ino).
static const char *VALID_BASIC_AUTH = "Basic YWRtaW46U3VwZXJTZWN1cmVQYXNzd29yZA==";
static const char *DIGEST_USER = "admin";
static const char *DIGEST_PASS = "SuperSecurePassword";

// Test data (must match server)
static const char test_body[] = "Hello from Stream!";
static const uint8_t test_data[] = {0xDE, 0xAD, 0xBE, 0xEF};

// SoftAP credentials. NAME <id> sets the SSID to <id> and the password to "PW_" + <id>.
String ssid = "WS_DEFAULT";
String password = "PW_WS_DEFAULT";
String serverIP = "";

// Send an HTTP GET request to the given port and return the raw response
String http_get(uint16_t port, const char *path) {
  WiFiClient client;
  if (!client.connect(serverIP.c_str(), port)) {
    Serial.printf("[CLIENT] Failed to connect to %s:%u\n", serverIP.c_str(), port);
    return "";
  }

  client.printf("GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, serverIP.c_str());

  unsigned long start = millis();
  while (client.connected() && !client.available()) {
    if (millis() - start > TEST_TIMEOUT) {
      client.stop();
      return "";
    }
    delay(1);
  }

  String response;
  unsigned long readStart = millis();
  while (client.connected() || client.available()) {
    if (client.available()) {
      response += (char)client.read();
      readStart = millis();
    } else if (millis() - readStart > TEST_TIMEOUT) {
      break;
    } else {
      delay(1);
    }
  }
  client.stop();
  return response;
}

String http_get(const char *path) {
  return http_get(SERVER_PORT, path);
}

// Send an arbitrary raw request (already fully formed) and return the raw
// response. If close_early is true, the socket is closed right after writing
// without waiting for a full response (used to simulate a client that
// disconnects mid-request).
String http_raw(const String &request, unsigned long timeout_ms, bool close_early) {
  WiFiClient client;
  if (!client.connect(serverIP.c_str(), SERVER_PORT)) {
    return "";
  }
  // Write in chunks: a single large print can be truncated, which would silently
  // weaken the requests that depend on their full length reaching the parser.
  size_t written = 0;
  while (written < request.length()) {
    size_t chunk = min((size_t)512, request.length() - written);
    size_t n = client.write((const uint8_t *)request.c_str() + written, chunk);
    if (n == 0) {
      break;
    }
    written += n;
  }
  client.flush();

  if (close_early) {
    delay(50);
    client.stop();
    return "";
  }

  String response;
  unsigned long start = millis();
  while (millis() - start < timeout_ms) {
    if (client.available()) {
      response += (char)client.read();
      start = millis();
    } else if (!client.connected()) {
      break;
    } else {
      delay(1);
    }
  }
  client.stop();
  return response;
}

// Extract body from HTTP response (after \r\n\r\n)
String get_body(const String &response) {
  int idx = response.indexOf("\r\n\r\n");
  if (idx < 0) {
    return "";
  }
  return response.substring(idx + 4);
}

// Extract HTTP status code from response
int get_status_code(const String &response) {
  int idx = response.indexOf(' ');
  if (idx < 0) {
    return -1;
  }
  return response.substring(idx + 1).toInt();
}

// Extract Content-Length header value
int get_content_length(const String &response) {
  int idx = response.indexOf("Content-Length: ");
  if (idx < 0) {
    return -1;
  }
  int end = response.indexOf("\r\n", idx);
  String val = response.substring(idx + 16, end);
  return val.toInt();
}

String headerValue(const String &response, const char *name) {
  String prefix = String(name) + ": ";
  int idx = response.indexOf(prefix);
  if (idx < 0) {
    return "";
  }
  int end = response.indexOf("\r\n", idx);
  if (end < 0) {
    return "";
  }
  return response.substring(idx + prefix.length(), end);
}

// Length-aware search. String::indexOf uses strstr/strchr and misses a needle
// that sits after an embedded NUL, the exact bytes a sendHeader bypass emits.
bool containsRaw(const String &hay, const char *needle) {
  const size_t nlen = strlen(needle);
  const size_t hlen = hay.length();
  if (nlen == 0 || hlen < nlen) {
    return false;
  }
  const char *h = hay.c_str();
  for (size_t i = 0; i + nlen <= hlen; i++) {
    if (memcmp(h + i, needle, nlen) == 0) {
      return true;
    }
  }
  return false;
}

String quotedParam(const String &src, const char *key) {
  String needle = String(key) + "=\"";
  int begin = src.indexOf(needle);
  if (begin < 0) {
    return "";
  }
  int start = begin + needle.length();
  int end = src.indexOf('"', start);
  if (end < 0) {
    return "";
  }
  return src.substring(start, end);
}

bool challengeHasStale(const String &www) {
  String lower = www;
  lower.toLowerCase();
  int i = lower.indexOf("stale=");
  if (i < 0) {
    return false;
  }
  return lower.substring(i + 6).startsWith("true");
}

String md5hex(const String &in) {
  MD5Builder md5;
  md5.begin();
  md5.add(in);
  md5.calculate();
  return md5.toString();
}

String
  digestAuthorization(const char *user, const char *pass, const char *method, const char *uri, const String &realm, const String &nonce, const String &opaque) {
  String ha1 = md5hex(String(user) + ':' + realm + ':' + pass);
  String ha2 = md5hex(String(method) + ':' + uri);
  const char *nc = "00000001";
  const char *cnonce = "0a4f113b";
  String response = md5hex(ha1 + ':' + nonce + ':' + nc + ':' + cnonce + ":auth:" + ha2);
  String hdr = "Digest username=\"";
  hdr += user;
  hdr += "\", realm=\"";
  hdr += realm;
  hdr += "\", nonce=\"";
  hdr += nonce;
  hdr += "\", uri=\"";
  hdr += uri;
  hdr += "\", qop=auth, nc=";
  hdr += nc;
  hdr += ", cnonce=\"";
  hdr += cnonce;
  hdr += "\", opaque=\"";
  hdr += opaque;
  hdr += "\", response=\"";
  hdr += response;
  hdr += '"';
  return hdr;
}

String digestReq(const char *method, const char *path, const String &authorization) {
  String req = String(method) + " ";
  req += path;
  req += " HTTP/1.1\r\nHost: x\r\nAuthorization: ";
  req += authorization;
  req += "\r\nConnection: close\r\n\r\n";
  return http_raw(req, TEST_TIMEOUT, false);
}

String digestGet(const char *path, const String &authorization) {
  return digestReq("GET", path, authorization);
}

String digestAuthorizationRfc2069(
  const char *user, const char *pass, const char *method, const char *uri, const String &realm, const String &nonce, const String &opaque
) {
  String ha1 = md5hex(String(user) + ':' + realm + ':' + pass);
  String ha2 = md5hex(String(method) + ':' + uri);
  String response = md5hex(ha1 + ':' + nonce + ':' + ha2);
  String hdr = "Digest username=\"";
  hdr += user;
  hdr += "\", realm=\"";
  hdr += realm;
  hdr += "\", nonce=\"";
  hdr += nonce;
  hdr += "\", uri=\"";
  hdr += uri;
  hdr += "\", opaque=\"";
  hdr += opaque;
  hdr += "\", response=\"";
  hdr += response;
  hdr += '"';
  return hdr;
}

bool digestChallenge(String &realm, String &nonce, String &opaque, bool allowStale) {
  String challenge = http_raw("GET /digest HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(challenge) != 401) {
    return false;
  }
  String www = headerValue(challenge, "WWW-Authenticate");
  realm = quotedParam(www, "realm");
  nonce = quotedParam(www, "nonce");
  opaque = quotedParam(www, "opaque");
  if (!realm.length() || !nonce.length() || !opaque.length()) {
    return false;
  }
  if (!allowStale && challengeHasStale(www)) {
    return false;
  }
  return true;
}

// Results reported by the current case. Reset before each case runs.
static int passCount = 0;
static int failCount = 0;

void report(const char *name, bool ok, const char *detail = nullptr) {
  if (ok) {
    Serial.printf("[CLIENT] PASS %s\n", name);
  } else {
    if (detail) {
      Serial.printf("[CLIENT] FAIL %s: %s\n", name, detail);
    } else {
      Serial.printf("[CLIENT] FAIL %s\n", name);
    }
    failCount++;
    return;
  }
  passCount++;
}

// Return the server's current boot id, or "" if it is unreachable. Retries to
// tolerate the AP briefly disappearing while the server finishes a connection
// or (on a vulnerable build) reboots and recovers.
// SoftAP disappearances (server crash/recover) drop the client's STA association.
// Rejoin before probing so post-crash survival checks remain meaningful.
void configureClientDns() {
  IPAddress srvIp;
  if (srvIp.fromString(serverIP)) {
    WiFi.STA.dnsIP(0, srvIp);
  }
}

void ensureWifi() {
  if (WiFi.STA.status() == WL_CONNECTED) {
    return;
  }
  Serial.println("[CLIENT] Reconnecting to AP");
  WiFi.STA.disconnect();
  WiFi.STA.connect(ssid, password);
  for (int i = 0; i < 50 && WiFi.STA.status() != WL_CONNECTED; i++) {
    delay(200);
  }
  if (WiFi.STA.status() == WL_CONNECTED) {
    configureClientDns();
    Serial.printf("[CLIENT] Reconnected IP=%s\n", WiFi.STA.localIP().toString().c_str());
  } else {
    Serial.println("[CLIENT] Reconnect failed");
  }
}

String get_boot_id(int max_attempts) {
  // SoftAP disappearances (server crash/recover) drop the client's STA association.
  // Rejoin before probing so post-crash survival checks remain meaningful.
  for (int i = 0; i < max_attempts; i++) {
    ensureWifi();
    String body = get_body(http_get("/alive"));
    if (body.startsWith("ALIVE ")) {
      return body.substring(6);
    }
    delay(SETTLE_MS);
  }
  return "";
}

// Run a destructive attack and confirm the server task survived it unchanged:
// same boot id (did not reset) and still responsive (did not hang).
void survivalTest(const char *name, void (*attack)()) {
  String before = get_boot_id(30);
  if (before.length() == 0) {
    report(name, false, "server not responsive before attack");
    return;
  }
  attack();
  // After the attack use a shorter probe window so a hung server is detected
  // before the pytest case timeout elapses.
  String after = get_boot_id(8);
  if (after.length() == 0) {
    report(name, false, "server unresponsive after attack (hang or down)");
  } else if (after != before) {
    report(name, false, "server reset (boot id changed)");
  } else {
    report(name, true);
  }
}

// ------------------------- stream send() overload tests -------------------------

void testStreamText() {
  // Stream with text data
  {
    Serial.println("[CLIENT] Testing /stream_text");
    String response = http_get("/stream_text");
    int cl = get_content_length(response);
    String body = get_body(response);
    if (response.length() == 0) {
      report("stream_text", false, "no response");
    } else if (cl != (int)strlen(test_body)) {
      report("stream_text", false, "content-length mismatch");
    } else if (!body.equals(test_body)) {
      report("stream_text", false, "body mismatch");
    } else {
      report("stream_text", true);
    }
  }

}

void testStreamBinary() {
  // Stream with binary data
  {
    Serial.println("[CLIENT] Testing /stream_binary");
    String response = http_get("/stream_binary");
    int cl = get_content_length(response);
    String body = get_body(response);
    if (response.length() == 0) {
      report("stream_binary", false, "no response");
    } else if (cl != 4) {
      report("stream_binary", false, "content-length mismatch");
    } else if (body.length() != 4 || (uint8_t)body[0] != 0xDE || (uint8_t)body[1] != 0xAD || (uint8_t)body[2] != 0xBE || (uint8_t)body[3] != 0xEF) {
      report("stream_binary", false, "body mismatch");
    } else {
      report("stream_binary", true);
    }
  }

}

void testStreamExplicitLen() {
  // Stream with explicit content length
  {
    Serial.println("[CLIENT] Testing /stream_explicit_len");
    String response = http_get("/stream_explicit_len");
    int cl = get_content_length(response);
    if (response.length() == 0) {
      report("stream_explicit_len", false, "no response");
    } else if (cl != (int)strlen(test_body)) {
      report("stream_explicit_len", false, "content-length mismatch");
    } else {
      report("stream_explicit_len", true);
    }
  }

}

void testStreamEmpty() {
  // Empty stream should return 204
  {
    Serial.println("[CLIENT] Testing /stream_empty");
    String response = http_get("/stream_empty");
    int status = get_status_code(response);
    String body = get_body(response);
    if (response.length() == 0) {
      report("stream_empty", false, "no response");
    } else if (status != 204) {
      report("stream_empty", false, "status mismatch");
    } else if (body.length() != 0) {
      report("stream_empty", false, "body should be empty");
    } else {
      report("stream_empty", true);
    }
  }

}

void testStringSend() {
  // String send regression
  {
    Serial.println("[CLIENT] Testing /string");
    String response = http_get("/string");
    String body = get_body(response);
    if (response.length() == 0) {
      report("string", false, "no response");
    } else if (!body.equals("OK")) {
      report("string", false, "body mismatch");
    } else {
      report("string", true);
    }
  }
}

// ------------------------- request-parsing robustness tests -------------------------

// Report 2: a bare "Authorization: <username>" header must not bypass the
// configured plaintext password.
void testAuthBypass() {
  Serial.println("[CLIENT] Testing auth_bypass");

  // Control: no credentials must be rejected.
  String control = http_raw("GET /secure HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(control) != 401) {
    report("auth_bypass", false, "control not 401");
    return;
  }

  // Valid Basic credentials must be accepted (endpoint is functioning).
  String ok = http_raw(String("GET /secure HTTP/1.1\r\nHost: x\r\nAuthorization: ") + VALID_BASIC_AUTH + "\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(ok) != 200) {
    report("auth_bypass", false, "valid basic auth rejected");
    return;
  }

  // Attack: a bare header whose value equals the username must NOT authenticate.
  String attack = http_raw("GET /secure HTTP/1.1\r\nHost: x\r\nAuthorization: admin\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  int status = get_status_code(attack);
  report("auth_bypass", status == 401, status == 200 ? "bare username authenticated" : "unexpected status");
}

// Issue 12915: digest auth must keep more than one nonce valid, and a correct
// response for an unknown nonce must be answered with stale=true rather than a
// fresh login prompt.
void testDigestAuth() {
  Serial.println("[CLIENT] Testing digest_auth");

  String challenge = http_raw("GET /digest HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(challenge) != 401) {
    report("digest_auth", false, "challenge not 401");
    return;
  }
  String www = headerValue(challenge, "WWW-Authenticate");
  String realm = quotedParam(www, "realm");
  String nonceA = quotedParam(www, "nonce");
  String opaque = quotedParam(www, "opaque");
  if (!realm.length() || !nonceA.length() || !opaque.length()) {
    report("digest_auth", false, "missing challenge fields");
    return;
  }
  if (challengeHasStale(www)) {
    report("digest_auth", false, "initial challenge has stale");
    return;
  }

  String authA = digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceA, opaque);
  if (get_status_code(digestGet("/digest", authA)) != 200) {
    report("digest_auth", false, "first nonce rejected");
    return;
  }

  String challengeB = http_raw("GET /digest HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  String nonceB = quotedParam(headerValue(challengeB, "WWW-Authenticate"), "nonce");
  if (!nonceB.length()) {
    report("digest_auth", false, "second challenge missing nonce");
    return;
  }
  String authB = digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceB, opaque);

  if (get_status_code(digestGet("/digest", authA)) != 200) {
    report("digest_auth", false, "first client logged out by second challenge");
    return;
  }
  if (get_status_code(digestGet("/digest", authB)) != 200) {
    report("digest_auth", false, "second client rejected");
    return;
  }

  String uriMismatch = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/other", realm, nonceA, opaque));
  if (get_status_code(uriMismatch) != 401) {
    report("digest_auth", false, "uri mismatch accepted");
    return;
  }
  if (challengeHasStale(headerValue(uriMismatch, "WWW-Authenticate"))) {
    report("digest_auth", false, "uri mismatch marked stale");
    return;
  }

  const char *unknownNonce = "000000000000000000000000000000000000000000000000";
  String staleResp = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, unknownNonce, opaque));
  if (get_status_code(staleResp) != 401) {
    report("digest_auth", false, "unknown nonce not 401");
    return;
  }
  if (!challengeHasStale(headerValue(staleResp, "WWW-Authenticate"))) {
    report("digest_auth", false, "unknown nonce missing stale=true");
    return;
  }

  String badPass = digestGet("/digest", digestAuthorization(DIGEST_USER, "wrong-password", "GET", "/digest", realm, unknownNonce, opaque));
  if (get_status_code(badPass) != 401) {
    report("digest_auth", false, "wrong password not 401");
    return;
  }
  if (challengeHasStale(headerValue(badPass, "WWW-Authenticate"))) {
    report("digest_auth", false, "wrong password marked stale");
    return;
  }

  report("digest_auth", true);
}

// Extra coverage for the signed-nonce digest fix: integrity, replay, query
// string binding, RFC 2069, stale isolation, and method handling.
void testDigestAuthEdges() {
  Serial.println("[CLIENT] Testing digest_auth_edges");

  String realm, nonceA, opaque;
  if (!digestChallenge(realm, nonceA, opaque, false)) {
    report("digest_auth_edges", false, "initial challenge");
    return;
  }

  String authA = digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceA, opaque);
  if (get_status_code(digestGet("/digest", authA)) != 200) {
    report("digest_auth_edges", false, "first nonce rejected");
    return;
  }

  String realmB, nonceB, opaqueB;
  if (!digestChallenge(realmB, nonceB, opaqueB, false)) {
    report("digest_auth_edges", false, "second challenge");
    return;
  }
  if (opaqueB != opaque) {
    report("digest_auth_edges", false, "opaque rotated");
    return;
  }
  if (nonceB == nonceA) {
    report("digest_auth_edges", false, "nonce reused");
    return;
  }

  if (get_status_code(digestGet("/digest", authA)) != 200) {
    report("digest_auth_edges", false, "replay after second challenge rejected");
    return;
  }
  if (get_status_code(digestGet("/digest", authA)) != 200) {
    report("digest_auth_edges", false, "second replay rejected");
    return;
  }

  String upperNonce = nonceA;
  upperNonce.toUpperCase();
  String authUpper = digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, upperNonce, opaque);
  if (get_status_code(digestGet("/digest", authUpper)) != 200) {
    report("digest_auth_edges", false, "uppercase nonce rejected");
    return;
  }

  String authQuery = digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest?x=1", realm, nonceA, opaque);
  String queryResp = digestGet("/digest?x=1", authQuery);
  if (get_status_code(queryResp) != 200) {
    report("digest_auth_edges", false, "query-string uri rejected");
    return;
  }

  String authPathOnly = digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceA, opaque);
  String pathOnlyResp = digestGet("/digest?x=1", authPathOnly);
  if (get_status_code(pathOnlyResp) != 401) {
    report("digest_auth_edges", false, "path-only uri with query request accepted");
    return;
  }
  if (challengeHasStale(headerValue(pathOnlyResp, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "path-only uri with query request marked stale");
    return;
  }

  String queryMismatch = digestGet("/digest?x=2", authQuery);
  if (get_status_code(queryMismatch) != 401) {
    report("digest_auth_edges", false, "query mismatch accepted");
    return;
  }
  if (challengeHasStale(headerValue(queryMismatch, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "query mismatch marked stale");
    return;
  }

  String rfc2069 = digestAuthorizationRfc2069(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceA, opaque);
  if (get_status_code(digestGet("/digest", rfc2069)) != 200) {
    report("digest_auth_edges", false, "rfc2069 without qop rejected");
    return;
  }

  String quotedQop = authA;
  quotedQop.replace("qop=auth", "qop=\"auth\"");
  if (get_status_code(digestGet("/digest", quotedQop)) != 200) {
    report("digest_auth_edges", false, "quoted qop rejected");
    return;
  }

  String withAlgo = authA;
  withAlgo += ", algorithm=MD5";
  if (get_status_code(digestGet("/digest", withAlgo)) != 200) {
    report("digest_auth_edges", false, "algorithm=MD5 rejected");
    return;
  }

  String tampered = nonceA;
  char last = tampered[tampered.length() - 1];
  tampered.setCharAt(tampered.length() - 1, last == '0' ? '1' : '0');
  String tamperedResp = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, tampered, opaque));
  if (get_status_code(tamperedResp) != 401) {
    report("digest_auth_edges", false, "tampered mac not 401");
    return;
  }
  if (!challengeHasStale(headerValue(tamperedResp, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "tampered mac missing stale=true");
    return;
  }

  String truncated = nonceA.substring(0, 16);
  String truncResp = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, truncated, opaque));
  if (get_status_code(truncResp) != 401 || !challengeHasStale(headerValue(truncResp, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "truncated nonce not stale");
    return;
  }

  String nonHex = nonceA;
  nonHex.setCharAt(nonHex.length() - 1, 'g');
  String nonHexResp = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonHex, opaque));
  if (get_status_code(nonHexResp) != 401 || !challengeHasStale(headerValue(nonHexResp, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "non-hex nonce not stale");
    return;
  }

  String emptyNonce = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, "", opaque));
  if (get_status_code(emptyNonce) != 401) {
    report("digest_auth_edges", false, "empty nonce not 401");
    return;
  }
  if (challengeHasStale(headerValue(emptyNonce, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "empty nonce marked stale");
    return;
  }

  String badUser = digestGet("/digest", digestAuthorization("not-admin", DIGEST_PASS, "GET", "/digest", realm, nonceA, opaque));
  if (get_status_code(badUser) != 401) {
    report("digest_auth_edges", false, "wrong username not 401");
    return;
  }
  if (challengeHasStale(headerValue(badUser, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "wrong username marked stale");
    return;
  }

  String badOpaque = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceA, "00"));
  if (get_status_code(badOpaque) != 401) {
    report("digest_auth_edges", false, "wrong opaque not 401");
    return;
  }
  if (!challengeHasStale(headerValue(badOpaque, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "wrong opaque missing stale=true");
    return;
  }

  String noOpaque = authA;
  int opaqueAt = noOpaque.indexOf(", opaque=\"");
  if (opaqueAt < 0) {
    report("digest_auth_edges", false, "opaque field missing in header");
    return;
  }
  int opaqueEnd = noOpaque.indexOf('"', opaqueAt + 11);
  if (opaqueEnd < 0) {
    report("digest_auth_edges", false, "opaque field unterminated");
    return;
  }
  noOpaque.remove(opaqueAt, opaqueEnd - opaqueAt + 1);
  String missingOpaque = digestGet("/digest", noOpaque);
  if (get_status_code(missingOpaque) != 401) {
    report("digest_auth_edges", false, "missing opaque not 401");
    return;
  }
  if (challengeHasStale(headerValue(missingOpaque, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "missing opaque marked stale");
    return;
  }

  String methodMismatch = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "POST", "/digest", realm, nonceA, opaque));
  if (get_status_code(methodMismatch) != 401) {
    report("digest_auth_edges", false, "method mismatch accepted");
    return;
  }
  if (challengeHasStale(headerValue(methodMismatch, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "method mismatch marked stale");
    return;
  }

  String postOk = digestReq("POST", "/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "POST", "/digest", realm, nonceA, opaque));
  if (get_status_code(postOk) != 200) {
    report("digest_auth_edges", false, "post digest rejected");
    return;
  }
  if (get_body(postOk).indexOf("DIGEST_POST_OK") < 0) {
    report("digest_auth_edges", false, "post digest body mismatch");
    return;
  }

  const char *unknownNonce = "111111111111111111111111111111111111111111111111";
  String staleResp = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, unknownNonce, opaque));
  if (get_status_code(staleResp) != 401 || !challengeHasStale(headerValue(staleResp, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "unknown nonce not stale");
    return;
  }
  String nonceStale = quotedParam(headerValue(staleResp, "WWW-Authenticate"), "nonce");
  String opaqueStale = quotedParam(headerValue(staleResp, "WWW-Authenticate"), "opaque");
  if (!nonceStale.length() || opaqueStale != opaque) {
    report("digest_auth_edges", false, "stale challenge missing fields");
    return;
  }
  String retry = digestGet("/digest", digestAuthorization(DIGEST_USER, DIGEST_PASS, "GET", "/digest", realm, nonceStale, opaque));
  if (get_status_code(retry) != 200) {
    report("digest_auth_edges", false, "retry after stale rejected");
    return;
  }

  String unauth = http_raw("GET /digest HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(unauth) != 401) {
    report("digest_auth_edges", false, "unauthenticated not 401");
    return;
  }
  if (challengeHasStale(headerValue(unauth, "WWW-Authenticate"))) {
    report("digest_auth_edges", false, "unauthenticated challenge leaked stale");
    return;
  }
  if (get_status_code(digestGet("/digest", authA)) != 200) {
    report("digest_auth_edges", false, "original nonce logged out by unauthenticated request");
    return;
  }

  report("digest_auth_edges", true);
}

// Report 6: serveStatic() must not allow escaping the configured static root
// via dot segments.
void testPathTraversal() {
  Serial.println("[CLIENT] Testing path_traversal");

  // Sanity: the public file inside the root is served.
  String pub = http_raw("GET /static/public.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_body(pub).indexOf("PUBLIC_FILE_OK") < 0) {
    report("path_traversal", false, "public file not served");
    return;
  }

  // Attack: traversal to a file outside the root must not disclose it.
  String attack = http_raw("GET /static/../secret.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  bool leaked = get_body(attack).indexOf("TOP_SECRET_OUTSIDE_ROOT") >= 0;
  report("path_traversal", !leaked, leaked ? "secret disclosed via traversal" : nullptr);
}

// sendHeader() must reject CR, LF and NUL in the name and value. A length-backed
// String with an embedded NUL used to skip the strchr-based guard and still
// emit the CRLF suffix, which a line-oriented parser reads as a new header.
void testHeaderInjection() {
  Serial.println("[CLIENT] Testing header_injection");

  String benign = http_raw("GET /echo_header?x=hello HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(benign) != 200 || !containsRaw(benign, "ECHO_OK")) {
    report("header_injection", false, "benign value not served");
    return;
  }
  if (headerValue(benign, "X-Echo") != "hello") {
    report("header_injection", false, "benign X-Echo missing");
    return;
  }
  if (containsRaw(benign, "X-Injected:")) {
    report("header_injection", false, "benign response contains injected header");
    return;
  }

  String crlf = http_raw("GET /echo_header?x=%0D%0AX-Injected:%20yes HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(crlf) != 200 || !containsRaw(crlf, "ECHO_OK")) {
    report("header_injection", false, "crlf value rejected the response");
    return;
  }
  if (containsRaw(crlf, "X-Echo:") || containsRaw(crlf, "X-Injected:")) {
    report("header_injection", false, "crlf value injected a header");
    return;
  }

  String nulCrlf = http_raw("GET /echo_header?x=%00%0D%0AX-Injected:%20yes HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(nulCrlf) != 200 || !containsRaw(nulCrlf, "ECHO_OK")) {
    report("header_injection", false, "nul+crlf value rejected the response");
    return;
  }
  if (containsRaw(nulCrlf, "X-Echo:") || containsRaw(nulCrlf, "X-Injected:")) {
    report("header_injection", false, "nul+crlf value injected a header");
    return;
  }

  String embeddedNul = http_raw("GET /echo_header?x=hello%00world HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(embeddedNul) != 200 || !containsRaw(embeddedNul, "ECHO_OK")) {
    report("header_injection", false, "embedded nul value rejected the response");
    return;
  }
  if (containsRaw(embeddedNul, "X-Echo:")) {
    report("header_injection", false, "embedded nul value was forwarded");
    return;
  }

  String nameOk = http_raw("GET /echo_header?n=X-Custom HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(nameOk) != 200 || headerValue(nameOk, "X-Custom") != "ok") {
    report("header_injection", false, "benign name not served");
    return;
  }

  String nameNulCrlf = http_raw("GET /echo_header?n=%00%0D%0AX-Injected:%20yes HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(nameNulCrlf) != 200 || !containsRaw(nameNulCrlf, "ECHO_OK")) {
    report("header_injection", false, "nul+crlf name rejected the response");
    return;
  }
  if (containsRaw(nameNulCrlf, "X-Injected:")) {
    report("header_injection", false, "nul+crlf name injected a header");
    return;
  }

  report("header_injection", true);
}

// ------------------------- HTTPClient redirect & CookieJar tests -------------------------

class IPv6RouteClient : public NetworkClient {
public:
  int connect(const char *host, uint16_t port) override {
    if (host && strcmp(host, "2001:db8::1") == 0) {
      return NetworkClient::connect(serverIP.c_str(), port);
    }
    return NetworkClient::connect(host, port);
  }

  int connect(const char *host, uint16_t port, int32_t timeout) override {
    if (host && strcmp(host, "2001:db8::1") == 0) {
      return NetworkClient::connect(serverIP.c_str(), port, timeout);
    }
    return NetworkClient::connect(host, port, timeout);
  }
};

static String urlEncodeParam(const String &s) {
  static const char *const kHex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 2);
  for (size_t i = 0; i < s.length(); ++i) {
    uint8_t c = (uint8_t)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
      out += (char)c;
    } else {
      out += '%';
      out += kHex[(c >> 4) & 0x0F];
      out += kHex[c & 0x0F];
    }
  }
  return out;
}

static String inspectField(const String &body, const char *key) {
  String prefix = String(key) + "=";
  int pos = 0;
  while (pos <= (int)body.length()) {
    int nl = body.indexOf('\n', pos);
    String line = nl >= 0 ? body.substring(pos, nl) : body.substring(pos);
    if (line.endsWith("\r")) {
      line.remove(line.length() - 1);
    }
    if (line.startsWith(prefix)) {
      return line.substring(prefix.length());
    }
    if (nl < 0) {
      break;
    }
    pos = nl + 1;
  }
  return "";
}

static int httpGetInspect(const String &url, String &body, CookieJar *jar = nullptr) {
  NetworkClient client;
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(3000);
  if (jar) {
    http.setCookieJar(jar);
  }
  if (!http.begin(client, url)) {
    return HTTPC_ERROR_CONNECTION_REFUSED;
  }
  int code = http.GET();
  if (code > 0) {
    body = http.getString();
  } else {
    body = "";
  }
  http.end();
  return code;
}

// Redirect target resolution and header handling across hosts, ports, and URL forms (RFC 9110 section 15.4).
void testHttpClientRedirects() {
  Serial.println("[CLIENT] Testing httpclient_redirects");

  // 1. Redirect to another host updates Host and resets setAuthorization() state.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setAuthorization("user", "pass");
    String url = "http://api.example.com/redir?to=" + urlEncodeParam("http://cdn.example.net/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin host redirect basic failed");
      return;
    }
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "HOST") != "cdn.example.net") {
      report("httpclient_redirects", false, "host redirect did not reach cdn.example.net");
      return;
    }
    if (inspectField(body, "AUTH").length() != 0) {
      report("httpclient_redirects", false, "unexpected AUTH on redirected host");
      return;
    }
    // Reusing the same HTTPClient instance on a new begin() retains configured setAuthorization().
    if (!http.begin(client, "http://api.example.com/inspect")) {
      report("httpclient_redirects", false, "re-begin after host redirect failed");
      return;
    }
    int codeNext = http.GET();
    String bodyNext = codeNext > 0 ? http.getString() : "";
    http.end();
    if (codeNext != 200 || inspectField(bodyNext, "AUTH") != "Basic dXNlcjpwYXNz") {
      report("httpclient_redirects", false, "configured setAuthorization lost on next begin()");
      return;
    }
  }

  // 2. 301 redirect to another host clears auth/cookie headers while keeping X-Trace.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    String url = "http://api.example.com/redir?code=301&to=" + urlEncodeParam("http://cdn.example.net/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin 301 headers failed");
      return;
    }
    http.addHeader("Authorization", "Bearer tok-1");
    http.addHeader("Proxy-Authorization", "Basic cHJveHk6cGFzcw==");
    http.addHeader("Cookie", "sid=c1");
    http.addHeader("X-Trace", "req-1");
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "HOST") != "cdn.example.net") {
      report("httpclient_redirects", false, "301 redirect did not reach cdn.example.net");
      return;
    }
    if (inspectField(body, "AUTH").length() != 0) {
      report("httpclient_redirects", false, "unexpected Authorization header after 301");
      return;
    }
    if (inspectField(body, "PROXY").length() != 0) {
      report("httpclient_redirects", false, "unexpected Proxy-Authorization after 301");
      return;
    }
    if (inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_redirects", false, "unexpected Cookie header after 301");
      return;
    }
    if (inspectField(body, "XTRACE") != "req-1") {
      report("httpclient_redirects", false, "301 redirect dropped custom header");
      return;
    }
  }

  // 3. URL userinfo applies only to the URL that declared it.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    String url = "http://user1:pass1@api.example.com/redir?to=" + urlEncodeParam("http://cdn.example.net/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin userinfo failed");
      return;
    }
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "AUTH").length() != 0) {
      report("httpclient_redirects", false, "unexpected userinfo on redirected host");
      return;
    }

    NetworkClient client2;
    HTTPClient http2;
    http2.setConnectTimeout(3000);
    http2.setTimeout(3000);
    http2.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http2.setAuthorizationType("Bearer");
    http2.setAuthorization("init-tok");
    String url2 = "http://api.example.com/redir?to=" + urlEncodeParam("http://mirror:tok@cdn.example.net/inspect");
    if (!http2.begin(client2, url2)) {
      report("httpclient_redirects", false, "begin target userinfo failed");
      return;
    }
    int code2 = http2.GET();
    String body2 = code2 > 0 ? http2.getString() : "";
    http2.end();
    if (code2 != 200 || inspectField(body2, "AUTH") != "Basic bWlycm9yOnRvaw==") {
      report("httpclient_redirects", false, "redirect target userinfo mismatch");
      return;
    }
    // Configured Bearer type and token remain intact on subsequent begin().
    if (!http2.begin(client2, "http://api.example.com/inspect")) {
      report("httpclient_redirects", false, "re-begin after target userinfo redirect failed");
      return;
    }
    int code3 = http2.GET();
    String body3 = code3 > 0 ? http2.getString() : "";
    http2.end();
    if (code3 != 200 || inspectField(body3, "AUTH") != "Bearer init-tok") {
      report("httpclient_redirects", false, "authorization type or token altered after target userinfo");
      return;
    }
  }

  // 4. Scheme-relative Location ("//cdn.example.net/inspect") resolves against current scheme.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setAuthorization("user", "pass");
    String url = "http://api.example.com/redir?to=" + urlEncodeParam("//cdn.example.net/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin scheme-relative failed");
      return;
    }
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "HOST") != "cdn.example.net") {
      report("httpclient_redirects", false, "scheme-relative Location not resolved to cdn.example.net");
      return;
    }
    if (inspectField(body, "AUTH").length() != 0) {
      report("httpclient_redirects", false, "unexpected AUTH after scheme-relative redirect");
      return;
    }
  }

  // 5. Same-host port change (:80 -> :8082) over HTTP/1.1 keep-alive reconnects to the new port.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    String target = "http://api.example.com:" + String(SECONDARY_SERVER_PORT) + "/inspect";
    String url = "http://api.example.com/redir?ka=1&to=" + urlEncodeParam(target);
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin port-change keep-alive failed");
      return;
    }
    http.addHeader("authorization", "Bearer lower-p80");
    http.addHeader("Cookie", "sid=p80");
    http.addHeader("X-Trace", "port-ok");
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "PORT") != String(SECONDARY_SERVER_PORT)) {
      report("httpclient_redirects", false, "port-change keep-alive did not connect to secondary port");
      return;
    }
    if (inspectField(body, "AUTH").length() != 0 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_redirects", false, "unexpected auth/cookie headers on secondary port");
      return;
    }
    if (inspectField(body, "XTRACE") != "port-ok") {
      report("httpclient_redirects", false, "port-change redirect dropped custom header");
      return;
    }
  }

  // 5b. Unsupported cross-scheme redirect (http:// -> https://) returns the 302 response intact.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setAuthorization("admin", "SuperSecurePassword");
    String url = "http://api.example.com/redir?body=1&to=" + urlEncodeParam("https://cdn.example.net/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin cross-scheme redirect failed");
      return;
    }
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    if (code != 302 || body != "Redirecting") {
      http.end();
      report("httpclient_redirects", false, "cross-scheme redirect altered 302 response");
      return;
    }
    if (!http.setURL("/inspect")) {
      http.end();
      report("httpclient_redirects", false, "setURL after unfollowed 302 failed");
      return;
    }
    int code2 = http.GET();
    String body2 = code2 > 0 ? http.getString() : "";
    http.end();
    if (code2 != 200 || inspectField(body2, "AUTH") != VALID_BASIC_AUTH) {
      report("httpclient_redirects", false, "unfollowed redirect altered client state");
      return;
    }
  }

  // 6. Bracketed IPv6 redirect ([2001:db8::1]:8082 -> [2001:db8::1]) resets port to default 80.
  {
    IPv6RouteClient v6Client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setAuthorization("user", "pass");
    String url = "http://[2001:db8::1]:" + String(SECONDARY_SERVER_PORT) + "/redir?to=" + urlEncodeParam("http://[2001:db8::1]/inspect");
    if (!http.begin(v6Client, url)) {
      report("httpclient_redirects", false, "begin ipv6 failed");
      return;
    }
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "PORT") != String(SERVER_PORT)) {
      report("httpclient_redirects", false, "ipv6 redirect did not reset port to 80");
      return;
    }
    if (inspectField(body, "AUTH").length() != 0) {
      report("httpclient_redirects", false, "unexpected AUTH after ipv6 port change");
      return;
    }
  }

  // 7. POST -> 302 switches method to GET and clears Content-Length.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
    String url = "http://api.example.com/redir?to=" + urlEncodeParam("http://cdn.example.net/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin post redirect failed");
      return;
    }
    http.addHeader("Authorization", "Bearer post-token");
    int code = http.POST("item=1");
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "METHOD") != "GET") {
      report("httpclient_redirects", false, "post 302 did not switch to GET");
      return;
    }
    if (inspectField(body, "AUTH").length() != 0 || inspectField(body, "CL").length() != 0) {
      report("httpclient_redirects", false, "unexpected AUTH or Content-Length after post 302");
      return;
    }
  }

  // 8. Same-origin redirects (relative /inspect and canonical HTTP://API.EXAMPLE.COM:80/inspect)
  //    keep Authorization and custom headers.
  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(client, "http://api.example.com/redir?to=/inspect")) {
      report("httpclient_redirects", false, "begin relative same-origin failed");
      return;
    }
    http.addHeader("Authorization", "Bearer same-origin");
    http.addHeader("X-Trace", "rel-ok");
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "AUTH") != "Bearer same-origin" || inspectField(body, "XTRACE") != "rel-ok") {
      report("httpclient_redirects", false, "relative same-origin redirect dropped headers");
      return;
    }
  }

  {
    NetworkClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setAuthorization("admin", "SuperSecurePassword");
    String url = "http://api.example.com/redir?ka=1&body=1&to=" + urlEncodeParam("HTTP://API.EXAMPLE.COM:80/inspect");
    if (!http.begin(client, url)) {
      report("httpclient_redirects", false, "begin canonical same-origin failed");
      return;
    }
    int code = http.GET();
    String body = code > 0 ? http.getString() : "";
    http.end();
    if (code != 200 || inspectField(body, "AUTH") != VALID_BASIC_AUTH) {
      report("httpclient_redirects", false, "canonical same-origin redirect dropped auth");
      return;
    }
  }

  report("httpclient_redirects", true);
}

// RFC 6265 cookie domain/path matching and CookieJar updates across redirects.
void testHttpClientCookieDomain() {
  Serial.println("[CLIENT] Testing httpclient_cookie_domain");

  // 1. Default host-only cookie (no Domain attribute) matches only the exact host.
  {
    CookieJar jar;
    String body;
    String setUrl = "http://alpha.org/setcookie?sc=" + urlEncodeParam("sid=a123; Path=/");
    if (httpGetInspect(setUrl, body, &jar) != 200) {
      report("httpclient_cookie_domain", false, "failed setting alpha.org cookie");
      return;
    }
    if (httpGetInspect("http://alpha.org/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "sid=a123") {
      report("httpclient_cookie_domain", false, "alpha.org missing expected cookie");
      return;
    }
    if (httpGetInspect("http://notalpha.org/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "unexpected cookie match on notalpha.org");
      return;
    }
    if (httpGetInspect("http://alpha.org.cdn.net/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "unexpected cookie match on alpha.org.cdn.net");
      return;
    }
    if (httpGetInspect("http://sub.alpha.org/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "host-only cookie sent to sub.alpha.org");
      return;
    }
  }

  // 2. Subdomain host-only vs explicit Domain=.example.com matching.
  {
    CookieJar jar;
    String body;
    String setUrl = "http://a.example.com/setcookie?sc=" + urlEncodeParam("ho=onlya; Path=/");
    setUrl += "&sc2=" + urlEncodeParam("sh=shared; Domain=.example.com; Path=/");
    if (httpGetInspect(setUrl, body, &jar) != 200) {
      report("httpclient_cookie_domain", false, "failed setting a.example.com cookies");
      return;
    }
    if (httpGetInspect("http://a.example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "ho=onlya; sh=shared") {
      report("httpclient_cookie_domain", false, "a.example.com missing expected cookies");
      return;
    }
    if (httpGetInspect("http://b.example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "sh=shared") {
      report("httpclient_cookie_domain", false, "b.example.com cookie mismatch");
      return;
    }
    if (httpGetInspect("http://example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "sh=shared") {
      report("httpclient_cookie_domain", false, "example.com missing Domain=.example.com cookie");
      return;
    }
    if (httpGetInspect("http://myexample.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "unexpected cookie match on myexample.com");
      return;
    }
  }

  // 3. Unrelated, single-label, dot-malformed, and empty Domain= attributes.
  {
    CookieJar jar;
    String body;
    httpGetInspect("http://betaalpha.org/setcookie?sc=" + urlEncodeParam("ext=1; Domain=alpha.org; Path=/"), body, &jar);
    if (httpGetInspect("http://alpha.org/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "unrelated Domain= accepted for alpha.org");
      return;
    }

    String badUrl1 = "http://a.example.com/setcookie?sc=" + urlEncodeParam("tld=1; Domain=com; Path=/");
    badUrl1 += "&sc2=" + urlEncodeParam("dot=1; Domain=.; Path=/");
    httpGetInspect(badUrl1, body, &jar);
    String badUrl2 = "http://a.example.com/setcookie?sc=" + urlEncodeParam("ddot=1; Domain=..example.com; Path=/");
    badUrl2 += "&sc2=" + urlEncodeParam("tdot=1; Domain=example.com.; Path=/");
    httpGetInspect(badUrl2, body, &jar);
    String badUrl3 = "http://a.example.com/setcookie?sc=" + urlEncodeParam("empty=1; Path=/; Domain=");
    badUrl3 += "&sc2=" + urlEncodeParam("empty_mid=1; Domain=; Path=/");
    httpGetInspect(badUrl3, body, &jar);

    if (httpGetInspect("http://other.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "invalid/empty Domain matched other.com");
      return;
    }
    if (httpGetInspect("http://b.example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "invalid/empty Domain matched b.example.com");
      return;
    }
  }

  // 4. IPv4 literal host uses exact host matching only.
  {
    CookieJar jar;
    String body;
    int lastDot = serverIP.lastIndexOf('.');
    int prevDot = lastDot > 0 ? serverIP.lastIndexOf('.', lastDot - 1) : -1;
    String ipSuffix = prevDot >= 0 ? serverIP.substring(prevDot + 1) : "4.1";
    String setIpUrl = "http://" + serverIP + "/setcookie?sc=" + urlEncodeParam("ippart=1; Domain=" + ipSuffix + "; Path=/");
    setIpUrl += "&sc2=" + urlEncodeParam("ipok=1; Path=/");
    if (httpGetInspect(setIpUrl, body, &jar) != 200) {
      report("httpclient_cookie_domain", false, "failed setting IP host cookies");
      return;
    }
    if (httpGetInspect("http://" + serverIP + "/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "ipok=1") {
      report("httpclient_cookie_domain", false, "IP host cookie mismatch");
      return;
    }
    String numHost = "n" + ipSuffix + ".example.com";
    if (httpGetInspect("http://" + numHost + "/inspect", body, &jar) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "IP host cookie matched DNS host");
      return;
    }
  }

  // 5. CookieJar header refresh across host redirects and Max-Age=0 redirect updates.
  {
    CookieJar jar;
    String body;
    httpGetInspect("http://alpha.org/setcookie?sc=" + urlEncodeParam("sid=j1; Path=/"), body, &jar);

    NetworkClient client1;
    HTTPClient http1;
    http1.setConnectTimeout(3000);
    http1.setTimeout(3000);
    http1.setCookieJar(&jar);
    http1.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http1.begin(client1, "http://alpha.org/redir?to=" + urlEncodeParam("http://cdn.example.net/inspect"))) {
      report("httpclient_cookie_domain", false, "begin jar host redirect failed");
      return;
    }
    int code1 = http1.GET();
    String body1 = code1 > 0 ? http1.getString() : "";
    http1.end();
    if (code1 != 200 || inspectField(body1, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "unexpected jar cookie after host redirect");
      return;
    }

    NetworkClient client2;
    HTTPClient http2;
    http2.setConnectTimeout(3000);
    http2.setTimeout(3000);
    http2.setCookieJar(&jar);
    http2.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    String delRedir = "http://alpha.org/redir?sc=" + urlEncodeParam("sid=gone; Path=/; Max-Age=0") + "&to=/inspect";
    if (!http2.begin(client2, delRedir)) {
      report("httpclient_cookie_domain", false, "begin jar Max-Age=0 redirect failed");
      return;
    }
    int code2 = http2.GET();
    String body2 = code2 > 0 ? http2.getString() : "";
    http2.end();
    if (code2 != 200 || inspectField(body2, "COOKIE").length() != 0) {
      report("httpclient_cookie_domain", false, "expired jar cookie sent after redirect");
      return;
    }

    // Manual Cookie header is preserved when CookieJar has no matching cookies,
    // and combined into one Cookie header when both match.
    NetworkClient client3;
    HTTPClient http3;
    http3.setConnectTimeout(3000);
    http3.setTimeout(3000);
    http3.setCookieJar(&jar);
    if (!http3.begin(client3, "http://alpha.org/inspect")) {
      report("httpclient_cookie_domain", false, "begin manual cookie with empty jar failed");
      return;
    }
    http3.addHeader("Cookie", "m=1");
    int code3 = http3.GET();
    String body3 = code3 > 0 ? http3.getString() : "";
    http3.end();
    if (code3 != 200 || inspectField(body3, "COOKIE") != "m=1") {
      report("httpclient_cookie_domain", false, "manual Cookie header dropped with empty CookieJar");
      return;
    }

    httpGetInspect("http://alpha.org/setcookie?sc=" + urlEncodeParam("sid=j2; Path=/"), body, &jar);
    NetworkClient client4;
    HTTPClient http4;
    http4.setConnectTimeout(3000);
    http4.setTimeout(3000);
    http4.setCookieJar(&jar);
    if (!http4.begin(client4, "http://alpha.org/inspect")) {
      report("httpclient_cookie_domain", false, "begin manual cookie with populated jar failed");
      return;
    }
    http4.addHeader("Cookie", "m=1");
    int code4 = http4.GET();
    String body4 = code4 > 0 ? http4.getString() : "";
    http4.end();
    if (code4 != 200 || inspectField(body4, "COOKIE") != "m=1; sid=j2") {
      report("httpclient_cookie_domain", false, "manual and jar cookies not merged");
      return;
    }
  }

  report("httpclient_cookie_domain", true);
}

// Set-Cookie attribute parsing, session cookie updates (#9830), "; " formatting,
// Path case handling, Secure flag, Date ordering, and HTTP-date Expires formats.
void testHttpClientCookieParser() {
  Serial.println("[CLIENT] Testing httpclient_cookie_parser");

  CookieJar jar;
  String body;

  // 1. Bare Set-Cookie without ';'.
  if (httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("bare=1"), body, &jar) != 200) {
    report("httpclient_cookie_parser", false, "failed setting bare cookie");
    return;
  }
  if (httpGetInspect("http://app.example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "bare=1") {
    report("httpclient_cookie_parser", false, "bare Set-Cookie without semicolon ignored");
    return;
  }

  // 2. Updating a session cookie without Max-Age/Expires overwrites in place (#9830).
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("bare=2"), body, &jar);
  if (httpGetInspect("http://app.example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "bare=2") {
    report("httpclient_cookie_parser", false, "session cookie update failed to overwrite");
    return;
  }

  // 3. Multiple cookies joined with "; " (RFC 6265 section 4.2.1).
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("second=ok; Path=/"), body, &jar);
  if (httpGetInspect("http://app.example.com/inspect", body, &jar) != 200 || inspectField(body, "COOKIE") != "bare=2; second=ok") {
    report("httpclient_cookie_parser", false, "multiple cookies not joined with '; '");
    return;
  }

  // 4. Cookie value vs attribute parsing, case-sensitive Path, and Secure over HTTP.
  CookieJar jar2;
  String tricky = "tricky=max-age=0; Max-Age=3600; Path=/InspectCase";
  String plainSec = "plain=secure; Path=/";
  String bareValAttr = "q=max-age=0; Path=/";
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam(tricky) + "&sc2=" + urlEncodeParam(plainSec), body, &jar2);
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam(bareValAttr), body, &jar2);
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("tls_only=1; Secure; Path=/"), body, &jar2);

  String expectedCase = "tricky=max-age=0; plain=secure; q=max-age=0";
  if (httpGetInspect("http://app.example.com/InspectCase", body, &jar2) != 200 || inspectField(body, "COOKIE") != expectedCase) {
    report("httpclient_cookie_parser", false, "value/attribute split or Path case mismatch on /InspectCase");
    return;
  }
  if (httpGetInspect("http://app.example.com/inspect", body, &jar2) != 200 || inspectField(body, "COOKIE") != "plain=secure; q=max-age=0") {
    report("httpclient_cookie_parser", false, "Path=/InspectCase or Secure mismatch on /inspect");
    return;
  }

  // 5. Missing/reordered Date header, first-entry removal, and HTTP-date Expires formats.
  CookieJar jar3;
  httpGetInspect("http://app.example.com/setcookie?nodate=1&sc=" + urlEncodeParam("first=1; Max-Age=60; Path=/"), body, &jar3);
  httpGetInspect("http://app.example.com/setcookie?date_after=1&sc=" + urlEncodeParam("second=2; Max-Age=60; Path=/"), body, &jar3);
  httpGetInspect("http://app.example.com/setcookie?nodate=1&sc=" + urlEncodeParam("first=gone; Max-Age=0; Path=/"), body, &jar3);
  if (httpGetInspect("http://app.example.com/inspect", body, &jar3) != 200 || inspectField(body, "COOKIE") != "second=2") {
    report("httpclient_cookie_parser", false, "nodate/date_after Max-Age or first-entry removal failed");
    return;
  }
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("second=gone; Expires=Thu, 01-Jan-1970 00:00:00 GMT; Path=/"), body, &jar3);
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("rfc850=ok; Expires=Sunday, 06-Nov-36 08:49:37 GMT; Path=/"), body, &jar3);
  httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("asc=ok; Expires=Sun Nov  6 08:49:37 2036; Path=/"), body, &jar3);
  if (httpGetInspect("http://app.example.com/inspect", body, &jar3) != 200 || inspectField(body, "COOKIE") != "rfc850=ok; asc=ok") {
    report("httpclient_cookie_parser", false, "HTTP-date Expires formats mismatch");
    return;
  }

  // 6. Max-Age delta-seconds is relative to client receipt time, not skewed response Date.
  CookieJar jar4;
  String staleDateUrl = "http://app.example.com/setcookie?date=" + urlEncodeParam("Thu, 01 Jan 1970 00:00:00 GMT");
  staleDateUrl += "&sc=" + urlEncodeParam("past_date=ok; Max-Age=5; Path=/");
  httpGetInspect(staleDateUrl, body, &jar4);
  if (httpGetInspect("http://app.example.com/inspect", body, &jar4) != 200 || inspectField(body, "COOKIE") != "past_date=ok") {
    report("httpclient_cookie_parser", false, "Max-Age with past Date header expired immediately");
    return;
  }

  String futureDateUrl = "http://app.example.com/setcookie?date=" + urlEncodeParam("Tue, 01 Jan 2036 00:00:00 GMT");
  futureDateUrl += "&sc=" + urlEncodeParam("short_ttl=1; Max-Age=1; Path=/");
  CookieJar jar5;
  httpGetInspect(futureDateUrl, body, &jar5);
  delay(1500);
  if (httpGetInspect("http://app.example.com/inspect", body, &jar5) != 200 || inspectField(body, "COOKIE").length() != 0) {
    report("httpclient_cookie_parser", false, "Max-Age=1 with future Date header did not expire");
    return;
  }

  // 7. Max-Age uses monotonic elapsed time and survives SNTP/RTC wall-clock jumps.
  {
    struct ClockRestore {
      struct timeval saved = {};
      uint32_t startMs = 0;
      ClockRestore() {
        gettimeofday(&saved, nullptr);
        startMs = millis();
      }
      ~ClockRestore() {
        uint32_t elapsedMs = millis() - startMs;
        struct timeval restored = saved;
        restored.tv_sec += elapsedMs / 1000;
        restored.tv_usec += (elapsedMs % 1000) * 1000;
        if (restored.tv_usec >= 1000000) {
          restored.tv_sec += 1;
          restored.tv_usec -= 1000000;
        }
        settimeofday(&restored, nullptr);
      }
    } clockGuard;

    struct timeval preSyncTv = {10, 0};
    settimeofday(&preSyncTv, nullptr);
    CookieJar jar6;
    httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("pre_ntp=ok; Max-Age=10; Path=/"), body, &jar6);

    // Simulate SNTP advancing the wall clock from 1970 to 2026.
    struct timeval syncedTv = {1797206400, 0};
    settimeofday(&syncedTv, nullptr);
    if (httpGetInspect("http://app.example.com/inspect", body, &jar6) != 200 || inspectField(body, "COOKIE") != "pre_ntp=ok") {
      report("httpclient_cookie_parser", false, "Max-Age cookie expired prematurely after forward clock sync");
      return;
    }

    // Simulate backward clock adjustment after receiving a 1s Max-Age cookie.
    CookieJar jar7;
    httpGetInspect("http://app.example.com/setcookie?sc=" + urlEncodeParam("step_back=1; Max-Age=1; Path=/"), body, &jar7);
    struct timeval steppedBackTv = {1797206280, 0};
    settimeofday(&steppedBackTv, nullptr);
    delay(1200);
    if (httpGetInspect("http://app.example.com/inspect", body, &jar7) != 200 || inspectField(body, "COOKIE").length() != 0) {
      report("httpclient_cookie_parser", false, "Max-Age=1 cookie did not expire after backward clock step");
      return;
    }
  }

  report("httpclient_cookie_parser", true);
}

// Report 8: a completed field from an aborted, unauthenticated multipart
// request must not shadow a later request's arguments.
void testUploadNullDeref() {
  // upload_null_deref must run before any multipart request on the same boot:
  // a prior multipart parse can leave _currentUpload allocated and mask the
  // null dereference. Each case starts on a freshly reset server.
  Serial.println("[CLIENT] Testing upload_null_deref");
  survivalTest("upload_null_deref", attackUploadNullDeref);
}

void testArgFlood() {
  Serial.println("[CLIENT] Testing arg_flood");
  survivalTest("arg_flood", attackArgFlood);
}

void testRegexStack() {
  Serial.println("[CLIENT] Testing regex_stack");
  survivalTest("regex_stack", attackRegexStack);
}

void testRegexBacktrack() {
  Serial.println("[CLIENT] Testing regex_backtrack");
  survivalTest("regex_backtrack", attackRegexBacktrack);
}

void testMultipartEof() {
  Serial.println("[CLIENT] Testing multipart_eof");
  survivalTest("multipart_eof", attackMultipartEof);
}

void testArgPoison() {
  Serial.println("[CLIENT] Testing arg_poison");

  // Baseline authenticated request selects its own "path" argument.
  String baseline = http_raw(
    String("GET /secure?path=/legit HTTP/1.1\r\nHost: x\r\nAuthorization: ") + VALID_BASIC_AUTH + "\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false
  );
  if (get_body(baseline).indexOf("PATH=/legit") < 0) {
    report("arg_poison", false, "baseline path not selected");
    return;
  }

  // Poison: unauthenticated multipart to an unregistered route with a completed
  // "path" field, followed by a truncated file part; then disconnect.
  String boundary = "BND1";
  String body = "--" + boundary + "\r\n";
  body += "Content-Disposition: form-data; name=\"path\"\r\n\r\n";
  body += "/post-poison\r\n";
  body += "--" + boundary + "\r\n";
  body += "Content-Disposition: form-data; name=\"file\"; filename=\"f.txt\"\r\n";
  body += "Content-Type: text/plain\r\n\r\n";
  body += "truncated";  // no closing boundary -> aborted

  String req = "POST /missing HTTP/1.1\r\nHost: x\r\n";
  req += "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n";
  req += "Content-Length: 100000\r\n";  // claim more than we send
  req += "Connection: close\r\n\r\n";
  req += body;
  http_raw(req, TEST_TIMEOUT, true);

  delay(SETTLE_MS);

  // Repeat the authenticated request; it must still select its own argument.
  String after = http_raw(
    String("GET /secure?path=/legit HTTP/1.1\r\nHost: x\r\nAuthorization: ") + VALID_BASIC_AUTH + "\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false
  );
  String after_body = get_body(after);
  bool poisoned = after_body.indexOf("/post-poison") >= 0;
  report("arg_poison", !poisoned, poisoned ? "later request poisoned" : nullptr);
}

// ------------------------- compatibility regression tests -------------------------
// These cover request shapes that the robustness limits above must not refuse.

// A serveStatic() route whose filesystem root is "/" must still serve files.
void testStaticRootMapping() {
  Serial.println("[CLIENT] Testing static_root");
  String resp = http_raw("GET /root/root_ok.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  bool ok = get_body(resp).indexOf("ROOT_FILE_OK") >= 0;
  report("static_root", ok, ok ? nullptr : "file not served from root-mapped serveStatic");
}

// A non-multipart body on a route registered with an upload-style callback must
// still be streamed to that callback.
void testRawBody() {
  Serial.println("[CLIENT] Testing raw_body");
  const int payload_len = 3000;
  String payload;
  payload.reserve(payload_len);
  for (int i = 0; i < payload_len; i++) {
    payload += 'A';
  }
  String req = "PUT /raw HTTP/1.1\r\nHost: x\r\nContent-Type: application/octet-stream\r\n";
  req += "Content-Length: " + String(payload_len) + "\r\nConnection: close\r\n\r\n";
  req += payload;

  String body = get_body(http_raw(req, TEST_TIMEOUT, false));
  bool ok = body.equals("RAW=" + String(payload_len));
  report("raw_body", ok, ok ? nullptr : body.c_str());
}

// A form with more fields than a conservative cap would allow must still be
// parsed in full rather than silently yielding no arguments.
void testManyArgs() {
  Serial.println("[CLIENT] Testing many_args");
  const int n = 100;
  String body;
  for (int i = 0; i < n; i++) {
    if (i > 0) {
      body += '&';
    }
    body += "k" + String(i) + "=v" + String(i);
  }
  String req = "POST /args HTTP/1.1\r\nHost: x\r\nContent-Type: application/x-www-form-urlencoded\r\n";
  req += "Content-Length: " + String(body.length()) + "\r\nConnection: close\r\n\r\n";
  req += body;

  String got = get_body(http_raw(req, TEST_TIMEOUT, false));
  bool ok = got.toInt() == n;
  report("many_args", ok, ok ? nullptr : got.c_str());
}

// Bytes sent after Content-Length must not become part of the POST body.
void testPostContentLength() {
  Serial.println("[CLIENT] Testing post_content_length");
  String req = "POST /args HTTP/1.1\r\nHost: x\r\nContent-Type: application/x-www-form-urlencoded\r\n";
  req += "Content-Length: 3\r\nConnection: close\r\n\r\n";
  req += "a=1&b=2";  // only "a=1" belongs to this request

  String response = http_raw(req, TEST_TIMEOUT, false);
  String body = get_body(response);
  bool ok = get_status_code(response) == 200 && body == "1";
  report("post_content_length", ok, ok ? nullptr : body.c_str());
}

// A long-but-reasonable query string must be served; an over-long request-target
// must be refused with 414 rather than a silently dropped connection.
void testLongUri() {
  Serial.println("[CLIENT] Testing long_uri");
  String value;
  for (int i = 0; i < 900; i++) {
    value += 'a';
  }
  String resp = http_raw("GET /args?x=" + value + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  if (get_status_code(resp) != 200 || get_body(resp).toInt() != 1) {
    report("long_uri", false, "long query string rejected");
    return;
  }

  String oversized;
  for (int i = 0; i < 4096; i++) {
    oversized += 'a';
  }
  String big = http_raw("GET /args?x=" + oversized + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false);
  int status = get_status_code(big);
  report("long_uri", status == 414, status < 0 ? "no response to over-long target" : "unexpected status");
}

// A protocol line that never terminates must not be buffered without bound: the
// server must refuse it outright while still accepting long-but-legal headers.
void testLongLine() {
  Serial.println("[CLIENT] Testing long_line");

  // A long but legitimate header (a fat cookie) must still be accepted.
  String cookie;
  for (int i = 0; i < 1000; i++) {
    cookie += 'c';
  }
  String legal = "GET /string HTTP/1.1\r\nHost: x\r\nCookie: " + cookie + "\r\nConnection: close\r\n\r\n";
  if (get_status_code(http_raw(legal, TEST_TIMEOUT, false)) != 200) {
    report("long_line", false, "long header rejected");
    return;
  }

  // Request line with no CRLF at all: must be answered 414, not accumulated
  // until the read times out.
  String unterminated = "GET /";
  for (int i = 0; i < 8000; i++) {
    unterminated += 'a';
  }
  int status = get_status_code(http_raw(unterminated, 12000, false));
  if (status != 414) {
    report("long_line", false, status < 0 ? "no response to unterminated request line" : "unexpected status for request line");
    return;
  }

  // Oversized header line: must be answered 431.
  String bigHeader = "GET /string HTTP/1.1\r\nHost: x\r\nX-Pad: ";
  for (int i = 0; i < 8000; i++) {
    bigHeader += 'p';
  }
  bigHeader += "\r\nConnection: close\r\n\r\n";
  int header_status = get_status_code(http_raw(bigHeader, 12000, false));
  report("long_line", header_status == 431, header_status < 0 ? "no response to oversized header" : "unexpected status for header");
}

// Drip-feed a request that is never completed, then report how long the server
// took to answer and what it answered. Returns the status code, or -1 if the
// server never replied while it was being fed.
static int dripAttack(const String &prologue, const String &drip, unsigned long dripIntervalMs, unsigned long giveUpMs, unsigned long *elapsedMs) {
  WiFiClient client;
  if (!client.connect(serverIP.c_str(), SERVER_PORT)) {
    return -2;
  }
  client.print(prologue);
  client.flush();

  String response;
  unsigned long start = millis();
  unsigned long lastDrip = millis();
  while (millis() - start < giveUpMs) {
    if (client.available()) {
      while (client.available()) {
        response += (char)client.read();
      }
      break;  // the server answered instead of staying blocked
    }
    if (!client.connected()) {
      break;
    }
    if (millis() - lastDrip >= dripIntervalMs) {
      client.print(drip);
      client.flush();
      lastDrip = millis();
    }
    delay(10);
  }
  *elapsedMs = millis() - start;
  client.stop();
  return response.length() ? get_status_code(response) : -1;
}

// A client that trickles bytes into a header line it never terminates must be
// dropped on a deadline, not kept alive one byte at a time. On a vulnerable
// build handleClient() stays inside the parser and nothing is answered.
// See https://github.com/espressif/arduino-esp32/issues/12788
void testSlowLine() {
  Serial.println("[CLIENT] Testing slow_line");
  unsigned long elapsed = 0;
  int status = dripAttack("GET /string HTTP/1.1\r\nHost: x\r\nUser-Agent: slow", "x", 1000, 20000, &elapsed);
  Serial.printf("[CLIENT] slow_line answered %d after %lu ms\n", status, elapsed);
  if (status < 0) {
    report("slow_line", false, "server never answered a stalled request line");
    return;
  }
  // The per-line deadline is 5 s; allow generous slack for scheduling.
  report("slow_line", elapsed < 15000, "answered but took too long");
}

// A client that keeps sending complete but tiny headers restarts the per-line
// deadline every time, so only a deadline covering the whole header phase stops
// it. The request is never completed, so the server must give up on its own.
void testSlowHeaders() {
  Serial.println("[CLIENT] Testing slow_headers");
  unsigned long elapsed = 0;
  int status = dripAttack("GET /string HTTP/1.1\r\nHost: x\r\n", "X-Pad: 1\r\n", 1000, 30000, &elapsed);
  Serial.printf("[CLIENT] slow_headers answered %d after %lu ms\n", status, elapsed);
  if (status < 0) {
    report("slow_headers", false, "server never answered a drip-fed header stream");
    return;
  }
  // The header-phase deadline is 10 s.
  report("slow_headers", elapsed < 25000, "answered but took too long");
}

// A regex route must still match a normal-length path.
void testRegexRoute() {
  Serial.println("[CLIENT] Testing regex_route");
  String body = get_body(http_raw("GET /users/12345 HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false));
  if (!body.equals("USER=12345")) {
    report("regex_route", false, body.c_str());
    return;
  }

  // Nested quantifiers must still match and capture normally.
  String nested = get_body(http_raw("GET /nested/aaa HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", TEST_TIMEOUT, false));
  bool ok = nested.equals("NESTED=aaa");
  report("regex_route", ok, ok ? nullptr : nested.c_str());
}

// Report 3: many separators must not crash the device via unbounded allocation.
// Written in chunks so the payload is not lost to a single giant String write.
void attackArgFlood() {
  WiFiClient client;
  if (!client.connect(serverIP.c_str(), SERVER_PORT)) {
    return;
  }
  const int n = 20000;
  client.print("POST /args HTTP/1.1\r\nHost: x\r\n");
  client.print("Content-Type: application/x-www-form-urlencoded\r\n");
  client.printf("Content-Length: %d\r\n", n);
  client.print("Connection: close\r\n\r\n");
  for (int i = 0; i < n; i++) {
    client.write('&');
  }
  client.flush();
  unsigned long start = millis();
  while (client.connected() && millis() - start < TEST_TIMEOUT) {
    if (client.available()) {
      while (client.available()) {
        client.read();
      }
      break;
    }
    delay(1);
  }
  client.stop();
}

// Report 4: a non-multipart POST to an upload route must not dereference a null
// upload object.
void attackUploadNullDeref() {
  String req = "POST /edit HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  http_raw(req, TEST_TIMEOUT, false);
}

// Report 7: a long path against a regex route with unbounded repetition must
// not exhaust the task stack.
void attackRegexStack() {
  String req = "GET /users/";
  for (int i = 0; i < 2000; i++) {
    req += '9';
  }
  req += " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
  http_raw(req, TEST_TIMEOUT, false);
}

// Report 7, second vector: a nested quantifier against a short input that
// cannot match. A recursive backtracking engine explores 2^30 paths here, which
// blocks the server task for roughly an hour; a bounded engine answers in
// milliseconds. The length limits do not help because the request is tiny.
void attackRegexBacktrack() {
  String req = "GET /nested/";
  for (int i = 0; i < 30; i++) {
    req += 'a';
  }
  req += "b HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
  http_raw(req, TEST_TIMEOUT, false);
}

// Report 1: a multipart body that ends immediately after the initial boundary
// must not spin the parser in an unbounded loop.
void attackMultipartEof() {
  String boundary = "AaB03x";
  String req = "POST /edit HTTP/1.1\r\nHost: x\r\n";
  req += "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n";
  req += "Content-Length: 100000\r\n";
  req += "Connection: close\r\n\r\n";
  req += "--" + boundary + "\r\n";  // initial boundary, then EOF
  http_raw(req, TEST_TIMEOUT, true);
}

// ------------------------- derived WebServer tests -------------------------
// The derived server on DERIVED_SERVER_PORT wraps the accepted socket and
// counts every byte written through client(). The test runner compares the
// response length printed here with the server's byte count.
void reportDerived(const char *name, bool ok, const String &response, const char *detail = nullptr) {
  Serial.printf("[CLIENT] RESULT %s len=%u\n", name, (unsigned)response.length());
  report(name, ok, detail);
}

void runDerivedTest(const char *name, const char *path, const char *expectedBody, bool exact) {
  String response = http_get(DERIVED_SERVER_PORT, path);
  String body = get_body(response);
  int status = get_status_code(response);

  if (response.length() == 0) {
    reportDerived(name, false, response, "no response");
  } else if (status != 200) {
    reportDerived(name, false, response, "unexpected status");
  } else if (exact ? !body.equals(expectedBody) : body.indexOf(expectedBody) < 0) {
    reportDerived(name, false, response, "body mismatch");
  } else {
    reportDerived(name, true, response);
  }
}

void testDerivedPlain() {
  runDerivedTest("derived_plain", "/plain", "PLAIN", true);
}

void testDerivedSendp() {
  runDerivedTest("derived_sendp", "/sendp", "SENDP", true);
}

void testDerivedChunked() {
  runDerivedTest("derived_chunked", "/chunked", "6\r\nCHUNK1\r\n6\r\nCHUNK2\r\n0\r\n\r\n", false);
}

void testDerivedStreamfile() {
  runDerivedTest("derived_streamfile", "/streamfile", test_body, true);
}

void testDerivedSendstream() {
  runDerivedTest("derived_sendstream", "/sendstream", test_body, true);
}

void testDerivedSendcontent() {
  runDerivedTest("derived_sendcontent", "/sendcontent", "9\r\nCHUNKBODY\r\n0\r\n\r\n", false);
}

// ------------------------- SSE regression tests (PR #13089) -------------------------

// Open a persistent SSE connection, verify headers, and count data events.
// Outputs: HTTP status, whether Content-Type is text/event-stream, events seen.
// Only lines starting with eventTag are counted, so a test can require events
// from a specific pump. Returns false if the socket could not be connected.
bool sse_get(uint16_t port, const char *path, int minEvents, unsigned long timeoutMs, int &status, bool &eventStream, int &events, const char *eventTag) {
  status = -1;
  eventStream = false;
  events = 0;
  WiFiClient sock;
  if (!sock.connect(serverIP.c_str(), port)) {
    return false;
  }
  sock.printf("GET %s HTTP/1.1\r\nHost: %s\r\nAccept: text/event-stream\r\n\r\n", path, serverIP.c_str());

  String headers;
  unsigned long start = millis();
  while (headers.indexOf("\r\n\r\n") < 0 && (millis() - start < timeoutMs)) {
    while (sock.available()) {
      headers += (char)sock.read();
    }
    if (!sock.connected() && !sock.available()) {
      break;
    }
    delay(1);
  }
  int idx = headers.indexOf(' ');
  status = idx < 0 ? -1 : headers.substring(idx + 1).toInt();
  eventStream = headers.indexOf("text/event-stream") >= 0;

  String line;
  start = millis();
  while (events < minEvents && (millis() - start < timeoutMs)) {
    while (sock.available()) {
      char c = (char)sock.read();
      line += c;
      if (c == '\n') {
        if (line.startsWith(eventTag)) {
          events++;
        }
        line = "";
        start = millis();
      }
    }
    if (!sock.connected() && !sock.available()) {
      break;
    }
    delay(1);
  }
  sock.stop();
  return true;
}

// Count further data events on an already-open SSE socket.
int sse_wait_events(WiFiClient &sock, int target, unsigned long timeoutMs) {
  int events = 0;
  String line;
  unsigned long start = millis();
  while (events < target && (millis() - start < timeoutMs)) {
    while (sock.available()) {
      char c = (char)sock.read();
      line += c;
      if (c == '\n') {
        if (line.startsWith("data:")) {
          events++;
        }
        line = "";
        start = millis();
      }
    }
    if (!sock.connected() && !sock.available()) {
      break;
    }
    delay(1);
  }
  return events;
}

void testSseHold() {
  int status = -1;
  bool eventStream = false;
  int events = 0;
  sse_get(SERVER_PORT, "/sse", 2, 10000, status, eventStream, events, "data:");
  char detail[64];
  snprintf(detail, sizeof(detail), "status=%d event_stream=%d events=%d", status, (int)eventStream, events);
  report("sse_hold", status == 200 && eventStream && events >= 2, detail);
}

void testSseRecovery() {
  // Each case boots a fresh server, so open and close /sse here first, the same
  // way testSseHold() does. Recovery is only meaningful after an SSE client.
  int status = -1;
  bool eventStream = false;
  int events = 0;
  sse_get(SERVER_PORT, "/sse", 2, 10000, status, eventStream, events, "data:");
  bool sseOk = status == 200 && eventStream && events >= 2;
  delay(SETTLE_MS);
  String body = get_body(http_get("/string"));
  char detail[96];
  snprintf(detail, sizeof(detail), "sse status=%d event_stream=%d events=%d body=%s", status, (int)eventStream, events, body.c_str());
  report("sse_recovery", sseOk && body == "OK", detail);
}

void testSseCopyWrite() {
  // 4.0 API: the flag is server-owned (enableSSE). Events pushed through a
  // saved copy must flow while the server holds the stream. Only "data: copy"
  // lines count, so main-pump events cannot mask a broken copy path.
  int status = -1;
  bool eventStream = false;
  int events = 0;
  sse_get(SERVER_PORT, "/ssecopywrite", 2, 10000, status, eventStream, events, "data: copy");
  delay(SETTLE_MS);
  char detail[64];
  snprintf(detail, sizeof(detail), "status=%d event_stream=%d events=%d", status, (int)eventStream, events);
  report("sse_copy_write", status == 200 && eventStream && events >= 2, detail);
}

void testSseCopyPush() {
  // The /ssecopy handler keeps only a copy of the client without setSSE, so
  // the server closes its side. Pushes through the surviving copy must keep
  // flowing, even across intervening normal requests (new accepts/teardowns).
  WiFiClient sse;
  bool ok = false;
  char detail[64] = "";
  if (!sse.connect(serverIP.c_str(), SERVER_PORT)) {
    snprintf(detail, sizeof(detail), "connect failed");
    report("sse_copy_push", false, detail);
    return;
  }
  sse.printf("GET /ssecopy HTTP/1.1\r\nHost: %s\r\nAccept: text/event-stream\r\n\r\n", serverIP.c_str());
  if (sse_wait_events(sse, 1, 6000) < 1) {
    snprintf(detail, sizeof(detail), "no first event");
    sse.stop();
    report("sse_copy_push", false, detail);
    return;
  }
  for (int i = 0; i < 2; i++) {
    if (get_body(http_get("/string")) != "OK") {
      snprintf(detail, sizeof(detail), "interleaved request %d failed", i);
      sse.stop();
      report("sse_copy_push", false, detail);
      return;
    }
    delay(200);
  }
  int rest = sse_wait_events(sse, 2, 8000);
  sse.stop();
  snprintf(detail, sizeof(detail), "events_after_interleave=%d", rest);
  ok = rest >= 2;
  report("sse_copy_push", ok, ok ? nullptr : detail);
}

void testSseLegacy() {
  // Deprecated pre-4.0 API: server.client().setSSE(true) must hold the stream
  // exactly like server.enableSSE(). Pushes go out through the main pump,
  // which also proves server.isSSE() sees the legacy marker.
  int status = -1;
  bool eventStream = false;
  int events = 0;
  sse_get(SERVER_PORT, "/sselegacy", 2, 10000, status, eventStream, events, "data:");
  delay(SETTLE_MS);
  char detail[64];
  snprintf(detail, sizeof(detail), "status=%d event_stream=%d events=%d", status, (int)eventStream, events);
  report("sse_legacy", status == 200 && eventStream && events >= 2, detail);
}

static bool connectToTestAP() {
  if (!WiFi.STA.begin()) {
    Serial.println("[CLIENT] WiFi setup failed: could not start STA");
    return false;
  }

  // The host's "Server started" marker says nothing about whether this
  // station can see the AP yet. Wait for a beacon before attempting to join.
  const unsigned long scan_start = millis();
  bool found = false;
  do {
    const int count = WiFi.scanNetworks(false, false, false, 200);
    if (count < 0) {
      Serial.printf("[CLIENT] WiFi setup failed: scan returned %d\n", count);
      return false;
    }
    for (int i = 0; i < count; ++i) {
      if (WiFi.SSID(i) == ssid) {
        found = true;
        Serial.printf("[CLIENT] AP visible: channel=%" PRId32 " RSSI=%" PRId32 " dBm\n", (int32_t)WiFi.channel(i), (int32_t)WiFi.RSSI(i));
        break;
      }
    }
    WiFi.scanDelete();
  } while (!found && millis() - scan_start < 12000);

  if (!found) {
    Serial.println("[CLIENT] WiFi setup failed: test AP not visible");
    return false;
  }

  static std::atomic<uint8_t> disconnect_reason{0};
  const WiFiEventId_t event = WiFi.onEvent(
    [](WiFiEvent_t, WiFiEventInfo_t info) {
      disconnect_reason.store(info.wifi_sta_disconnected.reason);
    },
    ARDUINO_EVENT_WIFI_STA_DISCONNECTED
  );
  const bool started = WiFi.STA.connect(ssid, password);
  const unsigned long connect_start = millis();
  while (started && WiFi.STA.status() != WL_CONNECTED && millis() - connect_start < 10000) {
    delay(100);
  }
  WiFi.removeEvent(event);
  if (WiFi.STA.status() != WL_CONNECTED) {
    Serial.printf(
      "[CLIENT] WiFi setup failed: started=%d status=%d associated=%d reason=%u\n", started, WiFi.STA.status(), WiFi.STA.connected(), disconnect_reason.load()
    );
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// test_selector cases
// ---------------------------------------------------------------------------

void onName(const char *id) {
  if (id != nullptr && id[0] != '\0') {
    ssid = id;
    password = String("PW_") + id;
  }
}

static void disconnectSta() {
  WiFi.STA.disconnect(true);
}

TestSelectorStatus onReset() {
  disconnectSta();
  passCount = 0;
  failCount = 0;
  serverIP = "";
  return TEST_SELECTOR_PASS;
}

// Waits for SERVER_IP, joins the SoftAP, runs one case, then waits for CASE_DONE.
static TestSelectorStatus runClientCase(void (*caseFn)()) {
  passCount = 0;
  failCount = 0;

  char ipBuf[32] = {0};
  IPAddress parsed;
  if (!testSelectorWaitCmd("SERVER_IP=", ipBuf, sizeof(ipBuf), 30000) || !parsed.fromString(ipBuf)) {
    Serial.println("[CLIENT] WiFi setup failed: invalid SERVER_IP");
    testSelectorWaitDone(30000);
    return TEST_SELECTOR_FAIL;
  }
  serverIP = ipBuf;

  if (WiFi.STA.status() == WL_CONNECTED) {
    WiFi.STA.disconnect();
  }
  if (!connectToTestAP()) {
    // connectToTestAP() already printed the failure reason.
    testSelectorWaitDone(30000);
    disconnectSta();
    return TEST_SELECTOR_FAIL;
  }
  configureClientDns();
  Serial.printf("[CLIENT] Connected IP=%s\n", WiFi.STA.localIP().toString().c_str());

  caseFn();
  bool ok = passCount > 0 && failCount == 0;

  // Stay connected until the host finishes the case so the server keeps its client.
  if (!testSelectorWaitDone(30000)) {
    Serial.println("[CLIENT] Timed out waiting for CASE_DONE");
    ok = false;
  }
  disconnectSta();
  return ok ? TEST_SELECTOR_PASS : TEST_SELECTOR_FAIL;
}

#define CLIENT_CASE(wrapper, fn) \
  static TestSelectorStatus wrapper(const char *args) { \
    (void)args; \
    return runClientCase(fn); \
  }

CLIENT_CASE(caseStreamText, testStreamText)
CLIENT_CASE(caseStreamBinary, testStreamBinary)
CLIENT_CASE(caseStreamExplicitLen, testStreamExplicitLen)
CLIENT_CASE(caseStreamEmpty, testStreamEmpty)
CLIENT_CASE(caseString, testStringSend)
CLIENT_CASE(caseDerivedPlain, testDerivedPlain)
CLIENT_CASE(caseDerivedSendp, testDerivedSendp)
CLIENT_CASE(caseDerivedChunked, testDerivedChunked)
CLIENT_CASE(caseDerivedStreamfile, testDerivedStreamfile)
CLIENT_CASE(caseDerivedSendstream, testDerivedSendstream)
CLIENT_CASE(caseDerivedSendcontent, testDerivedSendcontent)
CLIENT_CASE(caseSseHold, testSseHold)
CLIENT_CASE(caseSseRecovery, testSseRecovery)
CLIENT_CASE(caseSseCopyPush, testSseCopyPush)
CLIENT_CASE(caseSseCopyWrite, testSseCopyWrite)
CLIENT_CASE(caseSseLegacy, testSseLegacy)
CLIENT_CASE(caseHttpclientRedirects, testHttpClientRedirects)
CLIENT_CASE(caseHttpclientCookieDomain, testHttpClientCookieDomain)
CLIENT_CASE(caseHttpclientCookieParser, testHttpClientCookieParser)
CLIENT_CASE(caseAuthBypass, testAuthBypass)
CLIENT_CASE(caseDigestAuth, testDigestAuth)
CLIENT_CASE(caseDigestAuthEdges, testDigestAuthEdges)
CLIENT_CASE(casePathTraversal, testPathTraversal)
CLIENT_CASE(caseHeaderInjection, testHeaderInjection)
CLIENT_CASE(caseStaticRoot, testStaticRootMapping)
CLIENT_CASE(caseRawBody, testRawBody)
CLIENT_CASE(caseManyArgs, testManyArgs)
CLIENT_CASE(casePostContentLength, testPostContentLength)
CLIENT_CASE(caseLongUri, testLongUri)
CLIENT_CASE(caseLongLine, testLongLine)
CLIENT_CASE(caseRegexRoute, testRegexRoute)
CLIENT_CASE(caseSlowLine, testSlowLine)
CLIENT_CASE(caseSlowHeaders, testSlowHeaders)
CLIENT_CASE(caseUploadNullDeref, testUploadNullDeref)
CLIENT_CASE(caseArgPoison, testArgPoison)
CLIENT_CASE(caseArgFlood, testArgFlood)
CLIENT_CASE(caseRegexStack, testRegexStack)
CLIENT_CASE(caseRegexBacktrack, testRegexBacktrack)
CLIENT_CASE(caseMultipartEof, testMultipartEof)

static const TestSelectorCase kTestCases[] = {
  {"stream_text", caseStreamText},
  {"stream_binary", caseStreamBinary},
  {"stream_explicit_len", caseStreamExplicitLen},
  {"stream_empty", caseStreamEmpty},
  {"string", caseString},
  {"derived_plain", caseDerivedPlain},
  {"derived_sendp", caseDerivedSendp},
  {"derived_chunked", caseDerivedChunked},
  {"derived_streamfile", caseDerivedStreamfile},
  {"derived_sendstream", caseDerivedSendstream},
  {"derived_sendcontent", caseDerivedSendcontent},
  {"sse_hold", caseSseHold},
  {"sse_recovery", caseSseRecovery},
  {"sse_copy_push", caseSseCopyPush},
  {"sse_copy_write", caseSseCopyWrite},
  {"sse_legacy", caseSseLegacy},
  {"httpclient_redirects", caseHttpclientRedirects},
  {"httpclient_cookie_domain", caseHttpclientCookieDomain},
  {"httpclient_cookie_parser", caseHttpclientCookieParser},
  {"auth_bypass", caseAuthBypass},
  {"digest_auth", caseDigestAuth},
  {"digest_auth_edges", caseDigestAuthEdges},
  {"path_traversal", casePathTraversal},
  {"header_injection", caseHeaderInjection},
  {"static_root", caseStaticRoot},
  {"raw_body", caseRawBody},
  {"many_args", caseManyArgs},
  {"post_content_length", casePostContentLength},
  {"long_uri", caseLongUri},
  {"long_line", caseLongLine},
  {"regex_route", caseRegexRoute},
  {"slow_line", caseSlowLine},
  {"slow_headers", caseSlowHeaders},
  {"upload_null_deref", caseUploadNullDeref},
  {"arg_poison", caseArgPoison},
  {"arg_flood", caseArgFlood},
  {"regex_stack", caseRegexStack},
  {"regex_backtrack", caseRegexBacktrack},
  {"multipart_eof", caseMultipartEof},
};

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }
  testSelectorPrintReady("client", CONFIG_IDF_TARGET, "none", "", "");
}

void loop() {
  testSelectorPoll("CLIENT", kTestCases, sizeof(kTestCases) / sizeof(kTestCases[0]), onName, onReset);
}

/*
 * Networking Validation Test
 *
 * Covers: NetworkClient TCP (connect, send/receive, timeout, large payload),
 *         NetworkUDP (unicast send/receive, multi-packet, remote info),
 *         NetworkServer (accept, echo),
 *         DNS resolution (hostByName),
 *         DNSServer (captive portal),
 *         ESPmDNS (hostname, service registration, query),
 *         HTTPClient stream uploads with short reads and writes.
 *
 * WiFi credentials are received from the Python test driver via serial.
 */

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <esp_netif.h>
#include <NetworkClient.h>
#include <NetworkUdp.h>
#include <NetworkServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <lwip/dns.h>
#include <lwip/ip_addr.h>
#include <lwip/sys.h>
#include <lwip/udp.h>
#include <sys/time.h>
#include <unistd.h>
#include <string.h>
#include <unity.h>

#define WIFI_TIMEOUT_MS 15000

#if defined(CONFIG_LWIP_NETIF_LOOPBACK) && CONFIG_LWIP_NETIF_LOOPBACK
#define NETWORKING_HAS_LWIP_LOOPBACK 1
#else
#define NETWORKING_HAS_LWIP_LOOPBACK 0
#endif

#if defined(LWIP_IPV6) && LWIP_IPV6
#define NETWORKING_HAS_LWIP_IPV6 1
#else
#define NETWORKING_HAS_LWIP_IPV6 0
#endif

static String wifi_ssid;
static String wifi_pass;
static NetworkUDP udpLoopbackSender;
static int udpLoopbackReceiverFd = -1;

class ShortReadStream : public Stream {
  const char *_data;
  size_t _length;
  size_t _position = 0;
  size_t _readLimit;

public:
  ShortReadStream(const char *data, size_t readLimit) : _data(data), _length(strlen(data)), _readLimit(readLimit) {}

  using Stream::readBytes;

  int available() override {
    return _length - _position;
  }

  int read() override {
    return available() ? (uint8_t)_data[_position++] : -1;
  }

  int peek() override {
    return available() ? (uint8_t)_data[_position] : -1;
  }

  size_t readBytes(uint8_t *buffer, size_t length) override {
    // Advertise the remaining data, but return only part of each requested read.
    if (length > _readLimit) {
      length = _readLimit;
    }
    if (length > _length - _position) {
      length = _length - _position;
    }
    memcpy(buffer, _data + _position, length);
    _position += length;
    return length;
  }

  size_t write(uint8_t) override {
    return 0;
  }
};

class UploadClient : public NetworkClient {
  static constexpr const char *response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  size_t _responsePosition = 0;
  size_t _writeLimit;

public:
  String requestHeaders;
  String requestBody;

  UploadClient(size_t writeLimit = 0) : _writeLimit(writeLimit) {}

  using NetworkClient::connect;
  using NetworkClient::write;

  int connect(const char *host, uint16_t port, int32_t timeout) override {
    (void)host;
    (void)port;
    (void)timeout;
    _connected = true;
    return 1;
  }

  uint8_t connected() override {
    return _connected;
  }

  void stop() override {
    _connected = false;
  }

  int available() override {
    return _connected && requestHeaders.length() ? strlen(response) - _responsePosition : 0;
  }

  int peek() override {
    return available() ? response[_responsePosition] : -1;
  }

  int read() override {
    return available() ? response[_responsePosition++] : -1;
  }

  int read(uint8_t *buffer, size_t size) override {
    size_t count = 0;
    while (count < size && available()) {
      buffer[count++] = read();
    }
    return count;
  }

  size_t write(const uint8_t *buffer, size_t size) override {
    // HTTPClient sends the headers in one write; limit only payload writes.
    if (!requestHeaders.length()) {
      requestHeaders.concat((const char *)buffer, size);
      return size;
    }
    if (_writeLimit && size > _writeLimit) {
      size = _writeLimit;
    }
    requestBody.concat((const char *)buffer, size);
    return size;
  }
};

void setUp(void) {}
void tearDown(void) {
  udpLoopbackSender.stop();
  if (udpLoopbackReceiverFd >= 0) {
    close(udpLoopbackReceiverFd);
    udpLoopbackReceiverFd = -1;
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

// ==================== DNS Resolution ====================

// build_opt.h redirects NetworkManager's calls here. Fail one dispatch from
// the test task and let ESP-NETIF handle the retry and all other calls.
#undef esp_netif_tcpip_exec
extern "C" esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *ctx);
static TaskHandle_t failDnsDispatchTask = nullptr;

extern "C" esp_err_t networking_test_tcpip_exec(esp_netif_callback_fn fn, void *ctx) {
  if (xTaskGetCurrentTaskHandle() == failDnsDispatchTask) {
    failDnsDispatchTask = nullptr;
    return ESP_ERR_NO_MEM;
  }
  return esp_netif_tcpip_exec(fn, ctx);
}

// Regression for #13055: NetworkManager::hostByName() clears the DNS cache
// when the interface address state changes. Check the callback context even
// on builds where lwIP's thread-safety assertions are disabled.
static volatile bool dnsClearCacheCallbackRan = false;
static volatile bool dnsClearCacheInContext = false;

static void dnsClearCacheCallback(const char *name, const ip_addr_t *ipaddr, void *arg) {
  (void)name;
  (void)arg;
  dnsClearCacheCallbackRan = ipaddr == nullptr;
  dnsClearCacheInContext = sys_thread_tcpip(LWIP_CORE_LOCK_QUERY_HOLDER);
  if (!dnsClearCacheInContext) {
    return;
  }
  // Exercise the same UDP allocation as the SNTP callback.
  struct udp_pcb *pcb = udp_new_ip_type(IPADDR_TYPE_ANY);
  if (pcb != nullptr) {
    udp_remove(pcb);
  }
}

static esp_err_t restoreDnsServers(void *arg) {
  auto *saved = static_cast<ip_addr_t *>(arg);
  for (int i = 0; i < DNS_MAX_SERVERS; i++) {
    dns_setserver(i, &saved[i]);
  }
  return ESP_OK;
}

static esp_err_t startPendingDnsLookup(void *arg) {
  auto *saved = static_cast<ip_addr_t *>(arg);
  ip_addr_t blackhole;
  IP_ADDR4(&blackhole, 192, 0, 2, 1);
  for (int i = 0; i < DNS_MAX_SERVERS; i++) {
    ip_addr_copy(saved[i], *dns_getserver(i));
    dns_setserver(i, &blackhole);
  }

  ip_addr_t address;
  if (dns_gethostbyname("pending.invalid", &address, dnsClearCacheCallback, nullptr) != ERR_INPROGRESS) {
    restoreDnsServers(saved);
    return ESP_FAIL;
  }
  return ESP_OK;
}

void test_dns_clear_cache_tcpip_lock(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  unsigned long start = millis();
  while ((uint32_t)WiFi.localIP() == 0 && millis() - start < 5000) {
    delay(50);
  }
  TEST_ASSERT_NOT_EQUAL_MESSAGE(0, (uint32_t)WiFi.localIP(), "WiFi has no IP address");

  ip_addr_t saved[DNS_MAX_SERVERS];
  dnsClearCacheCallbackRan = false;
  dnsClearCacheInContext = false;
  TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, esp_netif_tcpip_exec(startPendingDnsLookup, saved), "DNS lookup did not stay pending");

  // The first hostByName() after the interface gets an IP changes the cached
  // IPv4 state and clears the DNS cache. Use an over-long hostname so the
  // following lookup is rejected without another DNS query.
  char invalidHost[DNS_MAX_NAME_LENGTH + 8];
  memset(invalidHost, 'a', sizeof(invalidHost) - 1);
  invalidHost[sizeof(invalidHost) - 1] = '\0';

  IPAddress result;
  failDnsDispatchTask = xTaskGetCurrentTaskHandle();
  int failed = Network.hostByName(invalidHost, result);
  failDnsDispatchTask = nullptr;

  // With the same address state, the next call must retry the clear.
  const bool wasPending = !dnsClearCacheCallbackRan;
  int ret = Network.hostByName(invalidHost, result);
  const bool cleared = wasPending && dnsClearCacheCallbackRan;

  TEST_ASSERT_EQUAL(ESP_OK, esp_netif_tcpip_exec(restoreDnsServers, saved));

  TEST_ASSERT_EQUAL_MESSAGE(ERR_IF, failed, "Lookup did not report the failed DNS cache clear");
  TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(0, ret, "invalid hostname unexpectedly resolved");
  TEST_ASSERT_TRUE_MESSAGE(cleared, "DNS cache clear did not invoke the pending callback");
  TEST_ASSERT_TRUE_MESSAGE(dnsClearCacheInContext, "DNS callback ran outside the TCP/IP context");
}

void test_dns_resolve(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  IPAddress resolved;
  int ret = Network.hostByName("pool.ntp.org", resolved);
  TEST_ASSERT_EQUAL_MESSAGE(1, ret, "DNS resolution failed for pool.ntp.org");
  TEST_ASSERT_NOT_EQUAL(0, (uint32_t)resolved);
}

void test_dns_resolve_invalid(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  IPAddress resolved;
  int ret = Network.hostByName("this.domain.does.not.exist.invalid", resolved);
  TEST_ASSERT_LESS_OR_EQUAL(0, ret);
}

// ==================== TCP Client ====================

void test_tcp_connect(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  NetworkClient client;
  TEST_ASSERT_TRUE_MESSAGE(client.connect("example.com", 80), "TCP connect failed");
  TEST_ASSERT_TRUE(client.connected());
  client.stop();
}

void test_tcp_send_receive(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkServer server(8891);
  server.begin();

  NetworkClient client;
  TEST_ASSERT_TRUE_MESSAGE(client.connect(IPAddress(127, 0, 0, 1), 8891), "TCP connect failed");

  NetworkClient remote = server.accept();
  TEST_ASSERT_TRUE_MESSAGE((bool)remote, "Server accept failed");

  const char *msg = "SEND_RECEIVE_TEST";
  client.print(msg);
  delay(50);

  String received = remote.readString();
  TEST_ASSERT_TRUE(received.indexOf(msg) >= 0);

  const char *reply = "SEND_RECEIVE_REPLY";
  remote.print(reply);
  remote.stop();

  unsigned long start = millis();
  while (!client.available() && millis() - start < 5000) {
    delay(10);
  }
  TEST_ASSERT_TRUE(client.available());

  String response = client.readString();
  TEST_ASSERT_TRUE(response.indexOf(reply) >= 0);

  client.stop();
  server.end();
}

void test_tcp_timeout(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  NetworkClient client;
  client.setTimeout(2);
  bool connected = client.connect("192.0.2.1", 12345);
  TEST_ASSERT_FALSE(connected);
}

void test_tcp_large_payload(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  const size_t PAYLOAD_SIZE = 2048;
  NetworkServer server(8890);
  server.begin();

  NetworkClient client;
  TEST_ASSERT_TRUE_MESSAGE(client.connect(IPAddress(127, 0, 0, 1), 8890), "TCP connect failed");

  NetworkClient remote = server.accept();
  TEST_ASSERT_TRUE_MESSAGE((bool)remote, "Server accept failed");

  uint8_t buf[64];
  memset(buf, 0xAA, sizeof(buf));
  size_t sent = 0;
  while (sent < PAYLOAD_SIZE) {
    size_t chunk = min(sizeof(buf), PAYLOAD_SIZE - sent);
    remote.write(buf, chunk);
    sent += chunk;
  }
  remote.stop();

  unsigned long start = millis();
  size_t totalRead = 0;
  while (millis() - start < 10000) {
    while (client.available()) {
      client.read();
      totalRead++;
    }
    if (!client.connected() && !client.available()) {
      break;
    }
    delay(10);
  }
  TEST_ASSERT_GREATER_OR_EQUAL(PAYLOAD_SIZE, totalRead);

  client.stop();
  server.end();
}

// ==================== TCP Server ====================

void test_tcp_server_echo(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkServer server(8888);
  server.begin();

  NetworkClient local_client;
  TEST_ASSERT_TRUE(local_client.connect(IPAddress(127, 0, 0, 1), 8888));

  NetworkClient remote = server.accept();
  TEST_ASSERT_TRUE(remote);

  const char *msg = "PING_ECHO_TEST";
  local_client.print(msg);
  delay(100);

  String data = remote.readString();
  TEST_ASSERT_TRUE(data.indexOf(msg) >= 0);

  // Echo back
  remote.print(data);
  delay(100);
  String echo = local_client.readString();
  TEST_ASSERT_TRUE(echo.indexOf(msg) >= 0);

  remote.stop();
  local_client.stop();
  server.end();
}

// ==================== HTTPClient Stream Upload ====================

static void check_http_stream_upload(size_t readLimit, size_t writeLimit, size_t uploadSize = 8) {
  const char *data = "abcdefghij";
  ShortReadStream stream(data, readLimit);
  UploadClient client(writeLimit);
  HTTPClient http;

  TEST_ASSERT_TRUE(http.begin(client, "http://upload.invalid/"));
  int code = http.sendRequest("POST", &stream, uploadSize);
  http.end();

  TEST_ASSERT_EQUAL(HTTP_CODE_OK, code);
  TEST_ASSERT_EQUAL(uploadSize, client.requestBody.length());
  TEST_ASSERT_EQUAL_MEMORY(data, client.requestBody.c_str(), uploadSize);
  TEST_ASSERT_EQUAL(strlen(data) - uploadSize, stream.available());
  String contentLength = String("Content-Length: ") + uploadSize + "\r\n";
  TEST_ASSERT_TRUE(client.requestHeaders.indexOf(contentLength) >= 0);
}

void test_http_stream_full_read(void) {
  check_http_stream_upload(8, 0);
}

void test_http_stream_short_read(void) {
  check_http_stream_upload(4, 0);
}

void test_http_stream_short_read_short_write(void) {
  check_http_stream_upload(4, 2);
}

void test_http_stream_full_read_short_write(void) {
  check_http_stream_upload(8, 4);
}

void test_http_stream_content_length_limit(void) {
  check_http_stream_upload(3, 0, 5);
}

void test_http_stream_failed_retry(void) {
  ShortReadStream stream("abcdefgh", 4);
  UploadClient client(1);
  HTTPClient http;

  TEST_ASSERT_TRUE(http.begin(client, "http://upload.invalid/"));
  int code = http.sendRequest("POST", &stream, 8);
  http.end();

  TEST_ASSERT_EQUAL(HTTPC_ERROR_SEND_PAYLOAD_FAILED, code);
  TEST_ASSERT_EQUAL_STRING("ab", client.requestBody.c_str());
}

// ==================== UDP ====================

void test_udp_write_before_begin(void) {
  NetworkUDP udp;
  const uint8_t data[] = {0x01, 0x02, 0x03};

  TEST_ASSERT_EQUAL(0, udp.write(data[0]));
  TEST_ASSERT_EQUAL(0, udp.write(data, sizeof(data)));
  TEST_ASSERT_EQUAL(0, udp.write(data, 0));
}

void test_udp_write_after_stop(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkUDP udp;
  const uint8_t data[] = {0x01, 0x02, 0x03};

  TEST_ASSERT_TRUE(udp.beginPacket(IPAddress(127, 0, 0, 1), 9999));
  TEST_ASSERT_EQUAL(sizeof(data), udp.write(data, sizeof(data)));
  TEST_ASSERT_EQUAL(0, udp.write(data, 0));
  udp.stop();

  TEST_ASSERT_EQUAL(0, udp.write(data[0]));
  TEST_ASSERT_EQUAL(0, udp.write(data, sizeof(data)));
}

void test_udp_send_receive(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkUDP udpServer;
  TEST_ASSERT_TRUE(udpServer.begin(9999));

  NetworkUDP udpClient;
  TEST_ASSERT_TRUE(udpClient.begin(0));

  udpClient.beginPacket(IPAddress(127, 0, 0, 1), 9999);
  udpClient.print("HELLO_UDP");
  udpClient.endPacket();

  unsigned long start = millis();
  int packetSize = 0;
  while (packetSize == 0 && millis() - start < 3000) {
    packetSize = udpServer.parsePacket();
    delay(10);
  }
  TEST_ASSERT_GREATER_THAN(0, packetSize);

  char buf[32] = {0};
  int len = udpServer.read(buf, sizeof(buf) - 1);
  TEST_ASSERT_GREATER_THAN(0, len);
  TEST_ASSERT_EQUAL_STRING("HELLO_UDP", buf);

  udpServer.stop();
  udpClient.stop();
}

void test_udp_multi_packet(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkUDP receiver;
  TEST_ASSERT_TRUE(receiver.begin(9990));

  NetworkUDP sender;
  sender.begin(0);

  const int NUM_PACKETS = 5;
  for (int i = 0; i < NUM_PACKETS; i++) {
    sender.beginPacket(IPAddress(127, 0, 0, 1), 9990);
    sender.printf("PKT%d", i);
    sender.endPacket();
    delay(20);
  }

  int received = 0;
  unsigned long start = millis();
  while (received < NUM_PACKETS && millis() - start < 3000) {
    if (receiver.parsePacket() > 0) {
      char buf[16] = {0};
      receiver.read(buf, sizeof(buf) - 1);
      received++;
    }
    delay(10);
  }
  TEST_ASSERT_GREATER_OR_EQUAL(NUM_PACKETS - 1, received);

  receiver.stop();
  sender.stop();
}

void test_udp_remote_info(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  NetworkUDP receiver;
  TEST_ASSERT_TRUE(receiver.begin(9998));

  NetworkUDP sender;
  sender.begin(9997);
  sender.beginPacket(IPAddress(127, 0, 0, 1), 9998);
  sender.print("INFO");
  sender.endPacket();

  unsigned long start = millis();
  while (receiver.parsePacket() == 0 && millis() - start < 3000) {
    delay(10);
  }

  IPAddress remoteIP = receiver.remoteIP();
  TEST_ASSERT_EQUAL((uint32_t)IPAddress(127, 0, 0, 1), (uint32_t)remoteIP);
  TEST_ASSERT_EQUAL(9997, receiver.remotePort());

  receiver.stop();
  sender.stop();
}

// Verify lazy socket creation and socket-family changes after stop().
#if NETWORKING_HAS_LWIP_LOOPBACK
static uint16_t udp_loopback_socket_port(const sockaddr_storage &address) {
#if NETWORKING_HAS_LWIP_IPV6
  if (address.ss_family == AF_INET6) {
    return ntohs(reinterpret_cast<const sockaddr_in6 *>(&address)->sin6_port);
  }
#endif
  return ntohs(reinterpret_cast<const sockaddr_in *>(&address)->sin_port);
}

static void check_udp_loopback(int family, bool bindSender) {
  udpLoopbackReceiverFd = socket(family, SOCK_DGRAM, 0);
  TEST_ASSERT_GREATER_OR_EQUAL(0, udpLoopbackReceiverFd);

  sockaddr_storage address = {};
  socklen_t addressLength = sizeof(sockaddr_in);
  IPAddress destination;
  if (family == AF_INET) {
    auto *addr = reinterpret_cast<sockaddr_in *>(&address);
    addr->sin_family = AF_INET;
    addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addressLength = sizeof(*addr);
    destination = IPAddress(127, 0, 0, 1);
  }
#if NETWORKING_HAS_LWIP_IPV6
  else {
    auto *addr = reinterpret_cast<sockaddr_in6 *>(&address);
    addr->sin6_family = AF_INET6;
    TEST_ASSERT_EQUAL(1, inet_pton(AF_INET6, "::1", &addr->sin6_addr));
    addressLength = sizeof(*addr);
    destination = IPAddress(IPv6, reinterpret_cast<const uint8_t *>(&addr->sin6_addr));
  }
#endif

  TEST_ASSERT_EQUAL(0, bind(udpLoopbackReceiverFd, reinterpret_cast<sockaddr *>(&address), addressLength));
  TEST_ASSERT_EQUAL(0, getsockname(udpLoopbackReceiverFd, reinterpret_cast<sockaddr *>(&address), &addressLength));
  uint16_t port = udp_loopback_socket_port(address);
  TEST_ASSERT_NOT_EQUAL(0, port);

  timeval timeout = {3, 0};
  TEST_ASSERT_EQUAL(0, setsockopt(udpLoopbackReceiverFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));

  if (bindSender) {
    TEST_ASSERT_EQUAL(1, udpLoopbackSender.begin(destination, 0));
  }

  uint16_t firstSourcePort = 0;
  for (uint8_t i = 0; i < 2; i++) {
    const uint8_t payload[] = {'U', 'D', 'P', 0, i};
    TEST_ASSERT_EQUAL(1, udpLoopbackSender.beginPacket(destination, port));
    TEST_ASSERT_EQUAL(sizeof(payload), udpLoopbackSender.write(payload, sizeof(payload)));
    TEST_ASSERT_EQUAL(1, udpLoopbackSender.endPacket());

    uint8_t received[sizeof(payload) + 1] = {};
    sockaddr_storage source = {};
    socklen_t sourceLength = sizeof(source);
    int count = recvfrom(udpLoopbackReceiverFd, received, sizeof(received), 0, reinterpret_cast<sockaddr *>(&source), &sourceLength);
    TEST_ASSERT_EQUAL(sizeof(payload), count);
    TEST_ASSERT_EQUAL_MEMORY(payload, received, sizeof(payload));
    TEST_ASSERT_EQUAL(family, source.ss_family);

    uint16_t sourcePort = udp_loopback_socket_port(source);
    TEST_ASSERT_NOT_EQUAL(0, sourcePort);
    if (i == 0) {
      firstSourcePort = sourcePort;
    } else {
      TEST_ASSERT_EQUAL(firstSourcePort, sourcePort);
    }
  }

  close(udpLoopbackReceiverFd);
  udpLoopbackReceiverFd = -1;
}

void test_udp_ipv4_without_local_bind(void) {
  check_udp_loopback(AF_INET, false);
}

void test_udp_ipv6_without_local_bind(void) {
#if NETWORKING_HAS_LWIP_IPV6
  check_udp_loopback(AF_INET6, false);
#else
  TEST_IGNORE_MESSAGE("IPv6 is disabled");
#endif
}

void test_udp_ipv4_with_local_bind(void) {
  check_udp_loopback(AF_INET, true);
}

void test_udp_ipv6_with_local_bind(void) {
#if NETWORKING_HAS_LWIP_IPV6
  check_udp_loopback(AF_INET6, true);
#else
  TEST_IGNORE_MESSAGE("IPv6 is disabled");
#endif
}

void test_udp_socket_family_after_stop(void) {
#if NETWORKING_HAS_LWIP_IPV6
  check_udp_loopback(AF_INET, false);
  udpLoopbackSender.stop();
  check_udp_loopback(AF_INET6, false);
  udpLoopbackSender.stop();
  check_udp_loopback(AF_INET, false);
#else
  TEST_IGNORE_MESSAGE("IPv6 is disabled");
#endif
}
#else
void test_udp_loopback_requires_configuration(void) {
  TEST_IGNORE_MESSAGE("Loopback support is disabled");
}
#endif

// ==================== DNS Server ====================

#if NETWORKING_HAS_LWIP_LOOPBACK
static constexpr uint16_t kDnsPort = 15353;

static bool sendQuestion(int fd, const sockaddr_in &serverAddress, uint16_t id, const uint8_t *question, size_t questionLength) {
  uint8_t packet[DNS_HEADER_SIZE + 32] = {};
  if (questionLength > sizeof(packet) - DNS_HEADER_SIZE) {
    return false;
  }

  packet[0] = id >> 8;
  packet[1] = id & 0xff;
  packet[2] = 0x01;  // recursion desired
  packet[5] = 0x01;  // one question
  memcpy(packet + DNS_HEADER_SIZE, question, questionLength);

  size_t length = DNS_HEADER_SIZE + questionLength;
  ssize_t sent = sendto(fd, packet, length, 0, reinterpret_cast<const sockaddr *>(&serverAddress), sizeof(serverAddress));
  return sent >= 0 && static_cast<size_t>(sent) == length;
}

static void expectNoReply(int fd) {
  uint8_t reply[64];
  TEST_ASSERT_EQUAL(-1, recvfrom(fd, reply, sizeof(reply), 0, nullptr, nullptr));
}

void test_dns_question_stays_within_packet() {
  DNSServer server;
  TEST_ASSERT_TRUE(server.start(kDnsPort, "*", IPAddress(127, 0, 0, 1)));

  int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  TEST_ASSERT_GREATER_OR_EQUAL(0, fd);

  sockaddr_in localAddress = {};
  localAddress.sin_family = AF_INET;
  localAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  TEST_ASSERT_EQUAL(0, bind(fd, reinterpret_cast<const sockaddr *>(&localAddress), sizeof(localAddress)));

  timeval timeout = {0, 300000};
  TEST_ASSERT_EQUAL(0, setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));

  sockaddr_in serverAddress = {};
  serverAddress.sin_family = AF_INET;
  serverAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  serverAddress.sin_port = htons(kDnsPort);

  const uint8_t noTerminator[] = {3, 'a', 'b', 'c', 1, 1, 1, 1};
  TEST_ASSERT_TRUE(sendQuestion(fd, serverAddress, 0x1001, noTerminator, sizeof(noTerminator)));
  expectNoReply(fd);

  const uint8_t terminatorInQType[] = {3, 'a', 'b', 'c', 0, 1, 0, 1};
  TEST_ASSERT_TRUE(sendQuestion(fd, serverAddress, 0x1002, terminatorInQType, sizeof(terminatorInQType)));
  expectNoReply(fd);

  const uint8_t truncatedQuestion[] = {0, 0, 1, 0};
  TEST_ASSERT_TRUE(sendQuestion(fd, serverAddress, 0x1003, truncatedQuestion, sizeof(truncatedQuestion)));
  expectNoReply(fd);

  const uint8_t terminatorAtPacketEnd[] = {3, 'a', 'b', 'c', 1, 1, 1, 0};
  TEST_ASSERT_TRUE(sendQuestion(fd, serverAddress, 0x1005, terminatorAtPacketEnd, sizeof(terminatorAtPacketEnd)));
  expectNoReply(fd);

  timeout.tv_sec = 2;
  timeout.tv_usec = 0;
  TEST_ASSERT_EQUAL(0, setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));

  const uint8_t rootQuestion[] = {0, 0, 1, 0, 1};
  TEST_ASSERT_TRUE(sendQuestion(fd, serverAddress, 0x1004, rootQuestion, sizeof(rootQuestion)));

  uint8_t reply[64];
  int received = recvfrom(fd, reply, sizeof(reply), 0, nullptr, nullptr);
  TEST_ASSERT_GREATER_THAN(DNS_HEADER_SIZE, received);
  TEST_ASSERT_EQUAL_HEX8(0x10, reply[0]);
  TEST_ASSERT_EQUAL_HEX8(0x04, reply[1]);
  DNSHeader response;
  memcpy(&response, reply, sizeof(response));
  TEST_ASSERT_EQUAL(DNS_QR_RESPONSE, response.QR);
  TEST_ASSERT_EQUAL_UINT16(1, ntohs(response.ANCount));

  const uint8_t namedQuestion[] = {3, 'a', 'b', 'c', 0, 0, 1, 0, 1};
  TEST_ASSERT_TRUE(sendQuestion(fd, serverAddress, 0x1006, namedQuestion, sizeof(namedQuestion)));
  received = recvfrom(fd, reply, sizeof(reply), 0, nullptr, nullptr);
  TEST_ASSERT_GREATER_OR_EQUAL(DNS_HEADER_SIZE + sizeof(namedQuestion), received);
  TEST_ASSERT_EQUAL_HEX8(0x10, reply[0]);
  TEST_ASSERT_EQUAL_HEX8(0x06, reply[1]);
  TEST_ASSERT_EQUAL_MEMORY(namedQuestion, reply + DNS_HEADER_SIZE, sizeof(namedQuestion));
  memcpy(&response, reply, sizeof(response));
  TEST_ASSERT_EQUAL(DNS_QR_RESPONSE, response.QR);
  TEST_ASSERT_EQUAL_UINT16(1, ntohs(response.ANCount));

  close(fd);
  server.stop();
}
#else
void test_dns_question_stays_within_packet() {
  TEST_IGNORE_MESSAGE("LwIP loopback support is disabled");
}
#endif

void test_dns_server_captive(void) {
#if !SOC_WIFI_SUPPORTED
  TEST_IGNORE_MESSAGE("SoftAP requires native WiFi (not available on this SoC)");
#else
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");

  TEST_ASSERT_TRUE(WiFi.AP.create("ESP32_DNS_Test", "12345678"));
  delay(500);

  DNSServer dnsServer;
  IPAddress apIP = WiFi.AP.localIP();
  TEST_ASSERT_TRUE(dnsServer.start(53, "*", apIP));

  dnsServer.processNextRequest();

  dnsServer.stop();
  WiFi.AP.end();
  delay(100);
#endif
}

#if SOC_WIFI_SUPPORTED
static void verifyRejectedApConfig(IPAddress subnet, IPAddress leaseStart, const char *reason) {
  if (!WiFi.AP.create("ESP32_Config_Test", "12345678")) {
    WiFi.AP.end();
    TEST_FAIL_MESSAGE("Failed to start SoftAP");
    return;
  }

  // AP creation can return before esp-netif has started the DHCP server.
  // Establish the running baseline before attempting the rejected configuration.
  esp_netif_dhcp_status_t oldDhcpStatus = ESP_NETIF_DHCP_INIT;
  esp_err_t oldDhcpStatusResult;
  const unsigned long dhcpWaitStart = millis();
  do {
    oldDhcpStatusResult = esp_netif_dhcps_get_status(WiFi.AP.netif(), &oldDhcpStatus);
    if (oldDhcpStatusResult != ESP_OK || oldDhcpStatus == ESP_NETIF_DHCP_STARTED) {
      break;
    }
    delay(10);
  } while (millis() - dhcpWaitStart < 3000);

  if (oldDhcpStatusResult != ESP_OK || oldDhcpStatus != ESP_NETIF_DHCP_STARTED) {
    WiFi.AP.end();
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, oldDhcpStatusResult, "Failed to read the initial DHCP server status");
    TEST_ASSERT_EQUAL_MESSAGE(ESP_NETIF_DHCP_STARTED, oldDhcpStatus, "DHCP server did not start before reconfiguration");
    return;
  }

  IPAddress oldIP = WiFi.AP.localIP();
  IPAddress oldSubnet = WiFi.AP.subnetMask();
  IPAddress oldGateway = WiFi.AP.gatewayIP();

  bool configResult = WiFi.AP.config(IPAddress(10, 20, 30, 40), IPAddress(10, 20, 30, 40), subnet, leaseStart);
  IPAddress currentIP = WiFi.AP.localIP();
  IPAddress currentSubnet = WiFi.AP.subnetMask();
  IPAddress currentGateway = WiFi.AP.gatewayIP();
  esp_netif_dhcp_status_t currentDhcpStatus = ESP_NETIF_DHCP_INIT;
  esp_err_t dhcpStatusResult = esp_netif_dhcps_get_status(WiFi.AP.netif(), &currentDhcpStatus);

  WiFi.AP.end();
  delay(100);

  TEST_ASSERT_FALSE_MESSAGE(configResult, reason);
  TEST_ASSERT_EQUAL_MESSAGE((uint32_t)oldIP, (uint32_t)currentIP, "Rejected config changed the SoftAP IP");
  TEST_ASSERT_EQUAL_MESSAGE((uint32_t)oldSubnet, (uint32_t)currentSubnet, "Rejected config changed the SoftAP subnet");
  TEST_ASSERT_EQUAL_MESSAGE((uint32_t)oldGateway, (uint32_t)currentGateway, "Rejected config changed the SoftAP gateway");
  TEST_ASSERT_EQUAL(ESP_OK, dhcpStatusResult);
  TEST_ASSERT_EQUAL_MESSAGE(ESP_NETIF_DHCP_STARTED, currentDhcpStatus, "Rejected config stopped the DHCP server");
}
#endif

void test_ap_invalid_subnet_preserves_dhcp(void) {
#if !SOC_WIFI_SUPPORTED
  TEST_IGNORE_MESSAGE("SoftAP requires native WiFi (not available on this SoC)");
#else
  verifyRejectedApConfig(IPAddress(255, 255, 254, 0), IPAddress(), "SoftAP accepted an unsupported /23 netmask");
#endif
}

void test_ap_malformed_subnet_preserves_dhcp(void) {
#if !SOC_WIFI_SUPPORTED
  TEST_IGNORE_MESSAGE("SoftAP requires native WiFi (not available on this SoC)");
#else
  // The old CIDR counter treated 255.255.255.1 as /24. Use an even lease start
  // so other lease-range checks do not reject the configuration first.
  verifyRejectedApConfig(IPAddress(255, 255, 255, 1), IPAddress(10, 20, 30, 42), "SoftAP accepted a non-contiguous netmask");
#endif
}

// ==================== mDNS ====================

void test_mdns_begin(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE(MDNS.begin("esp32-nettest"));
  MDNS.end();
}

void test_mdns_service(void) {
  TEST_ASSERT_TRUE_MESSAGE(connectWiFi(), "WiFi connect failed");
  TEST_ASSERT_TRUE(MDNS.begin("esp32-svc"));
  MDNS.addService("http", "tcp", 80);
  MDNS.addService("myservice", "udp", 1234);
  MDNS.end();
}

// ==================== Setup ====================

static void readCredentials() {
  Serial.println("NET_READY");

  while (Serial.available()) {
    Serial.read();
  }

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

  while (Serial.available()) {
    Serial.read();
  }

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

  while (Serial.available()) {
    Serial.read();
  }
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(10);
  }

  readCredentials();

  UNITY_BEGIN();

  // Must run before any other hostByName() call so the cached IPv4 state still
  // changes and hostByName() clears the DNS cache.
  RUN_TEST(test_dns_clear_cache_tcpip_lock);
  RUN_TEST(test_dns_resolve);
  RUN_TEST(test_dns_resolve_invalid);
  RUN_TEST(test_tcp_connect);
  RUN_TEST(test_tcp_send_receive);
  RUN_TEST(test_tcp_timeout);
  RUN_TEST(test_tcp_large_payload);
  RUN_TEST(test_tcp_server_echo);
  RUN_TEST(test_udp_write_before_begin);
  RUN_TEST(test_udp_write_after_stop);
  RUN_TEST(test_http_stream_full_read);
  RUN_TEST(test_http_stream_short_read);
  RUN_TEST(test_http_stream_short_read_short_write);
  RUN_TEST(test_http_stream_full_read_short_write);
  RUN_TEST(test_http_stream_content_length_limit);
  RUN_TEST(test_http_stream_failed_retry);
  RUN_TEST(test_udp_send_receive);
  RUN_TEST(test_udp_multi_packet);
  RUN_TEST(test_udp_remote_info);
#if NETWORKING_HAS_LWIP_LOOPBACK
  RUN_TEST(test_udp_ipv4_without_local_bind);
  RUN_TEST(test_udp_ipv6_without_local_bind);
  RUN_TEST(test_udp_ipv4_with_local_bind);
  RUN_TEST(test_udp_ipv6_with_local_bind);
  RUN_TEST(test_udp_socket_family_after_stop);
#else
  RUN_TEST(test_udp_loopback_requires_configuration);
#endif
  RUN_TEST(test_dns_server_captive);
  RUN_TEST(test_dns_question_stays_within_packet);
  RUN_TEST(test_ap_invalid_subnet_preserves_dhcp);
  RUN_TEST(test_ap_malformed_subnet_preserves_dhcp);
  RUN_TEST(test_mdns_begin);
  RUN_TEST(test_mdns_service);

  UNITY_END();
}

void loop() {}

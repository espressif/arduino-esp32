#ifdef ARDUINO_TEST_TLS13_TICKET_IO

#include <NetworkClientSecure.h>
#include <unity.h>

#if !defined(MBEDTLS_SSL_PROTO_TLS1_3) || !defined(MBEDTLS_SSL_SESSION_TICKETS)
#error "TLS ticket I/O validation requires TLS 1.3 and session tickets in the SDK"
#endif

namespace {

// Model mbedTLS return values only for the test client's context. Other TLS
// connections, including the HTTP integration tests, use the unmodified SDK.
struct TicketIO {
  mbedtls_ssl_context *ctx = nullptr;
  bool *transport_eof = nullptr;
  unsigned int read_steps = 0;
  bool readable = false;
  bool empty_record = false;
  bool eof = false;
  unsigned int writes = 0;
};

TicketIO io;

class TicketClient : public NetworkClientSecure {
public:
  TicketClient() {
    _connected = true;
    sslclient->socket_timeout = 1000;
    io = {};
    io.ctx = &sslclient->ssl_ctx;
    io.transport_eof = &sslclient->transport_eof;
    io.ctx->MBEDTLS_PRIVATE(state) = MBEDTLS_SSL_HANDSHAKE_OVER;
  }

  ~TicketClient() {
    io.ctx = nullptr;
  }
};

}  // namespace

extern "C" int __real_mbedtls_ssl_read(mbedtls_ssl_context *, unsigned char *, size_t);
extern "C" int __real_mbedtls_ssl_write(mbedtls_ssl_context *, const unsigned char *, size_t);
extern "C" size_t __real_mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context *);

extern "C" int __wrap_mbedtls_ssl_read(mbedtls_ssl_context *ctx, unsigned char *buf, size_t len) {
  if (ctx != io.ctx) {
    return __real_mbedtls_ssl_read(ctx, buf, len);
  }

  if (io.read_steps) {
    --io.read_steps;
    if (ctx->MBEDTLS_PRIVATE(state) == MBEDTLS_SSL_TLS1_3_NEW_SESSION_TICKET) {
      ctx->MBEDTLS_PRIVATE(state) = MBEDTLS_SSL_HANDSHAKE_OVER;
      return MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET;
    }
    ctx->MBEDTLS_PRIVATE(state) = MBEDTLS_SSL_TLS1_3_NEW_SESSION_TICKET;
    return MBEDTLS_ERR_SSL_WANT_READ;
  }

  if (io.eof) {
    // The socket BIO observed EOF without a TLS close-notify.
    *io.transport_eof = true;
    return 0;
  }
  if (io.empty_record) {
    io.empty_record = false;
    return 0;  // No application bytes, but the transport is still open.
  }
  if (!len) {
    return io.readable ? 0 : MBEDTLS_ERR_SSL_WANT_READ;
  }
  if (!io.readable) {
    return MBEDTLS_ERR_SSL_WANT_READ;
  }
  io.readable = false;
  buf[0] = 'R';
  return 1;
}

extern "C" size_t __wrap_mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context *ctx) {
  if (ctx != io.ctx) {
    return __real_mbedtls_ssl_get_bytes_avail(ctx);
  }
  return io.readable && !io.read_steps && ctx->MBEDTLS_PRIVATE(state) == MBEDTLS_SSL_HANDSHAKE_OVER ? 1 : 0;
}

extern "C" int __wrap_mbedtls_ssl_write(mbedtls_ssl_context *ctx, const unsigned char *buf, size_t len) {
  if (ctx != io.ctx) {
    return __real_mbedtls_ssl_write(ctx, buf, len);
  }
  ++io.writes;
  if (ctx->MBEDTLS_PRIVATE(state) == MBEDTLS_SSL_TLS1_3_NEW_SESSION_TICKET) {
    ctx->MBEDTLS_PRIVATE(state) = MBEDTLS_SSL_HANDSHAKE_OVER;
    return MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET;
  }
  return len;
}

void test_tls13_ticket_read() {
  char byte = '\0';
  size_t received;
  bool connected;
  {
    TicketClient client;
    // Keep application data unavailable beyond one bounded availability probe.
    io.read_steps = 32;
    io.readable = true;
    received = client.readBytes(&byte, 1);
    connected = client.connected();
  }
  TEST_ASSERT_EQUAL(1, received);
  TEST_ASSERT_EQUAL_CHAR('R', byte);
  TEST_ASSERT_TRUE(connected);
}

void test_tls13_ticket_write() {
  size_t written;
  unsigned int writes;
  bool connected;
  {
    TicketClient client;
    io.ctx->MBEDTLS_PRIVATE(state) = MBEDTLS_SSL_TLS1_3_NEW_SESSION_TICKET;
    written = client.write('W');
    writes = io.writes;
    connected = client.connected();
  }
  TEST_ASSERT_EQUAL(1, written);
  TEST_ASSERT_EQUAL(2, writes);
  TEST_ASSERT_TRUE(connected);
}

void test_tls_empty_record_keeps_connection() {
  int available, byte;
  bool connected;
  {
    TicketClient client;
    io.empty_record = true;
    available = client.available();
    connected = client.connected();
    io.readable = true;
    byte = client.read();
  }
  TEST_ASSERT_EQUAL(0, available);
  TEST_ASSERT_TRUE(connected);
  TEST_ASSERT_EQUAL_CHAR('R', byte);
}

void test_tls_eof_preserves_peeked_byte() {
  char bytes[2] = {};
  int peeked, at_eof;
  size_t received;
  bool connected_with_peeked_byte, connected_after_drain;
  size_t written;
  {
    TicketClient client;
    io.readable = true;
    peeked = client.peek();
    io.eof = true;
    connected_with_peeked_byte = client.connected();
    written = client.write('W');
    received = client.readBytes(bytes, sizeof(bytes));
    connected_after_drain = client.connected();
    at_eof = client.read();
  }
  TEST_ASSERT_EQUAL_CHAR('R', peeked);
  TEST_ASSERT_TRUE(connected_with_peeked_byte);
  TEST_ASSERT_EQUAL(0, written);
  TEST_ASSERT_EQUAL(1, received);
  TEST_ASSERT_EQUAL_CHAR('R', bytes[0]);
  TEST_ASSERT_FALSE(connected_after_drain);
  TEST_ASSERT_EQUAL(-1, at_eof);
}

void test_tls_reconnect_discards_peeked_byte() {
  int peeked, at_eof;
  bool reconnected;
  size_t received = 0;
  char first_byte = '\0';
  {
    TicketClient client;
    io.readable = true;
    peeked = client.peek();
    io.eof = true;
    at_eof = client.available();

    // Leave the old byte unread and use real TLS I/O for the new connection.
    io.ctx = nullptr;
    client.setInsecure();
    client.setHandshakeTimeout(15);
    reconnected = client.connect("postman-echo.com", 443, 5000);
    if (reconnected) {
      client.print("GET /get HTTP/1.1\r\nHost: postman-echo.com\r\nConnection: close\r\n\r\n");
      client.setTimeout(5000);
      received = client.readBytes(&first_byte, 1);
    }
  }
  TEST_ASSERT_EQUAL_CHAR('R', peeked);
  TEST_ASSERT_EQUAL(1, at_eof);
  TEST_ASSERT_TRUE_MESSAGE(reconnected, "TLS reconnect failed");
  TEST_ASSERT_EQUAL(1, received);
  TEST_ASSERT_EQUAL_CHAR('H', first_byte);
}

#endif

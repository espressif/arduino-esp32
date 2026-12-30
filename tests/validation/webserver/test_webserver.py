"""
Two-DUT validation of WebServer: the send(Stream&) overload, derived WebServer
response paths, SSE, HTTPClient redirects and cookies, and request-parsing
robustness and security regressions.

The server DUT (dut[0]) runs a SoftAP and the WebServer under test. The client
DUT (dut[1]) joins that SoftAP and sends the HTTP requests of one case.

Each of the 39 cases is an independent pytest test that runs one firmware case on
both DUTs through the server and client fixtures in tests/conftest.py. The
firmware case name is the test name without the "test_" prefix. tests/conftest.py
waits for BOOT_READY, sends "NAME WS_<suffix>" to both DUTs, sends RESET, sends
"RUN <case>" before the test body, sends CASE_DONE after it, and checks
"RESULT <case> PASS|FAIL". Both DUTs derive the SoftAP SSID and password from the
NAME, so the test body only forwards the server IP to the client.

Per-test protocol after BEGIN:
  server: [SERVER] AP ready ip=<ip>
  host -> client: SERVER_IP=<ip>
  client: [CLIENT] Connected IP=<ip>, or [CLIENT] WiFi setup failed: <reason>
  client: [CLIENT] RESULT <case> len=<n> (derived_* cases only)
  client: [CLIENT] PASS <case>, or [CLIENT] FAIL <case>[: <detail>]
  server: [SERVER] STATS <case> bytes=<n> writes=<n> reads=<n> closes=<n> (derived_* cases only)

The derived_* cases check that every response byte went through client(). Their
[SERVER] STATS line is read inside the test body, before it returns, so
CASE_DONE is sent after the server printed it.

The DUTs are flashed once for the first test and reused by the later tests.
"""

import logging

from conftest import REGEX_IPV4, is_valid_ipv4

LOGGER = logging.getLogger(__name__)


def _run_webserver_case(server, client, case_name: str, timeout: int, *, is_derived: bool = False) -> None:
    """Run one webserver case on the server and client DUTs and check its result.

    timeout is the time in seconds allowed for the case result lines. is_derived
    selects the derived_* checks, which also compare the response length seen by
    the client with the [SERVER] STATS counters.
    """
    # The server starts its SoftAP for this case and prints its AP address.
    m = server.expect(rf"\[SERVER\] AP ready ip={REGEX_IPV4}", timeout=30)
    server_ip = m.group(1).decode()
    assert is_valid_ipv4(server_ip), f"invalid server AP IP {server_ip!r}"
    LOGGER.info("%s: server AP ready, IP %s", case_name, server_ip)

    # The client joins the SoftAP once it knows the server address.
    client.write(f"SERVER_IP={server_ip}\n")
    m = client.expect(rf"\[CLIENT\] (?:Connected IP={REGEX_IPV4}|(WiFi setup failed:[^\r\n]*))\r?\n", timeout=40)
    assert m.group(1), m.group(2).decode()
    client_ip = m.group(1).decode()
    assert is_valid_ipv4(client_ip), f"invalid client IP {client_ip!r}"
    LOGGER.info("%s: client connected, IP %s", case_name, client_ip)

    client_len = None
    if is_derived:
        m = client.expect(rf"\[CLIENT\] RESULT {case_name} len=(\d+)", timeout=timeout)
        client_len = int(m.group(1))

    # The client reports the case outcome. A FAIL, for example after a server
    # crash detected through a changed bootId, fails the test body here, so
    # tests/conftest.py skips the RESULT check instead of waiting for it.
    m = client.expect(rf"\[CLIENT\] (PASS|FAIL) {case_name}", timeout=timeout)
    assert m.group(1) == b"PASS", f"{case_name}: client reported {m.group(0).decode(errors='replace').strip()}"
    LOGGER.info("PASS: %s", case_name)

    if is_derived:
        # The server counts every byte read and written through client() and
        # confirms closeClient() is called. The byte count must equal the raw
        # response length the client received, otherwise some response path
        # bypassed client().
        m = server.expect(
            rf"\[SERVER\] STATS {case_name} bytes=(\d+) writes=(\d+) reads=(\d+) closes=(\d+)", timeout=timeout
        )
        server_bytes, server_writes, server_reads, server_closes = (int(m.group(i)) for i in range(1, 5))
        LOGGER.info(
            "%s: client_len=%d server_bytes=%d writes=%d reads=%d closes=%d",
            case_name,
            client_len,
            server_bytes,
            server_writes,
            server_reads,
            server_closes,
        )
        assert server_bytes == client_len, f"{case_name}: server bytes {server_bytes} != client length {client_len}"
        assert server_writes > 0, f"{case_name}: no writes through client()"
        assert server_reads > 0, f"{case_name}: no reads through client()"
        assert server_closes > 0, f"{case_name}: closeClient() was not called"


# send(Stream&) overload coverage


def test_stream_text(server, client):
    _run_webserver_case(server, client, "stream_text", 10)


def test_stream_binary(server, client):
    _run_webserver_case(server, client, "stream_binary", 10)


def test_stream_explicit_len(server, client):
    _run_webserver_case(server, client, "stream_explicit_len", 10)


def test_stream_empty(server, client):
    _run_webserver_case(server, client, "stream_empty", 10)


def test_string(server, client):
    _run_webserver_case(server, client, "string", 10)


# Derived WebServer: every response byte must go through client()


def test_derived_plain(server, client):
    _run_webserver_case(server, client, "derived_plain", 10, is_derived=True)


def test_derived_sendp(server, client):
    _run_webserver_case(server, client, "derived_sendp", 10, is_derived=True)


def test_derived_chunked(server, client):
    _run_webserver_case(server, client, "derived_chunked", 10, is_derived=True)


def test_derived_streamfile(server, client):
    _run_webserver_case(server, client, "derived_streamfile", 10, is_derived=True)


def test_derived_sendstream(server, client):
    _run_webserver_case(server, client, "derived_sendstream", 10, is_derived=True)


def test_derived_sendcontent(server, client):
    _run_webserver_case(server, client, "derived_sendcontent", 10, is_derived=True)


# SSE regression (PR #13089 compat)


def test_sse_hold(server, client):
    _run_webserver_case(server, client, "sse_hold", 20)


def test_sse_recovery(server, client):
    _run_webserver_case(server, client, "sse_recovery", 25)


def test_sse_copy_push(server, client):
    _run_webserver_case(server, client, "sse_copy_push", 30)


def test_sse_copy_write(server, client):
    _run_webserver_case(server, client, "sse_copy_write", 20)


def test_sse_legacy(server, client):
    _run_webserver_case(server, client, "sse_legacy", 20)


# HTTPClient redirect and CookieJar checks


def test_httpclient_redirects(server, client):
    """Relative, scheme-relative, IPv6, and multi-port redirects."""
    _run_webserver_case(server, client, "httpclient_redirects", 30)


def test_httpclient_cookie_domain(server, client):
    """RFC 6265 domain/path matching and redirect updates."""
    _run_webserver_case(server, client, "httpclient_cookie_domain", 30)


def test_httpclient_cookie_parser(server, client):
    """Set-Cookie attributes, session updates (#9830), HTTP-date formats."""
    _run_webserver_case(server, client, "httpclient_cookie_parser", 25)


# Request-parsing robustness and security regression checks


def test_auth_bypass(server, client):
    """Report 2: bare Authorization username bypass."""
    _run_webserver_case(server, client, "auth_bypass", 15)


def test_digest_auth(server, client):
    """Issue 12915: multi-client digest nonce + stale=true."""
    _run_webserver_case(server, client, "digest_auth", 20)


def test_digest_auth_edges(server, client):
    """Signed-nonce integrity, replay, query, RFC 2069, stale isolation."""
    _run_webserver_case(server, client, "digest_auth_edges", 40)


def test_path_traversal(server, client):
    """Report 6: serveStatic dot-segment traversal."""
    _run_webserver_case(server, client, "path_traversal", 15)


def test_header_injection(server, client):
    """sendHeader NUL-prefixed CRLF bypass."""
    _run_webserver_case(server, client, "header_injection", 15)


# Compatibility checks for the limits added by the fixes above


def test_static_root(server, client):
    """serveStatic mapped to the filesystem root."""
    _run_webserver_case(server, client, "static_root", 15)


def test_raw_body(server, client):
    """Non-multipart body still streams to the callback."""
    _run_webserver_case(server, client, "raw_body", 20)


def test_many_args(server, client):
    """Form with many fields still fully parsed."""
    _run_webserver_case(server, client, "many_args", 15)


def test_post_content_length(server, client):
    """Trailing bytes stay outside the declared POST body."""
    _run_webserver_case(server, client, "post_content_length", 15)


def test_long_uri(server, client):
    """Long query served, over-long target answered 414."""
    _run_webserver_case(server, client, "long_uri", 20)


def test_long_line(server, client):
    """Unterminated protocol line refused, long header accepted."""
    _run_webserver_case(server, client, "long_line", 60)


def test_regex_route(server, client):
    """Regex route still matches a normal-length path."""
    _run_webserver_case(server, client, "regex_route", 15)


# Slow-client checks (upstream issue 12788)


def test_slow_line(server, client):
    """Trickled bytes into an unterminated header line."""
    _run_webserver_case(server, client, "slow_line", 40)


def test_slow_headers(server, client):
    """Endless stream of complete but tiny headers."""
    _run_webserver_case(server, client, "slow_headers", 50)


# Checks that crash or hang the server task on a vulnerable build


def test_upload_null_deref(server, client):
    """Report 4: non-multipart POST to an upload route."""
    _run_webserver_case(server, client, "upload_null_deref", 45)


def test_arg_poison(server, client):
    """Report 8: aborted multipart poisons later args."""
    _run_webserver_case(server, client, "arg_poison", 20)


def test_arg_flood(server, client):
    """Report 3: query-separator allocation amplification."""
    _run_webserver_case(server, client, "arg_flood", 45)


def test_regex_stack(server, client):
    """Report 7: UriRegex stack exhaustion."""
    _run_webserver_case(server, client, "regex_stack", 60)


def test_regex_backtrack(server, client):
    """Report 7: UriRegex catastrophic backtracking."""
    _run_webserver_case(server, client, "regex_backtrack", 60)


def test_multipart_eof(server, client):
    """Report 1: truncated multipart body hangs the server on vulnerable builds."""
    _run_webserver_case(server, client, "multipart_eof", 45)

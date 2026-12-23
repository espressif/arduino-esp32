# WebServer Validation Test

Validates the `WebServer::send(code, content_type, Stream&)` overload and a set of HTTP request-parsing robustness properties by running a softAP-based HTTP server on one device and an HTTP client on another. This is a **multi-DUT** test: the server exposes endpoints configured the same way as the upstream `WebServer` examples, and the client crafts both well-formed and malformed raw HTTP requests to exercise the server's parser.

## Architecture

```
 ┌──────────────┐      Wi-Fi + HTTP         ┌──────────────┐
 │   Server     │◄──── GET requests ────────│    Client    │
 │  (device0)   │    (softAP + WebServer)   │  (device1)   │
 └──────┬───────┘                           └──────┬───────┘
        │ serial                                   │ serial
        ▼                                          ▼
 ┌─────────────────────────────────────────────────────────┐
 │               pytest (test_webserver.py)                │
 └─────────────────────────────────────────────────────────┘
```

## Test Cases

### `send(Stream&)` overload

| Test Function | Description |
|---|---|
| `stream_text` | Stream text data via `send(200, "text/plain", stream)`, verify Content-Length and body |
| `stream_binary` | Stream binary data (0xDEADBEEF), verify Content-Length and byte content |
| `stream_explicit_len` | Stream with explicit content length parameter, verify Content-Length header |
| `stream_empty` | Stream empty data, verify server returns HTTP 204 with empty body |
| `string` | Regression test for `send(200, "text/plain", "OK")` string overload |

### Request-parsing robustness (security regression checks)

Each case first confirms the endpoint behaves correctly for a well-formed request, then sends a malformed/hostile request and verifies the server neither leaks data, bypasses a check, nor stops responding. After the destructive checks the client re-probes `/alive` to confirm the server task survived.

| Test Function | Property verified |
|---|---|
| `auth_bypass` | A bare `Authorization: <username>` header must not bypass the configured plaintext password (only `Basic`/`Digest` are accepted). |
| `digest_auth` | Digest auth keeps more than one nonce valid at once, and a correct response for an unknown nonce is challenged with `stale=true` ([#12915](https://github.com/espressif/arduino-esp32/issues/12915)). |
| `digest_auth_edges` | Signed-nonce edges: opaque is stable, nonces are unique and replayable, a matching query-string URI authenticates while a mismatched query is a non-stale 401, RFC 2069 still authenticates, a tampered/truncated nonce is `stale=true`, wrong username is not, a stale retry succeeds, and an unauthenticated 401 does not leak `stale` or log out the first client. |
| `path_traversal` | `serveStatic()` must not serve files outside its configured root via `..` dot segments. |
| `header_injection` | `sendHeader()` must drop CR, LF and NUL in the name and value, including a NUL that precedes CRLF (so `String::indexOf` cannot skip the guard). |
| `arg_poison` | A completed field from an aborted, unauthenticated multipart request must not shadow a later request's named arguments. |
| `arg_flood` | An oversized query string (many `&` separators) must not trigger an unbounded allocation that resets the device. |
| `upload_null_deref` | A non-multipart POST to an upload route must not dereference a null upload object. |
| `regex_stack` | A long path against a `UriRegex` route with unbounded repetition must not exhaust the task stack. |
| `regex_backtrack` | A short, non-matching path against a `UriRegex` route with nested quantifiers (`(a+)+`) must not block the server task in exponential backtracking. |
| `multipart_eof` | A multipart body truncated right after the initial boundary must not spin the parser in an unbounded loop. |
| `long_line` | A request line or header with no CRLF must be refused (`414`/`431`) instead of being accumulated until the heap is exhausted, while long-but-legal headers are still accepted. |
| `slow_line` | A client trickling bytes into a header line it never terminates must be dropped on a deadline (`408`), not kept alive one byte at a time ([#12788](https://github.com/espressif/arduino-esp32/issues/12788)). |
| `slow_headers` | A client sending an endless stream of complete but tiny headers must be dropped by the header-phase deadline, which per-line deadlines cannot catch. |

### SSE regression (PR #13089 compat)

The `WebServer::client()` refactor must not break Server-Sent Events: held SSE connections, recovery after close, and pushes through a saved client copy.

> **4.0 note:** the SSE marker moved from `NetworkClient::setSSE()`/`isSSE()` (removed) to the server-owned `WebServer::enableSSE()`/`WebServer::isSSE()`. Sketches calling `server.client().setSSE(true)` must call `server.enableSSE()` instead.

| Test Function | Property verified |
|---|---|
| `sse_hold` | A handler-set `setSSE(true)` keeps the connection open across `handleClient()` loops and the client receives pushed events. |
| `sse_recovery` | After the SSE socket closes, the server returns to `HC_NONE` and serves the next normal request (which also starts with `isSSE()==false`). |
| `sse_copy_push` | Pushes through a sketch-kept `NetworkClient` copy survive server-side teardown and interleaved normal requests. |
| `sse_copy_write` | With the server-owned flag (`enableSSE`), events pushed through a saved copy flow while the server holds the stream. |
| `sse_legacy` | The deprecated `client().setSSE(true)` holds the stream exactly like `enableSSE()`, and `server.isSSE()` sees it. |

### HTTPClient redirect and CookieJar

| Test Function | Property verified |
|---|---|
| `httpclient_redirects` | `HTTPClient` redirect handling across relative, scheme-relative (`//host`), canonical, IPv6, and multi-port `Location` targets. |
| `httpclient_cookie_domain` | `HTTPClient` `CookieJar` domain and path matching per RFC 6265 and cookie refresh across redirects. |
| `httpclient_cookie_parser` | `HTTPClient` `Set-Cookie` attribute parsing, session cookie updates ([#9830](https://github.com/espressif/arduino-esp32/issues/9830)), and HTTP-date `Expires`/`Date` formats. |

### Compatibility (limits must not refuse legitimate requests)

The checks above introduce bounds on request size and shape. These cases pin down the request shapes that must keep working, so a future tightening cannot silently break applications.

| Test Function | Property verified |
|---|---|
| `static_root` | `serveStatic()` whose filesystem root is `/` still serves files (the mapping used by the `WebServer` example). |
| `raw_body` | A non-multipart body on a route registered with an upload-style callback still streams to that callback via `server.raw()`. |
| `many_args` | A urlencoded form with 100 fields is parsed in full, not silently reduced to zero arguments. |
| `post_content_length` | Bytes following the declared POST body stay out of parsed form arguments. |
| `long_uri` | A ~900 byte query string is served normally, while an over-long request-target is answered with `414` instead of a dropped connection. |
| `regex_route` | A `UriRegex` route still matches a normal-length path, including one with nested quantifiers. |

The limits are compile-time configurable: `WEBSERVER_MAX_URI_LEN`, `WEBSERVER_MAX_QUERY_ARGS`, `WEBSERVER_MAX_LINE_LEN`, `WEBSERVER_MAX_POST_ARG_LEN`, `WEBSERVER_MAX_MULTIPART_SKIP_LINES`, `WEBSERVER_MAX_LINE_WAIT`, `WEBSERVER_MAX_HEADER_WAIT`, `WEBSERVER_DIGEST_NONCE_TTL`, `WEBSERVER_MAX_REGEX_URI_LEN` and `WEBSERVER_MAX_BACKREF_REGEX_URI_LEN`. Digest authentication itself can be removed from the build with `WEBSERVER_DIGEST_AUTH=0`. The default is `1`.

## Requirements

- **Hardware**: Two boards with Wi-Fi support (e.g. ESP32)
- **Wokwi/QEMU**: Not supported (multi-device test)
- **CI Runner**: `two_duts`
- **SoC Config**: `CONFIG_SOC_WIFI_SUPPORTED=y`

## Test Functions

Each case below is one independent pytest test in `test_webserver.py`, named `test_<case>`, for example `test_stream_text` runs the `stream_text` case. Every test sets up the SoftAP link again and runs only its own case, so a crash in one case does not hide the result of the others.

## Selector Lifecycle

Both sketches use `tests/validation/common/test_selector.h`. Each test requests the `server` and `client` fixtures from `tests/conftest.py`, which drive this lifecycle:

1. Both DUTs print `BOOT_READY`.
2. The host sends `NAME WS_<suffix>` to both DUTs, where the suffix is `CI_JOB_ID` or a random 4-character string. Both DUTs derive the SoftAP SSID and password from this name, so parallel jobs on shared air space use different SoftAPs.
3. The host sends `RESET` and both DUTs answer `OK RESET`.
4. The host sends `RUN <case>` and both DUTs answer `BEGIN <case>`.
5. The test body waits for `[SERVER] AP ready ip=<ip>`, sends `SERVER_IP=<ip>` to the client, and waits for `[CLIENT] Connected IP=<ip>`. A `[CLIENT] WiFi setup failed: <reason>` line fails the test.
6. The test body waits for `[CLIENT] PASS <case>` or `[CLIENT] FAIL <case>`. For the `derived_*` cases it first reads `[CLIENT] RESULT <case> len=<n>`, and after a client PASS it reads `[SERVER] STATS <case> bytes=... writes=... reads=... closes=...` and checks that the byte count equals the client length and that writes, reads, and closes are all above zero.
7. After the test body, the host always sends `CASE_DONE` to both DUTs. When the body passed, both DUTs must then print `RESULT <case> PASS`.

A `[CLIENT] FAIL` line fails the test body right away, so the `RESULT` check is skipped. This matters when a case crashes the server, because the client then reports the crash through a changed server `bootId`.

## Crash Auto-Recovery

Some cases crash or hang the server on a vulnerable build. When the server comes back from a panic or watchdog reset during a case, it restores the SoftAP and finishes the case as failed. After any other reset, including the USB and software resets used between tests, it clears the saved test state and starts fresh with `BOOT_READY`. A selective run can therefore start with any case.

## Flash Once

Because the tests request `server` and `client`, both DUTs are flashed only for the first test of the run. Later tests reuse the flashed firmware and rely on the reset between tests. A test marked `@pytest.mark.always_flash` is flashed again.

## Running a Subset

Use `-k` to select tests, for example:

```bash
.github/scripts/tests_run.sh -s webserver -t esp32 --pytest-args -k "derived or auth_bypass"
```

With `--skip-autoflash`, the run uses the firmware already on both boards.

## Notes

- The server uses an in-memory `TestStream` class (simulating a `File`) to test the Stream-based `send()` overload.
- The client uses raw `WiFiClient` connections (not `HTTPClient`) to inspect response headers directly.

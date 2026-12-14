#include <HardwareSerial.h>
/**
 * HTTPClient.cpp
 *
 * Created on: 02.11.2015
 *
 * Copyright (c) 2015 Markus Sattler. All rights reserved.
 * This file is part of the HTTPClient for Arduino.
 * Port to ESP32 by Evandro Luis Copercini (2017),
 * changed fingerprints to CA verification.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * Adapted in October 2018
 */

#include <Arduino.h>
#include <esp32-hal-log.h>
#include <StreamString.h>
#include <base64.h>
#include "HTTPClient.h"

/// Cookie jar support
#include <time.h>
#include <esp_timer.h>

// Strip RFC 3986 brackets so connect() and Host formatting share one canonical form.
static String stripHttpHostBrackets(const String &host) {
  if (host.startsWith("[") && host.endsWith("]") && host.length() >= 2) {
    return host.substring(1, host.length() - 1);
  }
  return host;
}

// Parse an explicit port string from a URL authority (digits only, 0..65535).
static bool parseHttpPortString(const String &port_str, uint16_t &port_out) {
  if (port_str.length() == 0) {
    return false;
  }
  for (unsigned i = 0; i < port_str.length(); i++) {
    if (!isDigit(port_str[i])) {
      return false;
    }
  }
  long value = port_str.toInt();
  if (value < 0 || value > 65535) {
    return false;
  }
  port_out = (uint16_t)value;
  return true;
}

#ifdef HTTPCLIENT_1_1_COMPATIBLE
class TransportTraits {
public:
  virtual ~TransportTraits() {}

  virtual std::unique_ptr<NetworkClient> create() {
    return std::unique_ptr<NetworkClient>(new NetworkClient());
  }

  virtual bool verify(NetworkClient &client, const char *host) {
    return true;
  }

#ifndef HTTPCLIENT_NOSECURE
  virtual void setTrust(bool insecure, HTTPClient::CABundleAttachFn caBundleAttach) {
    (void)insecure;
    (void)caBundleAttach;
  }
#endif  // HTTPCLIENT_NOSECURE
};

#ifndef HTTPCLIENT_NOSECURE
class TLSTraits : public TransportTraits {
public:
  TLSTraits(const char *CAcert, const char *clicert = nullptr, const char *clikey = nullptr)
    : _cacert(CAcert), _clicert(clicert), _clikey(clikey), _insecure(false), _caBundleAttach(nullptr) {}

  std::unique_ptr<NetworkClient> create() override {
    return std::unique_ptr<NetworkClient>(new NetworkClientSecure());
  }

  bool verify(NetworkClient &client, const char *host) override {
    (void)host;
    NetworkClientSecure &wcs = static_cast<NetworkClientSecure &>(client);
    if (_insecure) {
      wcs.setInsecure();
    } else if (_cacert != nullptr) {
      wcs.setCACert(_cacert);
      wcs.setCertificate(_clicert);
      wcs.setPrivateKey(_clikey);
    } else if (_caBundleAttach != nullptr) {
      _caBundleAttach(wcs);
    } else {
      log_e("No trust anchor for HTTPS: pass a CA certificate, call useBuiltinCACertBundle() or setInsecure()");
      return false;
    }
    return true;
  }

  void setTrust(bool insecure, HTTPClient::CABundleAttachFn caBundleAttach) override {
    _insecure = insecure;
    _caBundleAttach = caBundleAttach;
  }

protected:
  const char *_cacert;
  const char *_clicert;
  const char *_clikey;
  bool _insecure;
  HTTPClient::CABundleAttachFn _caBundleAttach;
};
#endif  // HTTPCLIENT_NOSECURE
#endif  // HTTPCLIENT_1_1_COMPATIBLE

/**
 * constructor
 */
HTTPClient::HTTPClient() {}

/**
 * destructor
 */
HTTPClient::~HTTPClient() {
  if (_client) {
    _client->stop();
  }
  if (_tcpDeprecated) {
    _tcpDeprecated.reset(nullptr);
  }
  if (_transportTraits) {
    _transportTraits.reset(nullptr);
  }
}

void HTTPClient::clear() {
  _returnCode = 0;
  _size = -1;
  _headers = "";
  _urlAuthorization.clear();
  _useStoredAuth = true;
}

/**
 * parsing the url for all needed parameters
 * @param client Client&
 * @param url String
 * @param https bool
 * @return success bool
 */
bool HTTPClient::begin(NetworkClient &client, String url) {
#ifdef HTTPCLIENT_1_1_COMPATIBLE
  if (_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }
#endif

  _client = &client;

  // check for : (http: or https:)
  int index = url.indexOf(':');
  if (index < 0) {
    log_d("failed to parse protocol");
    return false;
  }

  String protocol = url.substring(0, index);
  protocol.toLowerCase();
  if (protocol != "http" && protocol != "https") {
    log_d("unknown protocol '%s'", protocol.c_str());
    return false;
  }

  bool https = (protocol == "https");

#ifdef HTTPCLIENT_NOSECURE
  if (https) {
    return false;
  }
#endif  // HTTPCLIENT_NOSECURE
  if (!beginInternal(url, protocol.c_str())) {
    return false;
  }
  _secure = https;
  _useStoredAuth = true;
  return true;
}

/**
 * directly supply all needed parameters
 * @param client Client&
 * @param host String
 * @param port uint16_t
 * @param uri String
 * @param https bool
 * @return success bool
 */
bool HTTPClient::begin(NetworkClient &client, String host, uint16_t port, String uri, bool https) {
#ifdef HTTPCLIENT_1_1_COMPATIBLE
  if (_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }
#endif

  _client = &client;

  clear();
  _host = stripHttpHostBrackets(host);
  _port = port;
  _uri = uri;
  _protocol = (https ? "https" : "http");
  _secure = https;

#ifdef HTTPCLIENT_NOSECURE
  return _secure ? false : true;
#else
  return true;
#endif  // HTTPCLIENT_NOSECURE
}

#ifdef HTTPCLIENT_1_1_COMPATIBLE
#ifndef HTTPCLIENT_NOSECURE
bool HTTPClient::begin(String url, const char *CAcert) {
  if (_client && !_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }

  clear();
  _port = 443;
  if (!beginInternal(url, "https")) {
    return false;
  }
  if (CAcert != nullptr) {
    _insecure = false;
  }
  _secure = true;
  _transportTraits = TransportTraitsPtr(new TLSTraits(CAcert));
  if (!_transportTraits) {
    log_e("could not create transport traits");
    return false;
  }
  _transportTraits->setTrust(_insecure, _caBundleAttach);

  return true;
}
#endif  // HTTPCLIENT_NOSECURE

/**
 * parsing the url for all needed parameters
 * @param url String
 */
bool HTTPClient::begin(String url) {
  if (_client && !_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }

  clear();
  _port = 80;
  if (!beginInternal(url, "http")) {
#ifdef HTTPCLIENT_NOSECURE
    return false;
#else
    return begin(url, (const char *)NULL);
#endif  // HTTPCLIENT_NOSECURE
  }
  _transportTraits = TransportTraitsPtr(new TransportTraits());
  if (!_transportTraits) {
    log_e("could not create transport traits");
    return false;
  }

  return true;
}
#endif  // HTTPCLIENT_1_1_COMPATIBLE

bool HTTPClient::beginInternal(String url, const char *expectedProtocol) {
  log_v("url: %s", url.c_str());

  // check for : (http: or https:)
  int index = url.indexOf(':');
  if (index < 0) {
    log_e("failed to parse protocol");
    return false;
  }

  String protocol = url.substring(0, index);
  protocol.toLowerCase();
  if (!protocol.equalsIgnoreCase(expectedProtocol)) {
    log_d("unexpected protocol: %s, expected %s", protocol.c_str(), expectedProtocol);
    return false;
  }
  if ((size_t)(index + 3) > url.length() || url[index + 1] != '/' || url[index + 2] != '/') {
    log_e("failed to parse URL authority prefix");
    return false;
  }

  url.remove(0, index + 3);  // remove http:// or https://

  // RFC 3986 section 3.2: authority ends at the first '/', '?', or '#'
  int authorityEnd = url.length();
  const char *delims = "/?#";
  for (size_t d = 0; delims[d] != '\0'; ++d) {
    int pos = url.indexOf(delims[d]);
    if (pos >= 0 && pos < authorityEnd) {
      authorityEnd = pos;
    }
  }
  String host = url.substring(0, authorityEnd);
  url.remove(0, authorityEnd);
  if (url.length() == 0 || url[0] != '/') {
    if (url.startsWith("#")) {
      url = "/";
    } else {
      url = "/" + url;
    }
  }

  // get Authorization userinfo
  bool hasAuth = false;
  String encodedAuth;
  index = host.indexOf('@');
  if (index >= 0) {
    String auth = host.substring(0, index);
    host.remove(0, index + 1);  // remove auth part including @
    encodedAuth = base64::encode(auth);
    hasAuth = true;
  }

  // Host / port. Default to scheme's standard port unless overridden explicitly.
  uint16_t the_port = (protocol == "https") ? 443 : 80;
  String the_host;
  if (host.startsWith("[")) {
    int closing = host.indexOf(']');
    if (closing < 0) {
      log_e("failed to parse IPv6 host (missing ']')");
      return false;
    }
    the_host = host.substring(1, closing);
    if (the_host.length() == 0) {
      log_e("failed to parse IPv6 host (empty)");
      return false;
    }
    if ((size_t)(closing + 1) < host.length()) {
      if (host.charAt(closing + 1) != ':') {
        log_e("failed to parse IPv6 URL (expected ':' after ']')");
        return false;
      }
      String port_str = host.substring(closing + 2);
      if (!parseHttpPortString(port_str, the_port)) {
        log_e("failed to parse IPv6 URL port '%s'", port_str.c_str());
        return false;
      }
    }
  } else {
    index = host.indexOf(':');
    if (index >= 0) {
      the_host = host.substring(0, index);  // hostname
      String port_str = host.substring(index + 1);
      if (!parseHttpPortString(port_str, the_port)) {
        log_e("failed to parse URL port '%s'", port_str.c_str());
        return false;
      }
    } else {
      the_host = host;
    }
    if (the_host.length() == 0) {
      log_e("failed to parse URL host (empty)");
      return false;
    }
  }

  if ((!_host.equalsIgnoreCase(the_host) || _port != the_port) && connected()) {
    log_d("switching origin from '%s:%u' to '%s:%u'. disconnecting first", _host.c_str(), _port, the_host.c_str(), the_port);
    _canReuse = false;
    disconnect(true);
  }
  _protocol = protocol;
  _host = the_host;
  _port = the_port;
  _uri = url;
  _urlAuthorization = hasAuth ? encodedAuth : String();
  log_d("protocol: %s, host: %s port: %u url: %s", _protocol.c_str(), _host.c_str(), _port, _uri.c_str());
  return true;
}

#ifdef HTTPCLIENT_1_1_COMPATIBLE
bool HTTPClient::begin(String host, uint16_t port, String uri) {
  if (_client && !_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }

  clear();
  _host = stripHttpHostBrackets(host);
  _port = port;
  _uri = uri;
  _transportTraits = TransportTraitsPtr(new TransportTraits());
  log_d("host: %s port: %u uri: %s", _host.c_str(), port, uri.c_str());
  return true;
}

#ifndef HTTPCLIENT_NOSECURE
bool HTTPClient::begin(String host, uint16_t port, String uri, const char *CAcert) {
  if (_client && !_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }

  clear();
  _host = stripHttpHostBrackets(host);
  _port = port;
  _uri = uri;

  if (strlen(CAcert) == 0) {
    return false;
  }
  _insecure = false;
  _secure = true;
  _transportTraits = TransportTraitsPtr(new TLSTraits(CAcert));
  return true;
}

bool HTTPClient::begin(String host, uint16_t port, String uri, const char *CAcert, const char *cli_cert, const char *cli_key) {
  if (_client && !_tcpDeprecated) {
    log_d("mix up of new and deprecated api");
    _canReuse = false;
    end();
  }

  clear();
  _host = stripHttpHostBrackets(host);
  _port = port;
  _uri = uri;

  if (strlen(CAcert) == 0) {
    return false;
  }
  _insecure = false;
  _secure = true;
  _transportTraits = TransportTraitsPtr(new TLSTraits(CAcert, cli_cert, cli_key));
  return true;
}
#endif  // HTTPCLIENT_NOSECURE
#endif  // HTTPCLIENT_1_1_COMPATIBLE

/**
 * end
 * called after the payload is handled
 */
void HTTPClient::end(void) {
  disconnect(false);
  clear();
}

/**
 * disconnect
 * close the TCP socket
 */
void HTTPClient::disconnect(bool preserveClient) {
  if (connected()) {
    if (_client->available() > 0) {
      log_d("still data in buffer (%d), clean up.\n", _client->available());
      _client->clear();
    }

    if (_reuse && _canReuse) {
      log_d("tcp keep open for reuse");
    } else {
      log_d("tcp stop");
      _client->stop();
      if (!preserveClient) {
        _client = nullptr;
#ifdef HTTPCLIENT_1_1_COMPATIBLE
        if (_tcpDeprecated) {
          _transportTraits.reset(nullptr);
          _tcpDeprecated.reset(nullptr);
        }
#endif
      }
    }
  } else {
    log_d("tcp is closed\n");
  }
}

/**
 * connected
 * @return connected status
 */
bool HTTPClient::connected() {
  if (_client) {
    return ((_client->available() > 0) || _client->connected());
  }
  return false;
}

/**
 * try to reuse the connection to the server
 * keep-alive
 * @param reuse bool
 */
void HTTPClient::setReuse(bool reuse) {
  _reuse = reuse;
}

/**
 * set User Agent
 * @param userAgent const char *
 */
void HTTPClient::setUserAgent(const String &userAgent) {
  _userAgent = userAgent;
}

/**
 * set Accept Encoding Header
 * @param acceptEncoding const char *
 */
void HTTPClient::setAcceptEncoding(const String &acceptEncoding) {
  _acceptEncoding = acceptEncoding;
}

/**
 * set the Authorizatio for the http request
 * @param user const char *
 * @param password const char *
 */
void HTTPClient::setAuthorization(const char *user, const char *password) {
  if (user && password) {
    String auth = user;
    auth += ":";
    auth += password;
    _base64Authorization = base64::encode(auth);
    _urlAuthorization.clear();
    _useStoredAuth = true;
  }
}

/**
 * set the Authorizatio for the http request
 * @param auth const char * base64
 */
void HTTPClient::setAuthorization(const char *auth) {
  if (auth) {
    _base64Authorization = auth;
    _urlAuthorization.clear();
    _useStoredAuth = true;
  }
}

/**
 * set the Authorization type for the http request
 * @param authType const char *
 */
void HTTPClient::setAuthorizationType(const char *authType) {
  if (authType) {
    _authorizationType = authType;
  }
}

/**
 * set the timeout (ms) for establishing a connection to the server
 * @param connectTimeout int32_t
 */
void HTTPClient::setConnectTimeout(int32_t connectTimeout) {
  _connectTimeout = connectTimeout;
}

/**
 * set the timeout for the TCP connection
 * @param timeout unsigned int
 */
void HTTPClient::setTimeout(uint16_t timeout) {
  _tcpTimeout = timeout;
  if (connected()) {
    _client->setTimeout(timeout);
  }
}

#ifndef HTTPCLIENT_NOSECURE
void HTTPClient::setInsecure() {
  _insecure = true;
  _caBundleAttach = nullptr;
#ifdef HTTPCLIENT_1_1_COMPATIBLE
  if (_transportTraits) {
    _transportTraits->setTrust(_insecure, _caBundleAttach);
  }
#endif  // HTTPCLIENT_1_1_COMPATIBLE
  log_w("HTTPClient: TLS certificate validation disabled (setInsecure)");
}

static void attachBuiltinCACertBundle(NetworkClientSecure &client) {
  client.useBuiltinCACertBundle();
}

void HTTPClient::useBuiltinCACertBundle() {
  _insecure = false;
  _caBundleAttach = &attachBuiltinCACertBundle;
#ifdef HTTPCLIENT_1_1_COMPATIBLE
  if (_transportTraits) {
    _transportTraits->setTrust(_insecure, _caBundleAttach);
  }
#endif  // HTTPCLIENT_1_1_COMPATIBLE
}
#endif  // HTTPCLIENT_NOSECURE

/**
 * use HTTP1.0
 * @param use
 */
void HTTPClient::useHTTP10(bool useHTTP10) {
  _useHTTP10 = useHTTP10;
  _reuse = !useHTTP10;
}

/**
 * send a GET request
 * @return http code
 */
int HTTPClient::GET() {
  return sendRequest("GET");
}

/**
 * sends a post request to the server
 * @param payload uint8_t *
 * @param size size_t
 * @return http code
 */
int HTTPClient::POST(uint8_t *payload, size_t size) {
  return sendRequest("POST", payload, size);
}

int HTTPClient::POST(String payload) {
  return POST((uint8_t *)payload.c_str(), payload.length());
}

/**
 * sends a patch request to the server
 * @param payload uint8_t *
 * @param size size_t
 * @return http code
 */
int HTTPClient::PATCH(uint8_t *payload, size_t size) {
  return sendRequest("PATCH", payload, size);
}

int HTTPClient::PATCH(String payload) {
  return PATCH((uint8_t *)payload.c_str(), payload.length());
}

/**
 * sends a put request to the server
 * @param payload uint8_t *
 * @param size size_t
 * @return http code
 */
int HTTPClient::PUT(uint8_t *payload, size_t size) {
  return sendRequest("PUT", payload, size);
}

int HTTPClient::PUT(String payload) {
  return PUT((uint8_t *)payload.c_str(), payload.length());
}

/**
 * sendRequest
 * @param type const char *     "GET", "POST", ....
 * @param payload String        data for the message body
 * @return
 */
int HTTPClient::sendRequest(const char *type, String payload) {
  return sendRequest(type, (uint8_t *)payload.c_str(), payload.length());
}

/**
 * sendRequest
 * @param type const char *     "GET", "POST", ....
 * @param payload uint8_t *     data for the message body if null not send
 * @param size size_t           size for the message body if 0 not send
 * @return -1 if no info or > 0 when Content-Length is set by server
 */
int HTTPClient::sendRequest(const char *type, uint8_t *payload, size_t size) {
  int code;
  bool redirect = false;
  uint16_t redirectCount = 0;
  do {
    // wipe out any existing headers from previous request, but preserve the keys if collecting specific headers
    if (_collectAllHeaders) {
      _currentHeaders.clear();
    } else {
      // Only clear values, keep the keys for specific header collection
      for (size_t i = 0; i < _currentHeaders.size(); ++i) {
        _currentHeaders[i].value.clear();
      }
    }

    log_d("request type: '%s' redirCount: %u\n", type, redirectCount);

    // connect to server
    if (!connect()) {
      return returnError(HTTPC_ERROR_CONNECTION_REFUSED);
    }

    if (payload && size > 0) {
      addHeader("Content-Length", String(size));
    }

    // send Header
    if (!sendHeader(type)) {
      return returnError(HTTPC_ERROR_SEND_HEADER_FAILED);
    }

    // send Payload if needed
    if (payload && size > 0) {
      size_t sent_bytes = 0;
      while (sent_bytes < size) {
        size_t sent = _client->write(&payload[sent_bytes], size - sent_bytes);
        if (sent == 0) {
          log_w("Failed to send chunk! Lets wait a bit");
          delay(100);
          sent = _client->write(&payload[sent_bytes], size - sent_bytes);
          if (sent == 0) {
            log_e("Failed to send chunk!");
            break;
          }
        }
        sent_bytes += sent;
      }
      if (sent_bytes != size) {
        return returnError(HTTPC_ERROR_SEND_PAYLOAD_FAILED);
      }
    }

    code = handleHeaderResponse();
    log_d("sendRequest code=%d\n", code);

    // Handle redirections as stated in RFC document:
    // https://www.w3.org/Protocols/rfc2616/rfc2616-sec10.html
    //
    // Implementing HTTP_CODE_FOUND as redirection with GET method,
    // to follow most of existing user agent implementations.
    //
    redirect = false;
    if (_followRedirects != HTTPC_DISABLE_FOLLOW_REDIRECTS && redirectCount < _redirectLimit && _location.length() > 0) {
      switch (code) {
        // redirecting using the same method
        case HTTP_CODE_MOVED_PERMANENTLY:
        case HTTP_CODE_TEMPORARY_REDIRECT:
        case HTTP_CODE_PERMANENT_REDIRECT:
        {
          if (
              // allow to force redirections on other methods
              // (the RFC require user to accept the redirection)
              _followRedirects == HTTPC_FORCE_FOLLOW_REDIRECTS ||
              // allow GET and HEAD methods without force
              !strcmp(type, "GET") || !strcmp(type, "HEAD")) {
            redirectCount += 1;
            log_d("following redirect (the same method): '%s' redirCount: %u\n", _location.c_str(), redirectCount);
            if (!setURL(_location)) {
              log_d("failed setting URL for redirection\n");
              // no redirection
              break;
            }
            // redirect using the same request method and payload, different URL
            redirect = true;
          }
          break;
        }
        // redirecting with method dropped to GET or HEAD
        // note: it does not need `HTTPC_FORCE_FOLLOW_REDIRECTS` for any method
        case HTTP_CODE_FOUND:
        case HTTP_CODE_SEE_OTHER:
        {
          redirectCount += 1;
          log_d("following redirect (dropped to GET/HEAD): '%s' redirCount: %u\n", _location.c_str(), redirectCount);
          if (!setURL(_location)) {
            log_d("failed setting URL for redirection\n");
            // no redirection
            break;
          }
          // redirect after changing method to GET/HEAD and dropping payload
          if (strcmp(type, "HEAD") != 0) {
            type = "GET";
          }
          payload = nullptr;
          size = 0;
          removeHeader("Content-Length");
          redirect = true;
          break;
        }

        default: break;
      }
    }

  } while (redirect);
  // handle Server Response (Header)
  return returnError(code);
}

/**
 * sendRequest
 * @param type const char *     "GET", "POST", ....
 * @param stream Stream *       data stream for the message body
 * @param size size_t           size for the message body if 0 not Content-Length is send
 * @return -1 if no info or > 0 when Content-Length is set by server
 */
int HTTPClient::sendRequest(const char *type, Stream *stream, size_t size) {

  if (!stream) {
    return returnError(HTTPC_ERROR_NO_STREAM);
  }

  // connect to server
  if (!connect()) {
    return returnError(HTTPC_ERROR_CONNECTION_REFUSED);
  }

  if (size > 0) {
    addHeader("Content-Length", String(size));
  }

  // send Header
  if (!sendHeader(type)) {
    return returnError(HTTPC_ERROR_SEND_HEADER_FAILED);
  }

  int buff_size = HTTP_TCP_TX_BUFFER_SIZE;

  int len = size;
  int bytesWritten = 0;

  if (len == 0) {
    len = -1;
  }

  // if possible create smaller buffer then HTTP_TCP_TX_BUFFER_SIZE
  if ((len > 0) && (len < buff_size)) {
    buff_size = len;
  }

  // create buffer for read
  uint8_t *buff = (uint8_t *)malloc(buff_size);

  if (buff) {
    // read all data from stream and send it to server
    while (connected() && (stream->available() > -1) && (len > 0 || len == -1)) {

      // get available data size
      int sizeAvailable = stream->available();

      if (sizeAvailable) {

        int readBytes = sizeAvailable;

        // read only the asked bytes
        if (len > 0 && readBytes > len) {
          readBytes = len;
        }

        // not read more the buffer can handle
        if (readBytes > buff_size) {
          readBytes = buff_size;
        }

        // read data
        int bytesRead = stream->readBytes(buff, readBytes);

        // write it to Stream
        int bytesWrite = _client->write((const uint8_t *)buff, bytesRead);
        bytesWritten += bytesWrite;

        // are all Bytes a written to stream ?
        if (bytesWrite != bytesRead) {
          log_d("short write, asked for %d but got %d retry...", bytesRead, bytesWrite);

          // check for write error
          if (_client->getWriteError()) {
            log_d("stream write error %d", _client->getWriteError());

            //reset write error for retry
            _client->clearWriteError();
          }

          // some time for the stream
          delay(1);

          int leftBytes = (bytesRead - bytesWrite);

          // retry to send the missed bytes
          bytesWrite = _client->write((const uint8_t *)(buff + bytesWrite), leftBytes);
          bytesWritten += bytesWrite;

          if (bytesWrite != leftBytes) {
            // failed again
            log_d("short write, asked for %d but got %d failed.", leftBytes, bytesWrite);
            free(buff);
            return returnError(HTTPC_ERROR_SEND_PAYLOAD_FAILED);
          }
        }

        // check for write error
        if (_client->getWriteError()) {
          log_d("stream write error %d", _client->getWriteError());
          free(buff);
          return returnError(HTTPC_ERROR_SEND_PAYLOAD_FAILED);
        }

        // count bytes to read left
        if (len > 0) {
          len -= bytesRead;
        }

        delay(0);
      } else {
        delay(1);
      }
    }

    free(buff);

    if (size && (int)size != bytesWritten) {
      log_d("Stream payload bytesWritten %d and size %lu mismatch!.", bytesWritten, (unsigned long)size);
      log_d("ERROR SEND PAYLOAD FAILED!");
      return returnError(HTTPC_ERROR_SEND_PAYLOAD_FAILED);
    } else {
      log_d("Stream payload written: %d", bytesWritten);
    }

  } else {
    log_d("too less ram! need %d", buff_size);
    return returnError(HTTPC_ERROR_TOO_LESS_RAM);
  }

  // handle Server Response (Header)
  return returnError(handleHeaderResponse());
}

/**
 * size of message body / payload
 * @return -1 if no info or > 0 when Content-Length is set by server
 */
int HTTPClient::getSize(void) {
  return _size;
}

/**
 * returns the stream of the tcp connection
 * @return NetworkClient
 */
NetworkClient &HTTPClient::getStream(void) {
  if (connected()) {
    return *_client;
  }

  log_w("getStream: not connected");
  static NetworkClient empty;
  return empty;
}

/**
 * returns a pointer to the stream of the tcp connection
 * @return NetworkClient*
 */
NetworkClient *HTTPClient::getStreamPtr(void) {
  if (connected()) {
    return _client;
  }

  log_w("getStreamPtr: not connected");
  return nullptr;
}

NetworkClient *HTTPClient::getClient(void) {
#ifdef HTTPCLIENT_1_1_COMPATIBLE
  if (_transportTraits && !_client) {
    _tcpDeprecated = _transportTraits->create();
    if (!_tcpDeprecated) {
      log_e("could not create client");
      return nullptr;
    }
    _client = _tcpDeprecated.get();
  }
  // Reapply transport settings on every retrieval. Deprecated begin() calls can
  // replace the traits while retaining the lazily allocated client.
  if (_tcpDeprecated && !_transportTraits->verify(*_client, _host.c_str())) {
    log_e("transport level verify failed");
    _client->stop();
    _client = nullptr;
    _tcpDeprecated.reset(nullptr);
    return nullptr;
  }
#endif
  return _client;
}

/**
 * write all  message body / payload to Stream
 * @param stream Stream *
 * @return bytes written ( negative values are error codes )
 */
int HTTPClient::writeToStream(Stream *stream) {

  if (!stream) {
    return returnError(HTTPC_ERROR_NO_STREAM);
  }

  if (!connected()) {
    return returnError(HTTPC_ERROR_NOT_CONNECTED);
  }

  // get length of document (is -1 when Server sends no Content-Length header)
  int len = _size;
  int ret = 0;

  if (_transferEncoding == HTTPC_TE_IDENTITY) {
    ret = writeToStreamDataBlock(stream, len);

    // have we an error?
    if (ret < 0) {
      return returnError(ret);
    }
  } else if (_transferEncoding == HTTPC_TE_CHUNKED) {
    int size = 0;
    while (1) {
      if (!connected()) {
        return returnError(HTTPC_ERROR_CONNECTION_LOST);
      }
      String chunkHeader = _client->readStringUntil('\n');

      if (chunkHeader.length() <= 0) {
        return returnError(HTTPC_ERROR_READ_TIMEOUT);
      }

      chunkHeader.trim();  // remove \r

      // read size of chunk
      len = (uint32_t)strtol((const char *)chunkHeader.c_str(), NULL, 16);
      size += len;
      log_v(" read chunk len: %d", len);

      // data left?
      if (len > 0) {
        int r = writeToStreamDataBlock(stream, len);
        if (r < 0) {
          // error in writeToStreamDataBlock
          return returnError(r);
        }
        ret += r;
      } else {

        // if no length Header use global chunk size
        if (_size <= 0) {
          _size = size;
        }

        // check if we have write all data out
        if (ret != _size) {
          return returnError(HTTPC_ERROR_STREAM_WRITE);
        }
        break;
      }

      // read trailing \r\n at the end of the chunk
      char buf[2];
      auto trailing_seq_len = _client->readBytes((uint8_t *)buf, 2);
      if (trailing_seq_len != 2 || buf[0] != '\r' || buf[1] != '\n') {
        return returnError(HTTPC_ERROR_READ_TIMEOUT);
      }

      delay(0);
    }
  } else {
    return returnError(HTTPC_ERROR_ENCODING);
  }

  //    end();
  disconnect(true);
  return ret;
}

/**
 * return all payload as String (may need lot of ram or trigger out of memory!)
 * @return String
 */
String HTTPClient::getString(void) {
  // _size can be -1 when Server sends no Content-Length header
  if (_size > 0 || _size == -1) {
    StreamString sstring;
    // try to reserve needed memory (noop if _size == -1)
    if (sstring.reserve((_size + 1))) {
      writeToStream(&sstring);
      return sstring;
    } else {
      log_d("not enough memory to reserve a string! need: %d", (_size + 1));
    }
  }

  return "";
}

/**
 * converts error code to String
 * @param error int
 * @return String
 */
String HTTPClient::errorToString(int error) {
  switch (error) {
    case HTTPC_ERROR_CONNECTION_REFUSED:  return F("connection refused");
    case HTTPC_ERROR_SEND_HEADER_FAILED:  return F("send header failed");
    case HTTPC_ERROR_SEND_PAYLOAD_FAILED: return F("send payload failed");
    case HTTPC_ERROR_NOT_CONNECTED:       return F("not connected");
    case HTTPC_ERROR_CONNECTION_LOST:     return F("connection lost");
    case HTTPC_ERROR_NO_STREAM:           return F("no stream");
    case HTTPC_ERROR_NO_HTTP_SERVER:      return F("no HTTP server");
    case HTTPC_ERROR_TOO_LESS_RAM:        return F("too less ram");
    case HTTPC_ERROR_ENCODING:            return F("Transfer-Encoding not supported");
    case HTTPC_ERROR_STREAM_WRITE:        return F("Stream write error");
    case HTTPC_ERROR_READ_TIMEOUT:        return F("read Timeout");
    default:                              return String();
  }
}

void HTTPClient::removeHeader(const String &name) {
  String target = name;
  target.trim();
  if (target.length() == 0 || _headers.length() == 0) {
    return;
  }
  int lineStart = 0;
  while (lineStart < (int)_headers.length()) {
    int lineEnd = _headers.indexOf('\n', lineStart);
    int nextStart = (lineEnd >= 0) ? (lineEnd + 1) : (int)_headers.length();
    int colon = _headers.indexOf(':', lineStart);
    if (colon > lineStart && colon < nextStart) {
      String lineName = _headers.substring(lineStart, colon);
      lineName.trim();
      if (lineName.equalsIgnoreCase(target)) {
        _headers.remove(lineStart, nextStart - lineStart);
        continue;
      }
    }
    lineStart = nextStart;
  }
}

/**
 * adds Header to the request
 * @param name
 * @param value
 * @param first
 */
void HTTPClient::addHeader(const String &name, const String &value, bool first, bool replace) {
  // not allow set of Header handled by code
  const bool hasActiveAuth = (_urlAuthorization.length() > 0) || (_useStoredAuth && _base64Authorization.length() > 0);
  if (
    !name.equalsIgnoreCase(F("Connection")) && !name.equalsIgnoreCase(F("User-Agent")) && !name.equalsIgnoreCase(F("Accept-Encoding"))
    && !name.equalsIgnoreCase(F("Host")) && !(name.equalsIgnoreCase(F("Authorization")) && hasActiveAuth)
  ) {

    if (replace) {
      removeHeader(name);
    }

    String headerLine = name;
    headerLine += ": ";
    headerLine += value;
    headerLine += "\r\n";
    if (first) {
      _headers = headerLine + _headers;
    } else {
      _headers += headerLine;
    }
  }
}

void HTTPClient::collectAllHeaders(bool collectAll) {
  _collectAllHeaders = collectAll;
}

void HTTPClient::collectHeaders(const char *headerKeys[], const size_t headerKeysCount) {
  if (_collectAllHeaders) {
    log_w("collectHeaders is ignored when collectAllHeaders is set");
    return;
  }
  _currentHeaders.clear();
  _currentHeaders.resize(headerKeysCount);
  for (size_t i = 0; i < headerKeysCount; i++) {
    _currentHeaders[i].key = headerKeys[i];
  }
}

String HTTPClient::header(const char *name) {
  for (size_t i = 0; i < _currentHeaders.size(); ++i) {
    if (_currentHeaders[i].key.equalsIgnoreCase(name)) {
      return _currentHeaders[i].value;
    }
  }
  return String();
}

String HTTPClient::header(size_t i) {
  if (i < _currentHeaders.size()) {
    return _currentHeaders[i].value;
  }
  return String();
}

String HTTPClient::headerName(size_t i) {
  if (i < _currentHeaders.size()) {
    return _currentHeaders[i].key;
  }
  return String();
}

int HTTPClient::headers() {
  return _currentHeaders.size();
}

bool HTTPClient::hasHeader(const char *name) {
  for (size_t i = 0; i < _currentHeaders.size(); ++i) {
    if ((_currentHeaders[i].key.equalsIgnoreCase(name)) && (_currentHeaders[i].value.length() > 0)) {
      return true;
    }
  }
  return false;
}

/**
 * init TCP connection and handle ssl verify if needed
 * @return true if connection is ok
 */
bool HTTPClient::connect(void) {
  if (connected()) {
    if (_reuse) {
      log_d("already connected, reusing connection");
      while (_client->available() > 0) {
        _client->read();
      }
      return true;
    }
    // HTTP/1.0 and Connection: close cannot reuse the socket. The previous
    // response (including a 302 with no body) may still look "connected"
    // because the peer FIN has not been observed yet. Sending the next
    // request on that socket — typical after a redirect — fails.
    log_d("already connected, closing because reuse is disabled");
    _client->stop();
  }

  if (!getClient()) {
    log_d("HTTPClient::begin was not called or returned error");
    return false;
  }
  if (!_client->connect(_host.c_str(), _port, _connectTimeout)) {
    log_d("failed connect to %s:%u", _host.c_str(), _port);
    return false;
  }

  // set Timeout for NetworkClient and for Stream::readBytesUntil() and Stream::readStringUntil()
  _client->setTimeout(_tcpTimeout);

  log_d(" connected to %s:%u", _host.c_str(), _port);

  /*
#ifdef ESP8266
    _client->setNoDelay(true);
#endif
 */
  return connected();
}

/**
 * sends HTTP request header
 * @param type (GET, POST, ...)
 * @return status
 */
bool HTTPClient::sendHeader(const char *type) {
  if (!connected()) {
    return false;
  }

  String header = String(type) + " " + _uri + F(" HTTP/1.");

  if (_useHTTP10) {
    header += "0";
  } else {
    header += "1";
  }

  // RFC 3986 / RFC 7230: IPv6 literals in Host must be bracketed (once).
  header += String(F("\r\nHost: "));
  if (_host.startsWith("[")) {
    header += _host;
  } else if (_host.indexOf(':') >= 0) {
    header += '[';
    header += _host;
    header += ']';
  } else {
    header += _host;
  }
  if (_port != 80 && _port != 443) {
    header += ':';
    header += String(_port);
  }
  header += String(F("\r\nUser-Agent: ")) + _userAgent + F("\r\nConnection: ");

  if (_reuse) {
    header += F("keep-alive");
  } else {
    header += F("close");
  }
  header += "\r\n";

  if (!_useHTTP10) {
    header += String(F("Accept-Encoding: ")) + _acceptEncoding + F("\r\n");
  }

  if (_urlAuthorization.length() > 0) {
    String authValue = _urlAuthorization;
    authValue.replace("\n", "");
    header += F("Authorization: Basic ");
    header += authValue;
    header += "\r\n";
  } else if (_useStoredAuth && _base64Authorization.length() > 0) {
    _base64Authorization.replace("\n", "");
    header += F("Authorization: ");
    header += _authorizationType;
    header += " ";
    header += _base64Authorization;
    header += "\r\n";
  }

  String jarCookies;
  if (_cookieJar && generateCookieString(&jarCookies)) {
    String mergedCookies;
    int lineStart = 0;
    while (lineStart < (int)_headers.length()) {
      int lineEnd = _headers.indexOf("\r\n", lineStart);
      if (lineEnd < 0) {
        lineEnd = _headers.length();
      }
      String line = _headers.substring(lineStart, lineEnd);
      int colon = line.indexOf(':');
      if (colon > 0 && line.substring(0, colon).equalsIgnoreCase("Cookie")) {
        String manualValue = line.substring(colon + 1);
        manualValue.trim();
        if (manualValue.length() > 0) {
          if (mergedCookies.length() > 0) {
            mergedCookies += "; ";
          }
          mergedCookies += manualValue;
        }
      } else if (line.length() > 0) {
        header += line + "\r\n";
      }
      lineStart = lineEnd + 2;
    }
    if (mergedCookies.length() > 0) {
      mergedCookies += "; ";
    }
    mergedCookies += jarCookies;
    header += "Cookie: " + mergedCookies + "\r\n\r\n";
  } else {
    header += _headers + "\r\n";
  }

  return (_client->write((const uint8_t *)header.c_str(), header.length()) == header.length());
}

/**
 * reads the response from the server
 * @return int http code
 */
int HTTPClient::handleHeaderResponse() {

  if (!connected()) {
    return HTTPC_ERROR_NOT_CONNECTED;
  }

  _returnCode = 0;
  _size = -1;
  _canReuse = _reuse;
  _location.clear();

  String transferEncoding;

  _transferEncoding = HTTPC_TE_IDENTITY;
  unsigned long lastDataTime = millis();
  bool firstLine = true;
  String date;
  std::vector<String> setCookieHeaders;

  while (connected()) {
    size_t len = _client->available();
    if (len > 0) {
      String headerLine = _client->readStringUntil('\n');
      headerLine.trim();  // remove \r

      lastDataTime = millis();

      log_v("RX: '%s'", headerLine.c_str());

      if (firstLine) {
        firstLine = false;
        if (_canReuse && headerLine.startsWith("HTTP/1.")) {
          _canReuse = (headerLine[sizeof "HTTP/1." - 1] != '0');
        }
        int codePos = headerLine.indexOf(' ') + 1;
        _returnCode = headerLine.substring(codePos, headerLine.indexOf(' ', codePos)).toInt();
      } else if (headerLine.indexOf(':')) {
        String headerName = headerLine.substring(0, headerLine.indexOf(':'));
        String headerValue = headerLine.substring(headerLine.indexOf(':') + 1);
        headerValue.trim();

        if (headerName.equalsIgnoreCase("Date")) {
          date = headerValue;
        }

        if (headerName.equalsIgnoreCase("Content-Length")) {
          _size = headerValue.toInt();
        }

        if (_canReuse && headerName.equalsIgnoreCase("Connection")) {
          if (headerValue.indexOf("close") >= 0 && headerValue.indexOf("keep-alive") < 0) {
            _canReuse = false;
          }
        }

        if (headerName.equalsIgnoreCase("Transfer-Encoding")) {
          transferEncoding = headerValue;
        }

        if (headerName.equalsIgnoreCase("Location")) {
          _location = headerValue;
        }

        if (headerName.equalsIgnoreCase("Set-Cookie") && _cookieJar) {
          setCookieHeaders.push_back(headerValue);
        }

        if (_collectAllHeaders && headerName.length() > 0) {
          _currentHeaders.push_back({headerName, headerValue});
        } else {
          for (size_t i = 0; i < _currentHeaders.size(); ++i) {
            if (_currentHeaders[i].key.equalsIgnoreCase(headerName)) {
              _currentHeaders[i].value = headerValue;
              break;  // We found a match, stop looking
            }
          }
        }
      }

      if (headerLine == "") {
        for (const String &cookieHeader : setCookieHeaders) {
          setCookie(date, cookieHeader);
        }
        log_d("code: %d", _returnCode);

        if (_size > 0) {
          log_d("size: %d", _size);
        }

        if (transferEncoding.length() > 0) {
          log_d("Transfer-Encoding: %s", transferEncoding.c_str());
          if (transferEncoding.equalsIgnoreCase("chunked")) {
            _transferEncoding = HTTPC_TE_CHUNKED;
          } else if (transferEncoding.equalsIgnoreCase("identity")) {
            _transferEncoding = HTTPC_TE_IDENTITY;
          } else {
            return HTTPC_ERROR_ENCODING;
          }
        } else {
          _transferEncoding = HTTPC_TE_IDENTITY;
        }

        if (_returnCode) {
          return _returnCode;
        } else {
          log_d("Remote host is not an HTTP Server!");
          return HTTPC_ERROR_NO_HTTP_SERVER;
        }
      }

    } else {
      if ((millis() - lastDataTime) > _tcpTimeout) {
        return HTTPC_ERROR_READ_TIMEOUT;
      }
      delay(10);
    }
  }

  return HTTPC_ERROR_CONNECTION_LOST;
}

/**
 * write one Data Block to Stream
 * @param stream Stream *
 * @param size int
 * @return < 0 = error >= 0 = size written
 */
int HTTPClient::writeToStreamDataBlock(Stream *stream, int size) {
  int buff_size = HTTP_TCP_RX_BUFFER_SIZE;
  int len = size;
  int bytesWritten = 0;

  // if possible create smaller buffer then HTTP_TCP_RX_BUFFER_SIZE
  if ((len > 0) && (len < buff_size)) {
    buff_size = len;
  }

  // create buffer for read
  uint8_t *buff = (uint8_t *)malloc(buff_size);

  if (buff) {
    // a server gone silent without closing stays connected(): give up
    // after _tcpTimeout without data, as handleHeaderResponse() does
    unsigned long lastDataTime = millis();

    // read all data from server
    while (connected() && (len > 0 || len == -1)) {

      // get available data size
      size_t sizeAvailable = buff_size;
      if (len < 0) {
        sizeAvailable = _client->available();
      }

      if (sizeAvailable) {

        int readBytes = sizeAvailable;

        // read only the asked bytes
        if (len > 0 && readBytes > len) {
          readBytes = len;
        }

        // not read more the buffer can handle
        if (readBytes > buff_size) {
          readBytes = buff_size;
        }

        // stop if no more reading
        if (readBytes == 0) {
          break;
        }

        // read data
        int bytesRead = _client->readBytes(buff, readBytes);

        // readBytes() returns nothing once the stream timeout passes without
        // data, or at once over TLS when nothing has arrived yet
        if (bytesRead == 0) {
          if ((millis() - lastDataTime) >= _tcpTimeout) {
            log_w("read timeout after %d bytes", bytesWritten);
            free(buff);
            return HTTPC_ERROR_READ_TIMEOUT;
          }
          delay(1);
          continue;
        }
        lastDataTime = millis();

        // write it to Stream
        int bytesWrite = stream->write(buff, bytesRead);
        bytesWritten += bytesWrite;

        // are all Bytes a written to stream ?
        if (bytesWrite != bytesRead) {
          log_d("short write asked for %d but got %d retry...", bytesRead, bytesWrite);

          // check for write error
          if (stream->getWriteError()) {
            log_d("stream write error %d", stream->getWriteError());

            //reset write error for retry
            stream->clearWriteError();
          }

          // some time for the stream
          delay(1);

          int leftBytes = (bytesRead - bytesWrite);

          // retry to send the missed bytes
          bytesWrite = stream->write((buff + bytesWrite), leftBytes);
          bytesWritten += bytesWrite;

          if (bytesWrite != leftBytes) {
            // failed again
            log_w("short write asked for %d but got %d failed.", leftBytes, bytesWrite);
            free(buff);
            return HTTPC_ERROR_STREAM_WRITE;
          }
        }

        // check for write error
        if (stream->getWriteError()) {
          log_w("stream write error %d", stream->getWriteError());
          free(buff);
          return HTTPC_ERROR_STREAM_WRITE;
        }

        // count bytes to read left
        if (len > 0) {
          len -= bytesRead;
        }

        delay(0);
      } else {
        if ((millis() - lastDataTime) >= _tcpTimeout) {
          log_w("read timeout after %d bytes", bytesWritten);
          free(buff);
          return HTTPC_ERROR_READ_TIMEOUT;
        }
        delay(1);
      }
    }

    free(buff);

    log_v("connection closed or file end (written: %d).", bytesWritten);

    if ((size > 0) && (size != bytesWritten)) {
      log_d("bytesWritten %d and size %d mismatch!.", bytesWritten, size);
      return HTTPC_ERROR_STREAM_WRITE;
    }

  } else {
    log_w("too less ram! need %d", buff_size);
    return HTTPC_ERROR_TOO_LESS_RAM;
  }

  return bytesWritten;
}

/**
 * called to handle error return, may disconnect the connection if still exists
 * @param error
 * @return error
 */
int HTTPClient::returnError(int error) {
  if (error < 0) {
    log_w("error(%d): %s", error, errorToString(error).c_str());
    if (connected()) {
      log_d("tcp stop");
      _client->stop();
    }
  }
  return error;
}

void HTTPClient::setFollowRedirects(followRedirects_t follow) {
  _followRedirects = follow;
}

void HTTPClient::setRedirectLimit(uint16_t limit) {
  _redirectLimit = limit;
}

/**
 * set the URL to a new value. Handy for following redirects.
 * @param url
 */
bool HTTPClient::setURL(const String &url) {
  if (url.length() == 0) {
    return false;
  }

  // Origin-form relative path ("/path", excluding "//authority") keeps current host and port.
  if (url[0] == '/' && (url.length() == 1 || url[1] != '/')) {
    if (_size > 0 || _transferEncoding != HTTPC_TE_IDENTITY) {
      _canReuse = false;
    }
    _uri = url;
    _returnCode = 0;
    _size = -1;
    disconnect(true);
    return true;
  }

  String resolvedUrl = url.startsWith("//") ? (_protocol + ':' + url) : url;
  int colon = resolvedUrl.indexOf(':');
  if (colon <= 0 || !resolvedUrl.substring(0, colon).equalsIgnoreCase(_protocol)) {
    log_d("new URL not the same protocol, expected '%s', URL: '%s'\n", _protocol.c_str(), url.c_str());
    return false;
  }

  String previousHost = _host;
  uint16_t previousPort = _port;
  String previousUrlAuth = _urlAuthorization;

  if (!beginInternal(resolvedUrl, _protocol.c_str())) {
    _urlAuthorization = previousUrlAuth;
    return false;
  }

  // An unconsumed redirect response body cannot be left on a reused socket.
  if (_size > 0 || _transferEncoding != HTTPC_TE_IDENTITY) {
    _canReuse = false;
  }
  _returnCode = 0;
  _size = -1;
  disconnect(true);

  if (_host.equalsIgnoreCase(previousHost) && _port == previousPort) {
    if (_urlAuthorization.length() == 0) {
      _urlAuthorization = previousUrlAuth;
    }
  } else {
    _useStoredAuth = false;
    removeHeader("Authorization");
    removeHeader("Proxy-Authorization");
    removeHeader("Cookie");
  }
  return true;
}

const String &HTTPClient::getLocation(void) {
  return _location;
}

void HTTPClient::setCookieJar(CookieJar *cookieJar) {
  _cookieJar = cookieJar;
}

void HTTPClient::resetCookieJar() {
  _cookieJar = nullptr;
}

void HTTPClient::clearAllCookies() {
  if (_cookieJar) {
    _cookieJar->clear();
  }
}

static time_t currentGmtTime() {
  time_t now_utc = time(NULL);
  return (now_utc < 0) ? (time_t)0 : now_utc;
}

static int64_t currentMonotonicMs() {
  return esp_timer_get_time() / 1000LL;
}

// Convert broken-down GMT/UTC calendar fields to Unix epoch seconds without TZ/DST side effects.
static time_t tmToTimeGmt(int year, int month1To12, int mday, int hour, int minute, int second) {
  int64_t y = year - (month1To12 <= 2 ? 1 : 0);
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  uint32_t yoe = (uint32_t)(y - era * 400);
  uint32_t doy = (153 * (month1To12 + (month1To12 > 2 ? -3 : 9)) + 2) / 5 + mday - 1;
  uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  int64_t days = era * 146097 + (int64_t)doe - 719468;
  int64_t secs = days * 86400 + hour * 3600 + minute * 60 + second;
  return (secs < 0) ? (time_t)0 : (time_t)secs;
}

static bool parseHttpDateGmt(const String &dateStr, time_t &outTime) {
  if (dateStr.length() == 0) {
    return false;
  }
  // RFC 9110 section 5.6.7 / RFC 6265 section 5.1.1: IMF-fixdate, Netscape dash, RFC 850, and asctime().
  static const char *const kFormats[] = {
    "%a, %d %b %Y %H:%M:%S",
    "%a, %d-%b-%Y %H:%M:%S",
    "%A, %d-%b-%Y %H:%M:%S",
    "%a, %d-%b-%y %H:%M:%S",
    "%A, %d-%b-%y %H:%M:%S",
    "%a %b %d %H:%M:%S %Y",
  };
  for (size_t i = 0; i < sizeof(kFormats) / sizeof(kFormats[0]); ++i) {
    struct tm tm = {};
    if (strptime(dateStr.c_str(), kFormats[i], &tm) != nullptr) {
      int year = tm.tm_year + 1900;
      if (year >= 0 && year <= 69) {
        year += 2000;
      } else if (year >= 70 && year <= 99) {
        year += 1900;
      }
      if (year < 1601 || tm.tm_mon < 0 || tm.tm_mon > 11 || tm.tm_mday < 1 || tm.tm_mday > 31) {
        return false;
      }
      outTime = tmToTimeGmt(year, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
      return true;
    }
  }
  return false;
}

static bool parseCookieMaxAge(const String &s, time_t &outDuration) {
  if (s.length() == 0) {
    return false;
  }
  size_t idx = 0;
  bool negative = false;
  if (s[0] == '-') {
    negative = true;
    idx = 1;
  }
  if (idx >= s.length()) {
    return false;
  }
  int64_t acc = 0;
  for (; idx < s.length(); ++idx) {
    if (!isDigit(s[idx])) {
      return false;
    }
    acc = acc * 10 + (s[idx] - '0');
    if (acc > 0x3FFFFFFF) {
      acc = 0x3FFFFFFF;
    }
  }
  outDuration = negative ? (time_t)0 : (time_t)acc;
  return true;
}

static bool isCookieHostIpLiteral(const String &host) {
  if (host.length() == 0) {
    return false;
  }
  if (host.indexOf(':') >= 0) {
    return true;
  }
  IPAddress ip;
  if (ip.fromString(host)) {
    return true;
  }
  // RFC 1123 / RFC 3696 forbid all-numeric top-level DNS labels, so any host
  // ending in an all-digit label (including shorthand IPv4 like "10.0.1") is non-DNS.
  int lastDot = host.lastIndexOf('.');
  size_t start = (lastDot >= 0) ? (size_t)(lastDot + 1) : 0;
  if (start >= host.length()) {
    return false;
  }
  for (size_t i = start; i < host.length(); ++i) {
    if (!isDigit(host[i])) {
      return false;
    }
  }
  return true;
}

static bool cookieDomainMatches(const String &requestHost, const String &cookieDomain, bool hostOnly) {
  if (requestHost.length() == 0 || cookieDomain.length() == 0) {
    return false;
  }
  String domain = cookieDomain;
  if (!hostOnly && domain.startsWith(".")) {
    domain.remove(0, 1);
  }
  if (domain.length() == 0) {
    return false;
  }
  if (requestHost.equalsIgnoreCase(domain)) {
    return true;
  }
  if (hostOnly || isCookieHostIpLiteral(requestHost)) {
    return false;
  }
  // Multi-label domain required for suffix matching (RFC 6265 section 5.1.3).
  if (domain.indexOf('.') <= 0 || requestHost.length() <= domain.length()) {
    return false;
  }
  size_t offset = requestHost.length() - domain.length();
  if (requestHost[offset - 1] != '.') {
    return false;
  }
  return strcasecmp(requestHost.c_str() + offset, domain.c_str()) == 0;
}

static String defaultCookiePath(const String &uri) {
  int q = uri.indexOf('?');
  String path = (q >= 0) ? uri.substring(0, q) : uri;
  if (path.length() == 0 || path[0] != '/') {
    return "/";
  }
  int lastSlash = path.lastIndexOf('/');
  if (lastSlash <= 0) {
    return "/";
  }
  return path.substring(0, lastSlash);
}

static bool cookiePathMatches(const String &requestUri, const String &cookiePath) {
  if (cookiePath.length() == 0 || cookiePath == "/") {
    return true;
  }
  int q = requestUri.indexOf('?');
  String reqPath = (q >= 0) ? requestUri.substring(0, q) : requestUri;
  if (reqPath.length() == 0) {
    reqPath = "/";
  }
  if (reqPath == cookiePath) {
    return true;
  }
  if (!reqPath.startsWith(cookiePath)) {
    return false;
  }
  return cookiePath.endsWith("/") || reqPath[cookiePath.length()] == '/';
}

static bool isCookieExpired(const Cookie &cookie, time_t nowGmt, int64_t nowMonoMs) {
  if (cookie.max_age.valid) {
    if (cookie.max_age.duration <= 0) {
      return true;
    }
    if (cookie.has_received_at) {
      const int64_t elapsedSec = (nowMonoMs - cookie.received_at_ms) / 1000LL;
      return nowMonoMs >= cookie.received_at_ms && elapsedSec >= (int64_t)cookie.max_age.duration;
    }
    return nowGmt >= cookie.date && (nowGmt - cookie.date) >= cookie.max_age.duration;
  }
  if (cookie.expires.valid) {
    return cookie.expires.date <= nowGmt;
  }
  return false;
}

void HTTPClient::setCookie(String date, String headerValue) {
  if (!_cookieJar) {
    return;
  }

  Cookie cookie;
  time_t now_gmt = currentGmtTime();
  int64_t now_mono_ms = currentMonotonicMs();
  cookie.received_at_ms = now_mono_ms;
  cookie.has_received_at = true;
  if (!parseHttpDateGmt(date, cookie.date)) {
    cookie.date = now_gmt;
  }

  int semi = headerValue.indexOf(';');
  String nameValue = (semi >= 0) ? headerValue.substring(0, semi) : headerValue;
  int eq = nameValue.indexOf('=');
  if (eq <= 0) {
    return;  // invalid cookie header (missing '=' or empty name)
  }

  cookie.name = nameValue.substring(0, eq);
  cookie.name.trim();
  if (cookie.name.length() == 0) {
    return;
  }
  cookie.value = nameValue.substring(eq + 1);
  cookie.value.trim();

  bool hasDomainAttr = false;
  String rawDomain;
  bool hasPathAttr = false;
  String rawPath;

  int pos = (semi >= 0) ? (semi + 1) : (int)headerValue.length();
  while (pos < (int)headerValue.length()) {
    int nextSemi = headerValue.indexOf(';', pos);
    String attr = (nextSemi >= 0) ? headerValue.substring(pos, nextSemi) : headerValue.substring(pos);
    pos = (nextSemi >= 0) ? (nextSemi + 1) : (int)headerValue.length();
    attr.trim();
    if (attr.length() == 0) {
      continue;
    }

    int attrEq = attr.indexOf('=');
    String attrName = (attrEq >= 0) ? attr.substring(0, attrEq) : attr;
    String attrVal = (attrEq >= 0) ? attr.substring(attrEq + 1) : String();
    attrName.trim();
    attrVal.trim();

    if (attrName.equalsIgnoreCase(F("Expires")) && attrEq >= 0) {
      time_t expDate = 0;
      if (parseHttpDateGmt(attrVal, expDate)) {
        cookie.expires.date = expDate;
        cookie.expires.valid = true;
      }
    } else if (attrName.equalsIgnoreCase(F("Max-Age")) && attrEq >= 0) {
      time_t duration = 0;
      if (parseCookieMaxAge(attrVal, duration)) {
        cookie.max_age.duration = duration;
        cookie.max_age.valid = true;
      }
    } else if (attrName.equalsIgnoreCase(F("Domain")) && attrEq >= 0) {
      // RFC 6265 section 5.2.3: ignore empty Domain attribute.
      if (attrVal.length() > 0) {
        hasDomainAttr = true;
        rawDomain = attrVal;
      }
    } else if (attrName.equalsIgnoreCase(F("Path")) && attrEq >= 0) {
      if (attrVal.length() > 0 && attrVal[0] == '/') {
        hasPathAttr = true;
        rawPath = attrVal;
      }
    } else if (attrName.equalsIgnoreCase(F("HttpOnly"))) {
      cookie.http_only = true;
    } else if (attrName.equalsIgnoreCase(F("Secure"))) {
      cookie.secure = true;
    }
  }

  cookie.host = _host;
  cookie.host.toLowerCase();
  if (hasDomainAttr) {
    if (rawDomain.startsWith(".")) {
      rawDomain.remove(0, 1);
    }
    rawDomain.toLowerCase();
    if (rawDomain.length() == 0 || rawDomain.startsWith(".") || rawDomain.endsWith(".")) {
      return;
    }
    if (!cookieDomainMatches(cookie.host, rawDomain, false)) {
      return;  // server tries to set a cookie on a different domain; ignore it
    }
    cookie.domain = rawDomain;
    cookie.host_only = isCookieHostIpLiteral(cookie.host) || (rawDomain.indexOf('.') <= 0);
  } else {
    cookie.domain = cookie.host;
    cookie.host_only = true;
  }

  cookie.path = hasPathAttr ? rawPath : defaultCookiePath(_uri);

  const bool expired = isCookieExpired(cookie, now_gmt, now_mono_ms);
  bool found = false;
  for (auto c = _cookieJar->begin(); c != _cookieJar->end();) {
    String existingPath = c->path.length() ? c->path : String("/");
    if (c->domain.equalsIgnoreCase(cookie.domain) && c->name == cookie.name && existingPath == cookie.path) {
      if (expired) {
        c = _cookieJar->erase(c);
      } else {
        *c = cookie;
        ++c;
      }
      found = true;
    } else {
      ++c;
    }
  }

  if (!found && !expired) {
    _cookieJar->push_back(cookie);
  }
}

bool HTTPClient::generateCookieString(String *cookieString) {
  if (!cookieString) {
    return false;
  }
  *cookieString = "";
  if (!_cookieJar) {
    return false;
  }

  time_t now_gmt = currentGmtTime();
  int64_t now_mono_ms = currentMonotonicMs();
  bool found = false;

  for (auto c = _cookieJar->begin(); c != _cookieJar->end();) {
    if (isCookieExpired(*c, now_gmt, now_mono_ms)) {
      c = _cookieJar->erase(c);
      continue;
    }
    if (cookieDomainMatches(_host, c->domain, c->host_only) && cookiePathMatches(_uri, c->path) && (!c->secure || _secure)) {
      if (cookieString->length() > 0) {
        *cookieString += F("; ");
      }
      *cookieString += c->name;
      *cookieString += '=';
      *cookieString += c->value;
      found = true;
    }
    ++c;
  }

  return found;
}

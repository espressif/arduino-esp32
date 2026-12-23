/*
 * Shared serial command dispatcher for validation sketches.
 *
 * A sketch declares a table of named test cases and calls testSelectorPoll()
 * from loop(). The host selects exactly one case per command, so each pytest
 * test can run on its own without replaying earlier cases.
 *
 * Host to DUT commands (newline terminated):
 *   NAME <id>             call onName(id), reply "OK NAME <id>"
 *   RESET                 call onReset(), reply "OK RESET" or "ERR RESET"
 *   LIST                  reply "CASES <name1> <name2> ..."
 *   RUN <case> [args]     reply "BEGIN <case>", run the case, reply
 *                         "RESULT <case> PASS|FAIL|SKIP"
 *
 * The DUT announces itself with testSelectorPrintReady():
 *   BOOT_READY role=<role> target=<target> stack=<stack> addr=<addr> caps=<caps>
 *
 * Include it from the sketch with a relative path, for example
 * #include "../common/test_selector.h" or #include "../../common/test_selector.h".
 * The header is self-contained and uses no heap.
 */

#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef TEST_SELECTOR_LINE_BUF_SIZE
#define TEST_SELECTOR_LINE_BUF_SIZE 128
#endif

enum TestSelectorStatus { TEST_SELECTOR_PASS = 0, TEST_SELECTOR_FAIL = 1, TEST_SELECTOR_SKIP = 2 };

typedef TestSelectorStatus (*TestSelectorFn)(const char *args);

struct TestSelectorCase {
  const char *name;
  TestSelectorFn fn;
};

// Line assembly state shared by the reader functions. Bytes are kept across
// calls so a line split over several loop iterations is not lost.
struct TestSelectorReader {
  char buf[TEST_SELECTOR_LINE_BUF_SIZE];
  size_t len;
  bool overflow;
};

// Plain inline (not static) so every translation unit shares one reader.
inline TestSelectorReader &testSelectorReader() {
  static TestSelectorReader reader = {{0}, 0, false};
  return reader;
}

static inline bool testSelectorIsSpace(char c) {
  return c == ' ' || c == '\t';
}

// Removes \r, \n, spaces and tabs from both ends of a NUL terminated string.
static inline void testSelectorTrim(char *s) {
  size_t start = 0;
  while (s[start] != '\0' && (testSelectorIsSpace(s[start]) || s[start] == '\r' || s[start] == '\n')) {
    start++;
  }
  if (start > 0) {
    memmove(s, s + start, strlen(s + start) + 1);
  }
  size_t n = strlen(s);
  while (n > 0 && (testSelectorIsSpace(s[n - 1]) || s[n - 1] == '\r' || s[n - 1] == '\n')) {
    s[--n] = '\0';
  }
}

// Copies src into dst, truncating to fit dstSize, and always NUL terminates.
static inline void testSelectorCopy(char *dst, size_t dstSize, const char *src) {
  if (dst == nullptr || dstSize == 0) {
    return;
  }
  size_t n = strlen(src);
  if (n >= dstSize) {
    n = dstSize - 1;
  }
  memcpy(dst, src, n);
  dst[n] = '\0';
}

// Reads available serial bytes into the shared line buffer. Returns true once a
// complete line is stored in out (trimmed). Lines longer than the buffer are
// dropped. '\n' or '\r' ends a line.
static inline bool testSelectorReadLine(char *out, size_t outSize) {
  TestSelectorReader &r = testSelectorReader();
  while (Serial.available() > 0) {
    int c = Serial.read();
    if (c < 0) {
      break;
    }
    if (c == '\n' || c == '\r') {
      if (r.overflow) {
        // Drop the oversized line and keep reading.
        r.overflow = false;
        r.len = 0;
        continue;
      }
      r.buf[r.len] = '\0';
      r.len = 0;
      testSelectorCopy(out, outSize, r.buf);
      testSelectorTrim(out);
      if (out[0] == '\0') {
        continue;
      }
      return true;
    }
    if (r.overflow) {
      continue;
    }
    if (r.len + 1 >= sizeof(r.buf)) {
      r.overflow = true;
      r.len = 0;
      continue;
    }
    r.buf[r.len++] = (char)c;
  }
  return false;
}

// True when line starts with prefix as a whole word, or prefix ends with '=' or ' '.
static inline bool testSelectorPrefixMatches(const char *line, const char *prefix) {
  size_t plen = strlen(prefix);
  if (plen == 0 || strncmp(line, prefix, plen) != 0) {
    return false;
  }
  char last = prefix[plen - 1];
  char next = line[plen];
  return last == '=' || last == ' ' || next == '\0' || testSelectorIsSpace(next);
}

static inline const char *testSelectorStatusName(TestSelectorStatus status) {
  switch (status) {
    case TEST_SELECTOR_PASS: return "PASS";
    case TEST_SELECTOR_SKIP: return "SKIP";
    case TEST_SELECTOR_FAIL:
    default: return "FAIL";
  }
}

static inline void testSelectorPrintReady(const char *role, const char *target, const char *stack, const char *addr, const char *caps) {
  Serial.printf(
    "BOOT_READY role=%s target=%s stack=%s addr=%s caps=%s\n", role != nullptr ? role : "", target != nullptr ? target : "",
    stack != nullptr ? stack : "", addr != nullptr ? addr : "", caps != nullptr ? caps : ""
  );
  Serial.flush();
}

// Waits up to timeoutMs for a line starting with prefix. On a match the text
// after the prefix is trimmed and copied to outBuf, and true is returned.
// Lines with other prefixes are discarded.
// Call it only while testSelectorPoll() is blocked inside a case, since both share the serial reader.
static inline bool testSelectorWaitCmd(const char *prefix, char *outBuf, size_t outBufSize, uint32_t timeoutMs) {
  if (outBuf != nullptr && outBufSize > 0) {
    outBuf[0] = '\0';
  }
  if (prefix == nullptr) {
    return false;
  }
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  uint32_t start = millis();
  for (;;) {
    if (testSelectorReadLine(line, sizeof(line))) {
      if (testSelectorPrefixMatches(line, prefix)) {
        const char *rest = line + strlen(prefix);
        while (testSelectorIsSpace(*rest)) {
          rest++;
        }
        testSelectorCopy(outBuf, outBufSize, rest);
        if (outBuf != nullptr && outBufSize > 0) {
          testSelectorTrim(outBuf);
        }
        return true;
      }
    } else {
      if ((uint32_t)(millis() - start) >= timeoutMs) {
        return false;
      }
      delay(1);
    }
  }
}

// Waits up to timeoutMs for a complete line that equals expected after trimming.
// Other complete lines are discarded. Returns false on timeout.
// Call it only while testSelectorPoll() is blocked inside a case, since both share the serial reader.
static inline bool testSelectorWaitToken(const char *expected, uint32_t timeoutMs) {
  if (expected == nullptr) {
    return false;
  }
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  uint32_t start = millis();
  for (;;) {
    if (testSelectorReadLine(line, sizeof(line))) {
      if (strcmp(line, expected) == 0) {
        return true;
      }
    } else {
      if ((uint32_t)(millis() - start) >= timeoutMs) {
        return false;
      }
      delay(1);
    }
  }
}

// Non-blocking check for a complete trimmed line equal to expected. Feeds the
// bytes available now into the shared reader. Returns true only when a complete
// matching line was read, and false when no line is complete yet or the line differs.
static inline bool testSelectorTryToken(const char *expected) {
  if (expected == nullptr) {
    return false;
  }
  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  if (!testSelectorReadLine(line, sizeof(line))) {
    return false;
  }
  return strcmp(line, expected) == 0;
}

// Waits up to timeoutMs for the host teardown token "CASE_DONE".
static inline bool testSelectorWaitDone(uint32_t timeoutMs) {
  return testSelectorWaitToken("CASE_DONE", timeoutMs);
}

// Handles at most one complete command line without blocking. Call it from loop().
static inline void testSelectorPoll(
  const char *role, const TestSelectorCase *cases, size_t caseCount, void (*onName)(const char *name), TestSelectorStatus (*onReset)(void)
) {
  // Responses are not prefixed with the role. Each DUT has its own serial port.
  (void)role;

  char line[TEST_SELECTOR_LINE_BUF_SIZE];
  if (!testSelectorReadLine(line, sizeof(line))) {
    return;
  }

  if (testSelectorPrefixMatches(line, "NAME")) {
    char *id = line + 4;
    while (testSelectorIsSpace(*id)) {
      id++;
    }
    if (onName != nullptr) {
      onName(id);
    }
    Serial.printf("OK NAME %s\n", id);
    Serial.flush();
    return;
  }

  if (strcmp(line, "RESET") == 0) {
    TestSelectorStatus status = (onReset != nullptr) ? onReset() : TEST_SELECTOR_PASS;
    Serial.printf("%s RESET\n", status == TEST_SELECTOR_FAIL ? "ERR" : "OK");
    Serial.flush();
    return;
  }

  if (strcmp(line, "LIST") == 0) {
    Serial.print("CASES");
    for (size_t i = 0; cases != nullptr && i < caseCount; i++) {
      if (cases[i].name != nullptr) {
        Serial.printf(" %s", cases[i].name);
      }
    }
    Serial.print("\n");
    Serial.flush();
    return;
  }

  if (testSelectorPrefixMatches(line, "RUN")) {
    char *name = line + 3;
    while (testSelectorIsSpace(*name)) {
      name++;
    }
    char *args = name;
    while (*args != '\0' && !testSelectorIsSpace(*args)) {
      args++;
    }
    if (*args != '\0') {
      *args++ = '\0';
      while (testSelectorIsSpace(*args)) {
        args++;
      }
    }
    if (*name == '\0') {
      Serial.print("ERR RUN missing_case\n");
      Serial.flush();
      return;
    }

    const TestSelectorCase *match = nullptr;
    for (size_t i = 0; cases != nullptr && i < caseCount; i++) {
      if (cases[i].name != nullptr && cases[i].fn != nullptr && strcmp(cases[i].name, name) == 0) {
        match = &cases[i];
        break;
      }
    }
    if (match == nullptr) {
      Serial.printf("RESULT %s FAIL unknown_case\n", name);
      Serial.flush();
      return;
    }

    Serial.printf("BEGIN %s\n", name);
    Serial.flush();
    TestSelectorStatus status = match->fn(args);
    Serial.printf("RESULT %s %s\n", name, testSelectorStatusName(status));
    Serial.flush();
    return;
  }

  Serial.printf("ERR unknown_cmd %s\n", line);
  Serial.flush();
}

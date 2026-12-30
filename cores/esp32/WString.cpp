/*
 WString.cpp - String library for Wiring & Arduino
 ...mostly rewritten by Paul Stoffregen...
 Copyright (c) 2009-10 Hernando Barragan.  All rights reserved.
 Copyright 2011, Paul Stoffregen, paul@pjrc.com
 Modified by Ivan Grokhotkov, 2014 - esp8266 support
 Modified by Michael C. Miller, 2015 - esp8266 progmem support

 This library is free software; you can redistribute it and/or
 modify it under the terms of the GNU Lesser General Public
 License as published by the Free Software Foundation; either
 version 2.1 of the License, or (at your option) any later version.

 This library is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 Lesser General Public License for more details.

 You should have received a copy of the GNU Lesser General Public
 License along with this library; if not, write to the Free Software
 Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "Arduino.h"
#include "WString.h"
#include "stdlib_noniso.h"
#include "esp32-hal-log.h"

/*********************************************/
/*  Constructors                             */
/*********************************************/

String::String(const char *cstr) {
  init();
  if (cstr) {
    copy(cstr, strlen(cstr));
  }
}

String::String(const char *cstr, unsigned int length) {
  init();
  if (cstr) {
    copy(cstr, length);
  }
}

String::String(const String &value) {
  init();
  *this = value;
}

#ifdef __GXX_EXPERIMENTAL_CXX0X__
String::String(String &&rval) {
  init();
  move(rval);
}

String::String(StringSumHelper &&rval) {
  init();
  move(rval);
}

String::String(std::initializer_list<char> list) {
  init();
  if (list.size() > 0) {
    copy(list.begin(), list.size());
  }
}
#endif

String::String(char c) {
  init();
  char buf[] = {c, '\0'};
  *this = buf;
}

String::String(unsigned char value, unsigned char base) {
  init();
  char buf[1 + 8 * sizeof(unsigned char)];
  utoa(value, buf, base);
  *this = buf;
}

String::String(int value, unsigned char base) {
  init();
  char buf[2 + 8 * sizeof(int)];
  itoa(value, buf, base);
  *this = buf;
}

String::String(unsigned int value, unsigned char base) {
  init();
  char buf[1 + 8 * sizeof(unsigned int)];
  utoa(value, buf, base);
  *this = buf;
}

String::String(long value, unsigned char base) {
  init();
  char buf[2 + 8 * sizeof(long)];
  ltoa(value, buf, base);
  *this = buf;
}

String::String(unsigned long value, unsigned char base) {
  init();
  char buf[1 + 8 * sizeof(unsigned long)];
  ultoa(value, buf, base);
  *this = buf;
}

String::String(float value, unsigned int decimalPlaces) {
  init();
  char *buf = (char *)malloc(decimalPlaces + 42);
  if (buf) {
    *this = dtostrf(value, (decimalPlaces + 2), decimalPlaces, buf);
    free(buf);
  } else {
    *this = "nan";
    log_e("No enough memory for the operation.");
  }
}

String::String(double value, unsigned int decimalPlaces) {
  init();
  char *buf = (char *)malloc(decimalPlaces + 312);
  if (buf) {
    *this = dtostrf(value, (decimalPlaces + 2), decimalPlaces, buf);
    free(buf);
  } else {
    *this = "nan";
    log_e("No enough memory for the operation.");
  }
}

String::String(long long value, unsigned char base) {
  init();
  char buf[2 + 8 * sizeof(long long)];
  lltoa(value, buf, base);
  *this = buf;
}

String::String(unsigned long long value, unsigned char base) {
  init();
  char buf[1 + 8 * sizeof(unsigned long long)];
  ulltoa(value, buf, base);
  *this = buf;
}

String::~String() {
  invalidate();
}

/*********************************************/
/*  Memory Management                        */
/*********************************************/

inline void String::init(void) {
  setSSO(false);
  setBuffer(nullptr);
  setCapacity(0);
  setLen(0);
}

void String::invalidate(void) {
  if (!isSSO() && wbuffer()) {
    free(wbuffer());
  }
  init();
}

bool String::reserve(unsigned int size) {
  if (buffer() && capacity() >= size) {
    return true;
  }
  if (changeBuffer(size)) {
    if (len() == 0) {
      wbuffer()[0] = 0;
    }
    return true;
  }
  return false;
}

bool String::changeBuffer(unsigned int maxStrLen) {
  // Can we use SSO here to avoid allocation?
  if (maxStrLen < sizeof(sso.buff) - 1) {
    if (isSSO() || !buffer()) {
      // Already using SSO, nothing to do
      size_t oldLen = len();
      setSSO(true);
      setLen(oldLen);
    } else {  // if bufptr && !isSSO()
      // Using bufptr, need to shrink into sso.buff
      char temp[sizeof(sso.buff)];
      memcpy(temp, buffer(), maxStrLen);
      free(wbuffer());
      size_t oldLen = len();
      setSSO(true);
      memcpy(wbuffer(), temp, maxStrLen);
      setLen(oldLen);
    }
    return true;
  }
  // Fallthrough to normal allocator
  size_t newSize = (maxStrLen + 16) & (~0xf);
  // Make sure we can fit newsize in the buffer
  if (newSize > CAPACITY_MAX) {
    return false;
  }
  size_t oldLen = len();
  char *newbuffer = (char *)realloc(isSSO() ? nullptr : wbuffer(), newSize);
  if (newbuffer) {
    size_t oldSize = capacity() + 1;  // include NULL.
    if (isSSO()) {
      // Copy the SSO buffer into allocated space
      memmove(newbuffer, sso.buff, sizeof(sso.buff));
    }
    if (newSize > oldSize) {
      memset(newbuffer + oldSize, 0, newSize - oldSize);
    }
    setSSO(false);
    setCapacity(newSize - 1);
    setBuffer(newbuffer);
    setLen(oldLen);  // Needed in case of SSO where len() never existed
    return true;
  }
  return false;
}

/*********************************************/
/*  Copy and Move                            */
/*********************************************/

String &String::copy(const char *cstr, unsigned int length) {
  if (cstr == nullptr || !reserve(length)) {
    invalidate();
    return *this;
  }
  memmove(wbuffer(), cstr, length);
  setLen(length);
  return *this;
}

#ifdef __GXX_EXPERIMENTAL_CXX0X__
void String::move(String &rhs) {
  if (buffer()) {
    if (capacity() >= rhs.len()) {
      // Use case: When 'reserve()' was called and the first
      // assignment/append is the return value of a function.
      if (rhs.len() && rhs.buffer()) {
        memmove(wbuffer(), rhs.buffer(), rhs.length());
      }
      setLen(rhs.len());
      rhs.invalidate();
      return;
    }
    if (!isSSO()) {
      free(wbuffer());
      setBuffer(nullptr);
    }
  }
  if (rhs.isSSO()) {
    setSSO(true);
    memmove(sso.buff, rhs.sso.buff, sizeof(sso.buff));
  } else {
    setSSO(false);
    setBuffer(rhs.wbuffer());
  }
  setCapacity(rhs.capacity());
  setLen(rhs.len());
  rhs.init();
}
#endif

String &String::operator=(const String &rhs) {
  if (this == &rhs) {
    return *this;
  }
  return copy(rhs.buffer(), rhs.len());
}

#ifdef __GXX_EXPERIMENTAL_CXX0X__
String &String::operator=(String &&rval) {
  if (this != &rval) {
    move(rval);
  }
  return *this;
}

String &String::operator=(StringSumHelper &&rval) {
  if (this != &rval) {
    move(rval);
  }
  return *this;
}
#endif

String &String::operator=(const char *cstr) {
  const uint32_t length = cstr ? strlen(cstr) : 0u;
  return copy(cstr, length);
}

/*********************************************/
/*  concat                                   */
/*********************************************/

bool String::concat(const String &s) {
  // Special case if we're concatting ourself (s += s;) since we may end up
  // realloc'ing the buffer and moving s.buffer in the method called
  if (&s == this) {
    if (s.len() == 0) {
      return true;
    }
    if (!s.buffer()) {
      return false;
    }
    unsigned int newlen = 2 * len();
    if (!reserve(newlen)) {
      return false;
    }
    memmove(wbuffer() + len(), buffer(), len());
    setLen(newlen);
    return true;
  }
  return concat(s.buffer(), s.len());
}

bool String::concat(const char *cstr, unsigned int length) {
  unsigned int newlen = len() + length;
  if (!cstr) {
    return false;
  }
  if (length == 0) {
    return true;
  }
  // reserve() can move the buffer, including the transition out of SSO.
  const uintptr_t sourceAddress = reinterpret_cast<uintptr_t>(cstr);
  const uintptr_t bufferAddress = reinterpret_cast<uintptr_t>(buffer());
  const bool isOwnBuffer = sourceAddress >= bufferAddress && sourceAddress - bufferAddress < len();
  const unsigned int sourceOffset = isOwnBuffer ? sourceAddress - bufferAddress : 0;
  if (!reserve(newlen)) {
    return false;
  }
  if (isOwnBuffer) {
    memmove(wbuffer() + len(), buffer() + sourceOffset, length);
  } else {
    // compatible with source in flash #6367
    memcpy_P(wbuffer() + len(), cstr, length);
  }
  setLen(newlen);
  return true;
}

bool String::concat(const char *cstr) {
  if (!cstr) {
    return false;
  }
  return concat(cstr, strlen(cstr));
}

bool String::concat(char c) {
  char buf[] = {c, '\0'};
  return concat(buf, 1);
}

bool String::concat(unsigned char num) {
  char buf[1 + 3 * sizeof(unsigned char)];
  utoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(int num) {
  char buf[2 + 3 * sizeof(int)];
  itoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(unsigned int num) {
  char buf[1 + 3 * sizeof(unsigned int)];
  utoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(long num) {
  char buf[2 + 3 * sizeof(long)];
  ltoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(unsigned long num) {
  char buf[1 + 3 * sizeof(unsigned long)];
  ultoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(long long num) {
  char buf[2 + 3 * sizeof(long long)];
  lltoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(unsigned long long num) {
  char buf[1 + 3 * sizeof(unsigned long long)];
  ulltoa(num, buf, 10);
  return concat(buf, strlen(buf));
}

bool String::concat(float num) {
  char buf[20];
  char *string = dtostrf(num, 4, 2, buf);
  return concat(string, strlen(string));
}

bool String::concat(double num) {
  char buf[20];
  char *string = dtostrf(num, 4, 2, buf);
  return concat(string, strlen(string));
}

/*********************************************/
/*  Concatenate                              */
/*********************************************/

StringSumHelper &operator+(const StringSumHelper &lhs, const String &rhs) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(rhs.buffer(), rhs.len())) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, const char *cstr) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!cstr || !a.concat(cstr, strlen(cstr))) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, char c) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(c)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, unsigned char num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, int num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, unsigned int num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, long num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, unsigned long num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, float num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, double num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, long long num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

StringSumHelper &operator+(const StringSumHelper &lhs, unsigned long long num) {
  StringSumHelper &a = const_cast<StringSumHelper &>(lhs);
  if (!a.concat(num)) {
    a.invalidate();
  }
  return a;
}

/*********************************************/
/*  Comparison                               */
/*********************************************/

int String::compareTo(const String &s) const {
  if (!buffer() || !s.buffer()) {
    if (s.buffer() && s.len() > 0) {
      return 0 - *(unsigned char *)s.buffer();
    }
    if (buffer() && len() > 0) {
      return *(unsigned char *)buffer();
    }
    return 0;
  }
  // Length is authoritative. strcmp() stops at an embedded NUL, so "a\0b"
  // and "a\0c" used to compare equal.
  const unsigned int n = len() < s.len() ? len() : s.len();
  const int cmp = memcmp(buffer(), s.buffer(), n);
  if (cmp != 0) {
    return cmp;
  }
  if (len() == s.len()) {
    return 0;
  }
  return len() < s.len() ? -1 : 1;
}

bool String::equals(const String &s2) const {
  return (len() == s2.len() && compareTo(s2) == 0);
}

bool String::equals(const char *cstr) const {
  if (cstr == NULL) {
    return len() == 0;
  }
  // A NUL-terminated argument cannot represent bytes after its first NUL.
  // Require the visible length to match before comparing payload bytes.
  if (strlen(cstr) != len()) {
    return false;
  }
  if (len() == 0) {
    return true;
  }
  if (!buffer()) {
    return false;
  }
  return memcmp(buffer(), cstr, len()) == 0;
}

bool String::operator<(const String &rhs) const {
  return compareTo(rhs) < 0;
}

bool String::operator>(const String &rhs) const {
  return compareTo(rhs) > 0;
}

bool String::operator<=(const String &rhs) const {
  return compareTo(rhs) <= 0;
}

bool String::operator>=(const String &rhs) const {
  return compareTo(rhs) >= 0;
}

bool String::equalsIgnoreCase(const String &s2) const {
  if (this == &s2) {
    return true;
  }
  if (len() != s2.len()) {
    return false;
  }
  if (len() == 0) {
    return true;
  }
  if (!buffer() || !s2.buffer()) {
    return false;
  }
  const unsigned char *p1 = reinterpret_cast<const unsigned char *>(buffer());
  const unsigned char *p2 = reinterpret_cast<const unsigned char *>(s2.buffer());
  for (unsigned int i = 0; i < len(); i++) {
    if (tolower(p1[i]) != tolower(p2[i])) {
      return false;
    }
  }
  return true;
}

unsigned char String::equalsConstantTime(const String &s2) const {
  // To avoid possible time-based attacks present function
  // compares given strings in a constant time.
  if (len() != s2.len()) {
    return 0;
  }
  //at this point lengths are the same
  if (len() == 0) {
    return 1;
  }
  //at this point lengths are the same and non-zero
  if (!buffer() || !s2.buffer()) {
    return 0;
  }
  const unsigned char *p1 = reinterpret_cast<const unsigned char *>(buffer());
  const unsigned char *p2 = reinterpret_cast<const unsigned char *>(s2.buffer());
  unsigned char diff = 0;
  for (unsigned int i = 0; i < len(); i++) {
    diff |= static_cast<unsigned char>(p1[i] ^ p2[i]);
  }
  return diff == 0;
}

bool String::startsWith(const String &s2) const {
  return startsWith(s2, 0);
}

bool String::startsWith(const String &s2, unsigned int offset) const {
  // len() - s2.len() underflows when the prefix is longer than the tail.
  // strncmp() would then stop at an embedded NUL and report a match.
  if (s2.len() > len() || offset > len() - s2.len()) {
    return false;
  }
  if (s2.len() == 0) {
    return true;
  }
  if (!buffer() || !s2.buffer()) {
    return false;
  }
  return memcmp(buffer() + offset, s2.buffer(), s2.len()) == 0;
}

bool String::endsWith(const String &s2) const {
  if (s2.len() > len()) {
    return false;
  }
  if (s2.len() == 0) {
    return true;
  }
  if (!buffer() || !s2.buffer()) {
    return false;
  }
  return memcmp(buffer() + (len() - s2.len()), s2.buffer(), s2.len()) == 0;
}

/*********************************************/
/*  Character Access                         */
/*********************************************/

char String::charAt(unsigned int loc) const {
  return operator[](loc);
}

void String::setCharAt(unsigned int loc, char c) {
  if (loc < len()) {
    wbuffer()[loc] = c;
  }
}

char &String::operator[](unsigned int index) {
  static char dummy_writable_char;
  if (index >= len() || !buffer()) {
    dummy_writable_char = 0;
    return dummy_writable_char;
  }
  return wbuffer()[index];
}

char String::operator[](unsigned int index) const {
  if (index >= len() || !buffer()) {
    return 0;
  }
  return buffer()[index];
}

void String::getBytes(unsigned char *buf, unsigned int bufsize, unsigned int index) const {
  if (!bufsize || !buf) {
    return;
  }
  if (index >= len() || !buffer()) {
    buf[0] = 0;
    return;
  }
  unsigned int n = bufsize - 1;
  if (n > len() - index) {
    n = len() - index;
  }
  // strncpy() stops at an embedded NUL and zero-fills the rest of the request.
  memcpy(buf, buffer() + index, n);
  buf[n] = 0;
}

/*********************************************/
/*  Search                                   */
/*********************************************/

int String::indexOf(char c) const {
  return indexOf(c, 0);
}

int String::indexOf(char ch, unsigned int fromIndex) const {
  if (!buffer() || fromIndex >= len()) {
    return -1;
  }
  const char *buf = buffer();
  const void *found = memchr(buf + fromIndex, static_cast<unsigned char>(ch), len() - fromIndex);
  if (found != NULL) {
    return static_cast<const char *>(found) - buf;
  }
  // strchr() reports the terminator. Keep indexOf('\0') == length() when the
  // payload itself has no NUL, so existing callers do not change.
  if (ch == '\0') {
    return static_cast<int>(len());
  }
  return -1;
}

int String::indexOf(const String &s2) const {
  return indexOf(s2, 0);
}

int String::indexOf(const String &s2, unsigned int fromIndex) const {
  if (fromIndex > len()) {
    return -1;
  }
  // strstr() treats a needle that starts with NUL as an empty pattern and
  // matches at fromIndex. An empty needle still matches at fromIndex when
  // that index is inside the string, matching the previous result.
  if (s2.len() == 0) {
    return fromIndex < len() ? static_cast<int>(fromIndex) : -1;
  }
  if (!buffer() || !s2.buffer() || fromIndex >= len() || s2.len() > len() - fromIndex) {
    return -1;
  }
  const char *hay = buffer() + fromIndex;
  const unsigned int hayLen = len() - fromIndex;
  const unsigned int needleLen = s2.len();
  for (unsigned int i = 0; i <= hayLen - needleLen; i++) {
    if (memcmp(hay + i, s2.buffer(), needleLen) == 0) {
      return static_cast<int>(fromIndex + i);
    }
  }
  return -1;
}

int String::lastIndexOf(char theChar) const {
  return lastIndexOf(theChar, len() - 1);
}

int String::lastIndexOf(char ch, unsigned int fromIndex) const {
  if (!buffer() || fromIndex >= len()) {
    return -1;
  }
  // Scan the payload only. strrchr() stops at the first NUL and then rejects
  // the terminator, so an earlier embedded NUL was never reported.
  const char *buf = buffer();
  for (int i = static_cast<int>(fromIndex); i >= 0; i--) {
    if (buf[i] == ch) {
      return i;
    }
  }
  return -1;
}

int String::lastIndexOf(const String &s2) const {
  return lastIndexOf(s2, len() - s2.len());
}

int String::lastIndexOf(const String &s2, unsigned int fromIndex) const {
  if (s2.len() == 0 || len() == 0 || s2.len() > len() || !buffer() || !s2.buffer()) {
    return -1;
  }
  if (fromIndex >= len()) {
    fromIndex = len() - 1;
  }
  unsigned int lastStart = len() - s2.len();
  if (fromIndex < lastStart) {
    lastStart = fromIndex;
  }
  const char *buf = buffer();
  const char *needle = s2.buffer();
  const unsigned int needleLen = s2.len();
  for (int i = static_cast<int>(lastStart); i >= 0; i--) {
    if (memcmp(buf + i, needle, needleLen) == 0) {
      return i;
    }
  }
  return -1;
}

String String::substring(unsigned int left, unsigned int right) const {
  if (left > right) {
    unsigned int temp = right;
    right = left;
    left = temp;
  }
  String out;
  if (left >= len()) {
    return out;
  }
  if (right > len()) {
    right = len();
  }
  out.copy(buffer() + left, right - left);
  return out;
}

/*********************************************/
/*  Modification                             */
/*********************************************/

void String::replace(char find, char replace) {
  if (!buffer()) {
    return;
  }
  char *p = wbuffer();
  for (unsigned int i = 0; i < len(); i++) {
    if (p[i] == find) {
      p[i] = replace;
    }
  }
}

// String content is length-delimited, not NUL-terminated, so a 'find' containing an
// embedded NUL must be matched by length. A plain strstr() only ever sees the prefix
// before that NUL, while the callers below advance the read cursor by the full
// find.len(): the two views disagree, the cursor can run past the end of the buffer,
// and the remaining-length arithmetic then underflows.
static char *findWithin(char *text, unsigned int textLen, const char *find, unsigned int findLen) {
  if (findLen == 0 || findLen > textLen) {
    return nullptr;
  }
  for (unsigned int i = 0; i <= textLen - findLen; i++) {
    if (memcmp(text + i, find, findLen) == 0) {
      return text + i;
    }
  }
  return nullptr;
}

void String::replace(const String &find, const String &replace) {
  if (len() == 0 || find.len() == 0) {
    return;
  }
  int diff = replace.len() - find.len();
  char *readFrom = wbuffer();
  char *foundAt;
  if (diff == 0) {
    unsigned int remaining = len();
    while ((foundAt = findWithin(readFrom, remaining, find.buffer(), find.len())) != NULL) {
      memmove(foundAt, replace.buffer(), replace.len());
      remaining -= (foundAt - readFrom) + find.len();
      readFrom = foundAt + replace.len();
    }
  } else if (diff < 0) {
    char *writeTo = wbuffer();
    unsigned int l = len();
    unsigned int remaining = len();
    while ((foundAt = findWithin(readFrom, remaining, find.buffer(), find.len())) != NULL) {
      unsigned int n = foundAt - readFrom;
      memmove(writeTo, readFrom, n);
      writeTo += n;
      memmove(writeTo, replace.buffer(), replace.len());
      writeTo += replace.len();
      remaining -= n + find.len();
      readFrom = foundAt + find.len();
      l += diff;
    }
    memmove(writeTo, readFrom, len() - (readFrom - buffer()) + 1);
    setLen(l);
  } else {
    // Preserve aliased operands before moving or overwriting the source.
    if (&find == this || &replace == this) {
      const String original(*this);
      if (original.length() == len()) {
        this->replace(&find == this ? original : find, &replace == this ? original : replace);
      }
      return;
    }

    unsigned int size = len();  // compute size needed for result
    unsigned int remaining = len();
    while ((foundAt = findWithin(readFrom, remaining, find.buffer(), find.len())) != NULL) {
      if (static_cast<unsigned int>(diff) > CAPACITY_MAX - size) {
        log_w("String.Replace() Insufficient space to replace string");
        return;
      }
      remaining -= (foundAt - readFrom) + find.len();
      readFrom = foundAt + find.len();
      size += diff;
    }
    if (size == len()) {
      return;
    }
    if (size > capacity() && !changeBuffer(size)) {
      log_w("String.Replace() Insufficient space to replace string");
      return;
    }

    // Move the source to the end of the buffer so the same non-overlapping
    // matches can be replaced from left to right without overwriting unread data.
    char *writeTo = wbuffer();
    readFrom = writeTo + (size - len());
    memmove(readFrom, writeTo, len() + 1);
    const char *end = writeTo + size;
    remaining = len();
    while ((foundAt = findWithin(readFrom, remaining, find.buffer(), find.len())) != NULL) {
      const unsigned int n = foundAt - readFrom;
      memmove(writeTo, readFrom, n);
      writeTo += n;
      memmove(writeTo, replace.buffer(), replace.len());
      writeTo += replace.len();
      remaining -= n + find.len();
      readFrom = foundAt + find.len();
    }
    memmove(writeTo, readFrom, end - readFrom + 1);
    setLen(size);
  }
}

void String::remove(unsigned int index) {
  // Pass the biggest integer as the count. The remove method
  // below will take care of truncating it at the end of the
  // string.
  remove(index, (unsigned int)-1);
}

void String::remove(unsigned int index, unsigned int count) {
  if (index >= len()) {
    return;
  }
  if (count <= 0) {
    return;
  }
  if (count > len() - index) {
    count = len() - index;
  }
  char *writeTo = wbuffer() + index;
  unsigned int newlen = len() - count;
  memmove(writeTo, wbuffer() + index + count, newlen - index);
  setLen(newlen);
  wbuffer()[newlen] = 0;
}

void String::toLowerCase(void) {
  if (!buffer()) {
    return;
  }
  unsigned char *p = reinterpret_cast<unsigned char *>(wbuffer());
  for (unsigned int i = 0; i < len(); i++) {
    p[i] = static_cast<unsigned char>(tolower(p[i]));
  }
}

void String::toUpperCase(void) {
  if (!buffer()) {
    return;
  }
  unsigned char *p = reinterpret_cast<unsigned char *>(wbuffer());
  for (unsigned int i = 0; i < len(); i++) {
    p[i] = static_cast<unsigned char>(toupper(p[i]));
  }
}

void String::trim(void) {
  if (!buffer() || len() == 0) {
    return;
  }
  char *begin = wbuffer();
  char *end = wbuffer() + len();
  while (begin < end && isspace(static_cast<unsigned char>(*begin))) {
    begin++;
  }
  while (end > begin && isspace(static_cast<unsigned char>(*(end - 1)))) {
    end--;
  }
  unsigned int newlen = static_cast<unsigned int>(end - begin);
  if (begin > wbuffer()) {
    memmove(wbuffer(), begin, newlen);
  }
  setLen(newlen);
}

/*********************************************/
/*  Parsing / Conversion                     */
/*********************************************/

long String::toInt(void) const {
  if (buffer()) {
    return atol(buffer());
  }
  return 0;
}

float String::toFloat(void) const {
  if (buffer()) {
    return static_cast<float>(atof(buffer()));
  }
  return 0;
}

double String::toDouble(void) const {
  if (buffer()) {
    return atof(buffer());
  }
  return 0.0;
}

// global empty string to allow returning const String& with nothing

const String emptyString;

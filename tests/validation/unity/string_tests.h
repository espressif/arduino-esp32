/*
 * String concatenation regressions for the existing Unity validation suite.
 * This example code is in the Public Domain (or CC0 licensed, at your option).
 */

#pragma once

#include <Arduino.h>
#include <unity.h>

static void assertString(const char *expected, const String &actual) {
  TEST_ASSERT_EQUAL_UINT(strlen(expected), actual.length());
  TEST_ASSERT_EQUAL_MEMORY(expected, actual.c_str(), strlen(expected) + 1);
}

void test_string_concat_cstr_inline_growth(void) {
  String value("0123456789abc");
  TEST_ASSERT_TRUE(value.concat(value.c_str()));
  assertString("0123456789abc0123456789abc", value);
}

void test_string_concat_cstr_inline_substring(void) {
  String value("0123456789abc");
  TEST_ASSERT_TRUE(value.concat(value.c_str() + 3));
  assertString("0123456789abc3456789abc", value);
}

void test_string_concat_cstr_heap_growth(void) {
  String value("0123456789abcdefghijklmnopqrstuvwxyz");
  TEST_ASSERT_TRUE(value.concat(value.c_str()));
  assertString("0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz", value);
}

void test_string_concat_buffer_heap_substring(void) {
  String value("0123456789abcdefghijklmnopqrstuvwxyz");
  const uint8_t *source = reinterpret_cast<const uint8_t *>(value.c_str() + 10);
  TEST_ASSERT_TRUE(value.concat(source, 24));
  assertString("0123456789abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwx", value);
}

void test_string_concat_cstr_reserved(void) {
  String value("0123456789abc");
  TEST_ASSERT_TRUE(value.reserve(64));
  TEST_ASSERT_TRUE(value.concat(value.c_str()));
  assertString("0123456789abc0123456789abc", value);

  value = "abcdef";
  TEST_ASSERT_TRUE(value.concat(value.c_str() + 2, 3));
  assertString("abcdefcde", value);

  String small("ab");
  TEST_ASSERT_TRUE(small.concat(small.c_str()));
  assertString("abab", small);
}

void test_string_concat_self_overloads(void) {
  String value("0123456789abc");
  TEST_ASSERT_TRUE(value.concat(value));
  assertString("0123456789abc0123456789abc", value);

  String viaOperator("0123456789abc");
  viaOperator += viaOperator.c_str();
  assertString("0123456789abc0123456789abc", viaOperator);
}

void test_string_concat_external_and_empty(void) {
  String value("prefix");
  char suffix[] = "-ram";
  TEST_ASSERT_TRUE(value.concat(suffix));
  TEST_ASSERT_TRUE(value.concat(F("-flash")));
  assertString("prefix-ram-flash", value);

  TEST_ASSERT_TRUE(value.concat("", 0));
  TEST_ASSERT_FALSE(value.concat(static_cast<const char *>(nullptr)));
  assertString("prefix-ram-flash", value);
}

void test_string_concat_binary_alias(void) {
  const uint8_t bytes[] = {'a', 0, 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'};
  String value(bytes, sizeof(bytes));
  TEST_ASSERT_TRUE(value.concat(reinterpret_cast<const uint8_t *>(value.c_str()), sizeof(bytes)));
  TEST_ASSERT_EQUAL_UINT(2 * sizeof(bytes), value.length());
  TEST_ASSERT_EQUAL_MEMORY(bytes, value.c_str(), sizeof(bytes));
  TEST_ASSERT_EQUAL_MEMORY(bytes, value.c_str() + sizeof(bytes), sizeof(bytes));
  TEST_ASSERT_EQUAL_CHAR('\0', value.c_str()[value.length()]);
}

void test_string_replace_growth_overlapping(void) {
  String value("aaa");
  value.replace("aa", "XYZ");
  assertString("XYZa", value);

  value = "aaaaa";
  value.replace("aa", "aaa");
  assertString("aaaaaaa", value);

  value = "ababa";
  value.replace("aba", "XYZW");
  assertString("XYZWba", value);
}

void test_string_replace_growth_heap(void) {
  String value("0123456789abcdefghijklmnopqrstuvwxyz-aaaaa");
  value.replace("aa", "1234567890");
  assertString("0123456789abcdefghijklmnopqrstuvwxyz-12345678901234567890a", value);

  TEST_ASSERT_TRUE(value.reserve(128));
  value = "ab-ab";
  value.replace("ab", "abab");
  assertString("abab-abab", value);

  value.replace("xyz", "longer");
  assertString("abab-abab", value);
}

void test_string_replace_growth_aliased_operands(void) {
  String value("abc");
  value.replace(value, String("abcdef"));
  assertString("abcdef", value);

  value = "aba";
  value.replace(String("a"), value);
  assertString("abababa", value);
}

void test_string_replace_growth_bounds(void) {
  // Used to write past the end of a heap buffer
  String value("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");  // 40 chars
  value.replace("aa", "aaa");
  TEST_ASSERT_EQUAL_UINT(60, value.length());
  TEST_ASSERT_EQUAL_UINT(60, strlen(value.c_str()));
  for (unsigned int i = 0; i < value.length(); i++) {
    TEST_ASSERT_EQUAL_CHAR('a', value[i]);
  }

  // A match must not be formed from already inserted text
  value = "aab";
  value.replace("ab", "bXX");
  assertString("abXX", value);
}

void test_string_replace_shrink_binary(void) {
  const char input[] = {'a', 'a', 'a', '\0', 'b', 'b'};
  const char expected[] = {'x', 'a', '\0', 'b', 'b'};
  String value(input, sizeof(input));
  value.replace("aa", "x");
  TEST_ASSERT_EQUAL_UINT(sizeof(expected), value.length());
  TEST_ASSERT_EQUAL_MEMORY(expected, value.c_str(), sizeof(expected));
  TEST_ASSERT_EQUAL_CHAR('\0', value.c_str()[value.length()]);
}

void test_string_replace_nul_in_find(void) {
  // 'find' is length-delimited. Matching it with strstr() would only see the
  // prefix before the embedded NUL while still skipping find.len() bytes, which
  // lets the read cursor run past the end of the buffer.
  const char findWithNul[] = {'a', '\0', 'X'};
  const char input[] = {'a', 'a', 'b'};
  String value(input, sizeof(input));
  value.replace(String(findWithNul, sizeof(findWithNul)), String("z"));
  assertString("aab", value);

  // A 'find' starting with NUL used to match at every position and never end.
  const char leadingNul[] = {'\0', 'a'};
  value = "abc";
  value.replace(String(leadingNul, sizeof(leadingNul)), String("z"));
  assertString("abc", value);

  // A real binary match must still replace, then shift the remaining bytes down.
  const char binFind[] = {'a', '\0'};
  const char binInput[] = {'a', '\0', 'b'};
  value = String(binInput, sizeof(binInput));
  value.replace(String(binFind, sizeof(binFind)), String("z"));
  TEST_ASSERT_EQUAL_UINT(2, value.length());
  TEST_ASSERT_EQUAL_MEMORY("zb", value.c_str(), 3);

  // The same mismatch reached the growth and equal-length branches.
  value = String(binInput, sizeof(binInput));
  value.replace(String(binFind, sizeof(binFind)), String("zzz"));
  TEST_ASSERT_EQUAL_UINT(4, value.length());
  TEST_ASSERT_EQUAL_MEMORY("zzzb", value.c_str(), 5);

  value = String(binInput, sizeof(binInput));
  value.replace(String(binFind, sizeof(binFind)), String("zq"));
  TEST_ASSERT_EQUAL_UINT(3, value.length());
  TEST_ASSERT_EQUAL_MEMORY("zqb", value.c_str(), 4);
}

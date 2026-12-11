/*
 * ColorFormat regressions for the existing Unity validation suite.
 * This example code is in the Public Domain (or CC0 licensed, at your option).
 */

#pragma once

#include <ColorFormat.h>
#include <unity.h>

// Colors where red is the largest channel and blue is larger than green have a
// hue just below 360 degrees. It must wrap to the top of the 0-255 hue range.
void test_color_rgb_to_hsv_red_sector_wraps(void) {
  espHsvColor_t hsv = espRgbToHsvColor(255, 0, 128);
  TEST_ASSERT_EQUAL_UINT16(235, hsv.h);
  TEST_ASSERT_EQUAL_UINT8(255, hsv.s);
  TEST_ASSERT_EQUAL_UINT8(255, hsv.v);

  hsv = espRgbToHsvColor(253, 119, 176);
  TEST_ASSERT_EQUAL_UINT16(238, hsv.h);

  // A small excess of blue lands just below the wrap point.
  hsv = espRgbToHsvColor(255, 0, 6);
  TEST_ASSERT_EQUAL_UINT16(255, hsv.h);

  // Green above blue is unchanged.
  hsv = espRgbToHsvColor(255, 128, 0);
  TEST_ASSERT_EQUAL_UINT16(21, hsv.h);

  for (int g = 0; g < 255; g += 15) {
    for (int b = g + 1; b < 256; b += 15) {
      hsv = espRgbToHsvColor(255, g, b);
      TEST_ASSERT_LESS_OR_EQUAL_UINT16(255, hsv.h);
      TEST_ASSERT_TRUE(hsv.h == 0 || hsv.h >= 213);
    }
  }
}

void test_color_rgb_hsv_round_trip_red_sector(void) {
  const espRgbColor_t pink = {253, 119, 176};
  espRgbColor_t rgb = espHsvColorToRgbColor(espRgbColorToHsvColor(pink));
  TEST_ASSERT_UINT8_WITHIN(8, pink.r, rgb.r);
  TEST_ASSERT_UINT8_WITHIN(8, pink.g, rgb.g);
  TEST_ASSERT_UINT8_WITHIN(8, pink.b, rgb.b);

  const espRgbColor_t rose = {255, 0, 128};
  rgb = espHsvColorToRgbColor(espRgbColorToHsvColor(rose));
  TEST_ASSERT_UINT8_WITHIN(8, rose.r, rgb.r);
  TEST_ASSERT_UINT8_WITHIN(8, rose.g, rgb.g);
  TEST_ASSERT_UINT8_WITHIN(8, rose.b, rgb.b);
}

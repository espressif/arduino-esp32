#if defined(BOARD_HAS_PIN_REMAP) && !defined(ARDUINO_CORE_BUILD)
// -DARDUINO_CORE_BUILD must be set for core files only, to avoid extra
// remapping steps that would create all sorts of issues in the core.
// Removing -DBOARD_HAS_PIN_REMAP at least does correctly restore the
// use of GPIO numbers in the API.
#error This build system is not supported. Please rebuild without BOARD_HAS_PIN_REMAP.
#endif

#if !defined(BOARD_HAS_PIN_REMAP)
// This board uses pin mapping but the build system has disabled it
#warning The build system forces the Arduino API to use GPIO numbers on a board that has custom pin mapping.
#elif defined(BOARD_USES_HW_GPIO_NUMBERS)
// The user has chosen to disable pin mapping.
#warning The Arduino API will use GPIO numbers for this build.
#endif

#include "Arduino.h"

// Schematik Micro: the header pins GPIO21 and GPIO38 are exposed as Arduino pins 19 and 20.
// GPIO19 and GPIO20 (USB D-/D+) take the places of 21 and 38 so the mapping stays one-to-one.
// All other pins map to the GPIO with the same number.
static const int8_t TO_GPIO_NUMBER[] = {
  0,   // [ 0]
  1,   // [ 1]
  2,   // [ 2]
  3,   // [ 3]
  4,   // [ 4]
  5,   // [ 5]
  6,   // [ 6]
  7,   // [ 7]
  8,   // [ 8]
  9,   // [ 9]
  10,  // [10]
  11,  // [11]
  12,  // [12]
  13,  // [13]
  14,  // [14]
  15,  // [15]
  16,  // [16]
  17,  // [17]
  18,  // [18]
  21,  // [19] <- swapped
  38,  // [20] <- swapped
  19,  // [21] <- swapped
  22,  // [22]
  23,  // [23]
  24,  // [24]
  25,  // [25]
  26,  // [26]
  27,  // [27]
  28,  // [28]
  29,  // [29]
  30,  // [30]
  31,  // [31]
  32,  // [32]
  33,  // [33]
  34,  // [34]
  35,  // [35]
  36,  // [36]
  37,  // [37]
  20,  // [38] <- swapped
  39,  // [39]
  40,  // [40]
  41,  // [41]
  42,  // [42]
  43,  // [43]
  44,  // [44]
  45,  // [45]
  46,  // [46]
  47,  // [47]
  48,  // [48]
};

static const unsigned REMAP_TABLE_ENTRIES = sizeof(TO_GPIO_NUMBER) / sizeof(TO_GPIO_NUMBER[0]);

#if defined(BOARD_HAS_PIN_REMAP) && !defined(BOARD_USES_HW_GPIO_NUMBERS)

int8_t digitalPinToGPIONumber(int8_t digitalPin) {
  // Virtual pins such as LED_BUILTIN / RGB_BUILTIN (SOC_GPIO_PIN_COUNT + GPIO) pass through unchanged.
  if (digitalPin >= SOC_GPIO_PIN_COUNT) {
    return digitalPin;
  }
  if ((digitalPin < 0) || (digitalPin >= REMAP_TABLE_ENTRIES)) {
    return -1;
  }
  return TO_GPIO_NUMBER[digitalPin];
}

int8_t gpioNumberToDigitalPin(int8_t gpioNumber) {
  if (gpioNumber < 0) {
    return -1;
  }
  if (gpioNumber >= SOC_GPIO_PIN_COUNT) {
    return gpioNumber;
  }

  // slow linear table lookup
  for (int8_t digitalPin = 0; digitalPin < REMAP_TABLE_ENTRIES; ++digitalPin) {
    if (TO_GPIO_NUMBER[digitalPin] == gpioNumber) {
      return digitalPin;
    }
  }

  // not found
  return -1;
}

#endif

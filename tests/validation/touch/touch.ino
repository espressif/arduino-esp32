#include <Arduino.h>
#include <unity.h>
#include "esp32-hal-periman.h"
#include "soc/soc_caps.h"
#include "hal/touch_sensor_ll.h"
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#include "hal/touch_sensor_legacy_types.h"
#endif

#if CONFIG_IDF_TARGET_ESP32

#define TEST_TOUCH_CHANNEL (7)
static touch_pad_t touch_list[TEST_TOUCH_CHANNEL] = {
  TOUCH_PAD_NUM0,
  //TOUCH_PAD_NUM1 is GPIO0, for download.
  TOUCH_PAD_NUM2, TOUCH_PAD_NUM3, TOUCH_PAD_NUM4, TOUCH_PAD_NUM5, TOUCH_PAD_NUM6, TOUCH_PAD_NUM7 /*,TOUCH_PAD_NUM8, TOUCH_PAD_NUM9*/
};

uint8_t TOUCH_GPIOS[] = {4, /* 0,*/ 2, 15, 13, 12, 14, 27 /*, 33, 32*/};

#define NO_TOUCH_GPIO 25

#elif (CONFIG_IDF_TARGET_ESP32S2 || CONFIG_IDF_TARGET_ESP32S3)

#define TEST_TOUCH_CHANNEL (8)  //14
static touch_pad_t touch_list[TEST_TOUCH_CHANNEL] = {
  TOUCH_PAD_NUM1, TOUCH_PAD_NUM2, TOUCH_PAD_NUM3, TOUCH_PAD_NUM4, TOUCH_PAD_NUM5,
  TOUCH_PAD_NUM6, TOUCH_PAD_NUM7, TOUCH_PAD_NUM8
  /*TOUCH_PAD_NUM9, TOUCH_PAD_NUM10, TOUCH_PAD_NUM11, TOUCH_PAD_NUM12, TOUCH_PAD_NUM13, TOUCH_PAD_NUM14*/
};

uint8_t TOUCH_GPIOS[] = {1, 2, 3, 4, 5, 6, 7, 8 /*, 9, 10, 11, 12, 13, 14*/};

#define NO_TOUCH_GPIO 17

#elif CONFIG_IDF_TARGET_ESP32S31

#define TEST_TOUCH_CHANNEL (5)
static touch_pad_t touch_list[TEST_TOUCH_CHANNEL] = {TOUCH_PAD_NUM2, TOUCH_PAD_NUM3, TOUCH_PAD_NUM4, TOUCH_PAD_NUM5, TOUCH_PAD_NUM6};

// GPIO8–12 connect to PHY inputs; avoid the PHY's outputs and MDIO.
uint8_t TOUCH_GPIOS[] = {T2, T3, T4, T5, T6};

#define NO_TOUCH_GPIO 38

#elif CONFIG_IDF_TARGET_ESP32H4

#define TEST_TOUCH_CHANNEL (5)
static touch_pad_t touch_list[TEST_TOUCH_CHANNEL] = {TOUCH_PAD_NUM4, TOUCH_PAD_NUM5, TOUCH_PAD_NUM6, TOUCH_PAD_NUM7, TOUCH_PAD_NUM8};

// GPIO29–33 avoid the default I2C bus, onboard LED, and SPI chip-select.
uint8_t TOUCH_GPIOS[] = {T4, T5, T6, T7, T8};

#define NO_TOUCH_GPIO 15

#elif CONFIG_IDF_TARGET_ESP32P4

#define TEST_TOUCH_CHANNEL (5)  //14
static touch_pad_t touch_list[TEST_TOUCH_CHANNEL] = {
  TOUCH_PAD_NUM0, TOUCH_PAD_NUM1, TOUCH_PAD_NUM2,
  TOUCH_PAD_NUM3, TOUCH_PAD_NUM4, /* TOUCH_PAD_NUM5, TOUCH_PAD_NUM6,
  TOUCH_PAD_NUM7, TOUCH_PAD_NUM8, TOUCH_PAD_NUM9, TOUCH_PAD_NUM10, TOUCH_PAD_NUM11, TOUCH_PAD_NUM12, TOUCH_PAD_NUM13*/
};

uint8_t TOUCH_GPIOS[] = {2, 3, 4, 5, 6 /*, 7, 8, 9, 10, 11, 12 ,13, 14, 15*/};

#define NO_TOUCH_GPIO 17
#endif

#define INTERRUPT_THRESHOLD 0  // Use benchmarked threshold

#if CONFIG_IDF_TARGET_ESP32 || SOC_TOUCH_SENSOR_VERSION == 3
#define PRESSED_VALUE_DIFFERENCE 200  // -200 for ESP32, +200 for touch v3.
#elif CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32S2
#define PRESSED_VALUE_DIFFERENCE 2000  //2000+ read value difference against the unpressed value
#else
#error Test not currently supported on this chip. Please adjust and try again!
#endif

bool touch1detected = false;
bool touch2detected = false;

void gotTouch1() {
  touch1detected = true;
}

void gotTouch2() {
  touch2detected = true;
}

#if CONFIG_IDF_TARGET_ESP32S31
// S31 has no internal calibration capacitor. As in the ESP-IDF touch tests,
// simulate a press by increasing the charge cycles for each sample config.
// This affects the whole controller, so repeated presses must not stack.
static void setFakeTouch(bool pressed) {
  static bool active = false;
  static uint16_t original_cycles[TOUCH_SAMPLE_CFG_NUM];
  if (active == pressed) {
    return;
  }
  active = pressed;
  for (uint8_t i = 0; i < TOUCH_SAMPLE_CFG_NUM; ++i) {
    if (pressed) {
      touch_ll_get_charge_times(i, &original_cycles[i]);
    }
    touch_ll_set_charge_times(i, pressed ? original_cycles[i] + (original_cycles[i] >> 3) : original_cycles[i]);
  }
}

// On S31 the pads in TOUCH_GPIOS (T2-T6) share GPIO8-12 with the Ethernet
// RGMII data lines. On a board with a populated PHY those pads are loaded by
// the PHY and never oscillate. A pad that cannot complete a measurement also
// latches the touch FSM: even with the hardware timeout enabled it keeps
// reporting the 0xFFFF sentinel, and once any other pad has been read on the
// same controller the pads that do work stop updating too. Probing pads to
// find out which ones work therefore breaks the ones that do, so this uses the
// pads that are free on both the CI fixtures and the S31 CoreBoard instead.
static const uint8_t s_s31_pads[] = {T1};
#define S31_PAD_COUNT (sizeof(s_s31_pads) / sizeof(s_s31_pads[0]))
#endif

/*
 * Change the slope to get larger value from touch sensor. (Capacitor for ESP32P4)
 */
static void test_press_fake(touch_pad_t pad_num) {
#if CONFIG_IDF_TARGET_ESP32S31
  (void)pad_num;
  setFakeTouch(true);
#elif SOC_TOUCH_SENSOR_VERSION <= 2
  touch_ll_set_charge_speed(pad_num, TOUCH_CHARGE_SPEED_4);
#else
  touch_ll_set_internal_capacitor(0x7f);
#endif
}

/*
 * Change the slope to get smaller value from touch sensor. (Capacitor for ESP32P4)
 */
static void test_release_fake(touch_pad_t pad_num) {
#if CONFIG_IDF_TARGET_ESP32S31
  (void)pad_num;
  setFakeTouch(false);
#elif SOC_TOUCH_SENSOR_VERSION <= 2
  touch_ll_set_charge_speed(pad_num, TOUCH_CHARGE_SPEED_7);
#else
  touch_ll_set_internal_capacitor(0);
#endif
}

/* These functions are intended to be called before and after each test. */
void setUp(void) {}

void tearDown(void) {
#if CONFIG_IDF_TARGET_ESP32S31
  test_release_fake(touch_list[0]);
#else
  for (int i = 0; i < TEST_TOUCH_CHANNEL; i++) {
    test_release_fake(touch_list[i]);
  }
#endif
  delay(100);
}

#if SOC_TOUCH_SENSOR_VERSION == 2
static void check_touch_read_pair(uint8_t pin) {
  const touch_value_t first = touchRead(pin);
  const touch_value_t second = touchRead(pin);

  TEST_ASSERT_NOT_EQUAL_MESSAGE(0, first, "First touch read failed");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(0x3FFFFFu, first, "First touch read is not ready");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(0, second, "Repeated touch read failed");
  TEST_ASSERT_NOT_EQUAL_MESSAGE(0x3FFFFFu, second, "Repeated touch read is not ready");
}

void test_touch_first_reads(void) {
  const uint8_t pin = TOUCH_GPIOS[0];
  const uint8_t other_pin = TOUCH_GPIOS[1];
  check_touch_read_pair(pin);

  // Adding a channel restarts scanning for the original pad too.
  check_touch_read_pair(other_pin);
  check_touch_read_pair(pin);

  // A nonzero interrupt threshold restarts the controller without the
  // benchmark scans that run when a channel is added.
  touchAttachInterrupt(pin, gotTouch1, 1000);
  check_touch_read_pair(pin);
  touchDetachInterrupt(pin);

  pinMode(pin, INPUT);
  TEST_ASSERT_NULL(perimanGetPinBus(pin, ESP32_BUS_TYPE_TOUCH));
  check_touch_read_pair(pin);

  pinMode(pin, INPUT);
  pinMode(other_pin, INPUT);
}
#endif

/*
 * Test Touch read on all available channels - compare values if reading is right
 */
void test_touch_read(void) {
#if CONFIG_IDF_TARGET_ESP32S31
  // TEST RELEASE STATE
  touch_value_t touch_unpressed[S31_PAD_COUNT];
  for (int i = 0; i < S31_PAD_COUNT; i++) {
    touch_unpressed[i] = touchRead(s_s31_pads[i]);
  }

  // TEST PRESS STATE
  test_press_fake(touch_list[0]);
  delay(100);

  touch_value_t touch_pressed[S31_PAD_COUNT];
  for (int k = 0; k < S31_PAD_COUNT; k++) {
    touch_pressed[k] = touchRead(s_s31_pads[k]);
  }

  // COMPARE PRESSED <-> UNPRESSED
  for (int l = 0; l < S31_PAD_COUNT; l++) {
    Serial.printf("Touch %u: %" PRIu32 " -> %" PRIu32 "\n", s_s31_pads[l], touch_unpressed[l], touch_pressed[l]);
  }
  for (int l = 0; l < S31_PAD_COUNT; l++) {
    TEST_ASSERT_GREATER_THAN((touch_unpressed[l] + PRESSED_VALUE_DIFFERENCE), touch_pressed[l]);
  }
#else
  //TEST RELEASE STATE
  touch_value_t touch_unpressed[sizeof(TOUCH_GPIOS)];
  for (int i = 0; i < sizeof(TOUCH_GPIOS); i++) {
    touch_unpressed[i] = touchRead(TOUCH_GPIOS[i]);
  }

  // TEST PRESS STATE
  for (int j = 0; j < TEST_TOUCH_CHANNEL; j++) {
    test_press_fake(touch_list[j]);
  }
  delay(100);

  touch_value_t touch_pressed[sizeof(TOUCH_GPIOS)];
  for (int k = 0; k < sizeof(TOUCH_GPIOS); k++) {
    touch_pressed[k] = touchRead(TOUCH_GPIOS[k]);
  }

  // COMPARE PRESSED <-> UNPRESSED
  for (int l = 0; l < sizeof(TOUCH_GPIOS); l++) {
    //log_i("Touch %d: %d -> %d", TOUCH_GPIOS[l], touch_unpressed[l], touch_pressed[l]);
    Serial.printf("Touch %u: %" PRIu32 " -> %" PRIu32 "\n", TOUCH_GPIOS[l], touch_unpressed[l], touch_pressed[l]);
  }
  for (int l = 0; l < sizeof(TOUCH_GPIOS); l++) {
#if CONFIG_IDF_TARGET_ESP32
    TEST_ASSERT_LESS_THAN((touch_unpressed[l] - PRESSED_VALUE_DIFFERENCE), touch_pressed[l]);
#else
    TEST_ASSERT_GREATER_THAN((touch_unpressed[l] + PRESSED_VALUE_DIFFERENCE), touch_pressed[l]);
#endif
  }
#endif
}

void test_touch_interrtupt(void) {
#if CONFIG_IDF_TARGET_ESP32S31
  touchAttachInterrupt(s_s31_pads[0], gotTouch1, INTERRUPT_THRESHOLD);

  test_press_fake(touch_list[0]);

  delay(100);

  touchDetachInterrupt(s_s31_pads[0]);

  TEST_ASSERT_TRUE(touch1detected);
#else
  touchAttachInterrupt(TOUCH_GPIOS[0], gotTouch1, INTERRUPT_THRESHOLD);
  touchAttachInterrupt(TOUCH_GPIOS[1], gotTouch2, INTERRUPT_THRESHOLD);

  test_press_fake(touch_list[0]);
  test_press_fake(touch_list[1]);

  delay(100);

  touchDetachInterrupt(TOUCH_GPIOS[0]);
  touchDetachInterrupt(TOUCH_GPIOS[1]);

  TEST_ASSERT_TRUE(touch1detected);
  TEST_ASSERT_TRUE(touch2detected);
#endif
}

void test_touch_errors(void) {

  TEST_ASSERT_FALSE(touchRead(NO_TOUCH_GPIO));
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    ;
  }

#if SOC_TOUCH_SENSOR_VERSION == 3 && !CONFIG_IDF_TARGET_ESP32S31
  touch_ll_enable_internal_capacitor(true);
#endif

  UNITY_BEGIN();
#if SOC_TOUCH_SENSOR_VERSION == 2
  RUN_TEST(test_touch_first_reads);
#endif
  RUN_TEST(test_touch_read);
  RUN_TEST(test_touch_interrtupt);
  RUN_TEST(test_touch_errors);
  UNITY_END();
}

void loop() {
  delay(10);
}

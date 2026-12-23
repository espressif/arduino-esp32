/* UART test
 *
 * This test is using UART0 (Serial) only for reporting test status and helping with the auto
 * baudrate detection test.
 * The other serials are used for testing.
 */

// Default pins:
//          |  Name   | ESP32 | S2 | S3 | C3 | C6 | H2 | P4 |
// UART0 RX | SOC_RX0 |   3   | 44 | 44 | 20 | 17 | 23 | 38 |
// UART0 TX | SOC_TX0 |   1   | 43 | 43 | 21 | 16 | 24 | 37 |
// UART1 RX |   RX1   |  26   |  4 | 15 | 18 |  4 |  0 | 11 |
// UART1 TX |   TX1   |  27   |  5 | 16 | 19 |  5 |  1 | 10 |
// UART2 RX |   RX2   |   4   | -- | 19 | -- | -- | -- | -- |
// UART2 TX |   TX2   |  25   | -- | 20 | -- | -- | -- | -- |

/*
 * For each UART:
 *
 *           terminal
 *          |       ^
 *          v UART0 |
 *          RX  ^  TX
 *              |
 *        report status
 *              |
 *         TX <---> RX
 *            UARTx
 */

#include <Arduino.h>
#include <vector>
#include <unity.h>
#include "HardwareSerial.h"
#include "esp_rom_gpio.h"
#include "esp32-hal-periman.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 4, 0)
#include "esp_private/gpio.h"
#else
#include "hal/gpio_ll.h"
#endif
#include "hal/gpio_types.h"
#include "Wire.h"

/* Utility defines */

#define TEST_UART_NUM (uart_test_configs.size())

/* Utility classes */

class UARTTestConfig {
public:
  int uart_num;
  HardwareSerial &serial;
  int peeked_char;
  int8_t default_rx_pin;
  int8_t default_tx_pin;
  String recv_msg;

  UARTTestConfig(int num, HardwareSerial &serial_ref, int8_t rx_pin, int8_t tx_pin)
    : uart_num(num), serial(serial_ref), peeked_char(-1), default_rx_pin(rx_pin), default_tx_pin(tx_pin), recv_msg("") {}

  void begin(unsigned long baudrate) {
    // pinMode clears the peripheral bus and detaches UART RX when Serial is already running.
    // Internal RX pull is applied by the driver on begin(); only pre-configure GPIO when stopped.
    if (!serial) {
      pinMode(default_rx_pin, INPUT_PULLUP);
    }
    serial.begin(baudrate, SERIAL_8N1, default_rx_pin, default_tx_pin);
    while (!serial) {
      delay(10);
    }
  }

  void end() {
    serial.end();
  }

  void reset_buffers() {
    recv_msg = "";
    peeked_char = -1;
  }

  void clear_rx_buffer() {
    // Drain any pending bytes from RX before starting a new assertion window.
    while (serial.available()) {
      serial.read();
    }
  }

  void transmit_and_check_msg(const String &msg_append, bool perform_assert = true) {
    const String expected = "Hello from Serial" + String(uart_num) + " " + msg_append;
    const int8_t rx_pin = uart_get_RxPin(uart_num);
    uart_internal_loopback(uart_num, rx_pin);
    reset_buffers();
    clear_rx_buffer();
    delay(10);
    serial.print(expected);
    serial.flush();
    uint32_t start = millis();
    while (millis() - start < 500) {
      while (serial.available()) {
        onReceive();
      }
      if (recv_msg.length() >= expected.length()) {
        break;
      }
      delay(5);
    }
    if (perform_assert && recv_msg != expected) {
      Serial.printf("UART%d diag: rx=%d tx=%d avail=%u got='%s'\n", uart_num, rx_pin, uart_get_TxPin(uart_num), serial.available(), recv_msg.c_str());
      Serial.flush();
    }
    if (perform_assert) {
      TEST_ASSERT_EQUAL_STRING(expected.c_str(), recv_msg.c_str());
      log_d("UART%d received message: %s\n", uart_num, recv_msg.c_str());
    }
  }

  void onReceive() {
    char c;
    size_t available = serial.available();
    if (peeked_char == -1) {
      peeked_char = serial.peek();
    }
    while (available--) {
      c = (char)serial.read();
      if (c > 31 && c < 128) {
        recv_msg += c;
#if 0
      } else {
        Serial.printf("UART%d onReceive() got a non readable character 0x%x='%c'\r\n", uart_num, c, c);
        Serial.flush();
#endif
      }
    }
  }
};

/* Utility global variables */

// Alternate Serial1 split-pin pads from the board I2C bus (pins_arduino.h: SDA/SCL).
static const int8_t NEW_RX1 = SDA;
static const int8_t NEW_TX1 = SCL;

// One-wire tests use SCL so they never share a GPIO with split-pin RX (SDA) in the same
// test step. Sequential stages may reuse pads after end()/begin() (see same_pin_split_transition_test).
static const int8_t TEST_AUX_PIN = SCL;

static_assert(NEW_RX1 != NEW_TX1, "UART test alternate RX/TX pins (SDA/SCL) must differ");
static_assert(NEW_RX1 != RX1 && NEW_RX1 != TX1, "SDA must not overlap Serial1 default pins on this board");
static_assert(NEW_TX1 != RX1 && NEW_TX1 != TX1, "SCL must not overlap Serial1 default pins on this board");
#if defined(RX2) && defined(TX2)
static_assert(NEW_RX1 != RX2 && NEW_RX1 != TX2, "SDA must not overlap Serial2 default pins on this board");
static_assert(NEW_TX1 != RX2 && NEW_TX1 != TX2, "SCL must not overlap Serial2 default pins on this board");
#endif

std::vector<UARTTestConfig *> uart_test_configs;

static gpio_pull_mode_t read_rx_pull_mode(int8_t gpio) {
  gpio_io_config_t cfg = {};
  if (gpio_get_io_config((gpio_num_t)gpio, &cfg) != ESP_OK) {
    return GPIO_FLOATING;
  }
  if (cfg.pu && cfg.pd) {
    return GPIO_PULLUP_PULLDOWN;
  }
  if (cfg.pu) {
    return GPIO_PULLUP_ONLY;
  }
  if (cfg.pd) {
    return GPIO_PULLDOWN_ONLY;
  }
  return GPIO_FLOATING;
}

static bool read_open_drain_enabled(int8_t gpio) {
  gpio_io_config_t cfg = {};
  return gpio_get_io_config((gpio_num_t)gpio, &cfg) == ESP_OK && cfg.od;
}

// Temporarily force push-pull for internal loopback CI (no external pull-up).
static void force_push_pull_for_loopback(int8_t gpio) {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 4, 0)
  gpio_od_disable((gpio_num_t)gpio);
#else
  gpio_ll_od_disable(&GPIO, (uint32_t)gpio);
#endif
}

static void reset_serial_pin_options(HardwareSerial &s) {
  s.enableRxInternalPull(true);
}

static void test_serial_begin(HardwareSerial &s, int8_t rx, int8_t tx, unsigned long baud = 115200, bool invert = false) {
  s.end();
  s.setPins(rx, tx);
  s.begin(baud, SERIAL_8N1, rx, tx, invert);
}

static void uart_test_register_on_receive(UARTTestConfig &config) {
  UARTTestConfig *cfg = &config;
  config.serial.onReceive([cfg]() {
    cfg->onReceive();
  });
}

static void uart_test_init_config(UARTTestConfig &config, unsigned long baudrate = 115200) {
  config.end();
  config.begin(baudrate);
  uart_test_register_on_receive(config);
  uart_internal_loopback(config.uart_num, uart_get_RxPin(config.uart_num));
}

extern "C" int8_t uart_get_RxPin(uint8_t uart_num);
extern "C" int8_t uart_get_TxPin(uint8_t uart_num);

/* Tasks */

// This task is used to send a message after a delay to test the auto baudrate detection
void task_delayed_msg(void *pvParameters) {
  HardwareSerial &selected_serial = uart_test_configs.size() == 1 ? Serial0 : Serial1;
  delay(1500);
  selected_serial.println("Hello to detect baudrate");
  selected_serial.flush();
  vTaskDelete(NULL);
}

/* Unity functions */

// This function is automatically called by unity before each test is run
void setUp(void) {
  for (auto *ref : uart_test_configs) {
    uart_test_init_config(*ref);
  }
}

// This function is automatically called by unity after each test is run
void tearDown(void) {
  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    config.end();
  }
}

/* Test functions */

// This test checks if a message can be transmitted and received correctly using the default settings
void basic_transmission_test(void) {
  log_d("Performing basic transmission test");

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    config.transmit_and_check_msg("");
  }

  Serial.println("Basic transmission test successful");
}

// This test checks if the baudrate can be changed and if the message can be transmitted and received correctly after the change
void change_baudrate_test(void) {
  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    log_d("Changing baudrate of UART%d to 9600", config.uart_num);

    //Baudrate error should be within 2% of the target baudrate
    config.serial.updateBaudRate(9600);
    TEST_ASSERT_UINT_WITHIN(192, 9600, config.serial.baudRate());

    log_d("Sending string on UART%d using 9600 baudrate", config.uart_num);
    config.transmit_and_check_msg("using 9600 baudrate");

    config.serial.begin(115200);
    TEST_ASSERT_UINT_WITHIN(2304, 115200, config.serial.baudRate());

    log_d("Sending string on UART%d using 115200 baudrate", config.uart_num);
    config.transmit_and_check_msg("using 115200 baudrate");
  }

  Serial.println("Change baudrate test successful");
}

// This test checks if the buffers can be resized properly
void resize_buffers_test(void) {
  size_t ret;

  log_d("Trying to resize RX buffer while running.");
  ret = Serial1.setRxBufferSize(256);
  TEST_ASSERT_EQUAL(0, ret);

  log_d("Trying to resize TX buffer while running.");
  ret = Serial1.setTxBufferSize(256);
  TEST_ASSERT_EQUAL(0, ret);

  Serial1.end();

  log_d("Trying to resize RX buffer while stopped.");
  ret = Serial1.setRxBufferSize(256);
  TEST_ASSERT_EQUAL(256, ret);

  log_d("Trying to resize TX buffer while stopped.");
  ret = Serial1.setTxBufferSize(256);
  TEST_ASSERT_EQUAL(256, ret);

  Serial.println("Buffer resize test successful");
}

// This test checks if the begin function can be called when the UART is already running
void begin_when_running_test(void) {
  log_d("Trying to set up serial twice");
  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    // Calling twice should not crash
    config.begin(115200);
    config.begin(115200);
  }
  Serial.println("Begin when running test successful");
}

// This test checks if the end function can be called when the UART is already stopped
void end_when_stopped_test(void) {
  log_d("Trying to end serial twice");

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    // Calling twice should not crash
    config.end();
    config.end();
  }

  Serial.println("End when stopped test successful");
}

// This test checks if all the UART methods work when the UART is running
void enabled_uart_calls_test(void) {
  bool boolean_ret;
  long int integer_ret;
  uint8_t test_buf[1];

  UARTTestConfig &config = *uart_test_configs[0];
  config.transmit_and_check_msg("", false);
  TEST_ASSERT_GREATER_OR_EQUAL(0, config.peeked_char);

  log_d("Checking if Serial 1 can set the RX timeout while running");
  boolean_ret = Serial1.setRxTimeout(1);
  TEST_ASSERT_EQUAL(true, boolean_ret);

  log_d("Checking if Serial 1 can set the RX FIFO full interrupt threshold while running");
  boolean_ret = Serial1.setRxFIFOFull(120);
  TEST_ASSERT_EQUAL(true, boolean_ret);

  log_d("Checking if Serial 1 is writable while running");
  boolean_ret = Serial1.availableForWrite();
  TEST_ASSERT_EQUAL(true, boolean_ret);

  log_d("Checking if Serial 1 can read bytes while running");
  integer_ret = Serial1.readBytes(test_buf, 1);
  TEST_ASSERT_GREATER_OR_EQUAL(0, integer_ret);

  log_d("Checking if Serial 1 can set the flow control while running");
  boolean_ret = Serial1.setHwFlowCtrlMode(UART_HW_FLOWCTRL_DISABLE, 64);
  TEST_ASSERT_EQUAL(true, boolean_ret);

  log_d("Checking if Serial 1 can set the mode while running");
  boolean_ret = Serial1.setMode(UART_MODE_UART);
  TEST_ASSERT_EQUAL(true, boolean_ret);

  // Tests without return values. Just check for crashes.

  log_d("Checking if Serial 1 event queue can be reset while running");
  Serial1.eventQueueReset();

  log_d("Checking if Serial 1 debug output can be enabled while running");
  Serial1.setDebugOutput(true);
  Serial1.setDebugOutput(false);
  Serial.setDebugOutput(true);  // restore the Console log output

  log_d("Checking if Serial 1 RX can be inverted while running");
  Serial1.setRxInvert(true);
  Serial1.setRxInvert(false);

  log_d("Checking if Serial 1 TX can be inverted while running");
  Serial1.setTxInvert(true);
  Serial1.setTxInvert(false);

  log_d("Checking if Serial 1 RX internal pull can't be changed while running");
  TEST_ASSERT_FALSE(Serial1.enableRxInternalPull(true));

  Serial.println("Enabled UART calls test successful");
}

// This test checks if all the UART methods work when the UART is stopped
void disabled_uart_calls_test(void) {
  bool boolean_ret;
  int integer_ret;
  uint8_t test_buf[1];

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    config.end();
  }

  log_d("Checking if Serial 1 can set the RX timeout when stopped");
  boolean_ret = Serial1.setRxTimeout(1);
  TEST_ASSERT_EQUAL(false, boolean_ret);

  log_d("Checking if Serial 1 can set the RX FIFO full interrupt threshold when stopped");
  boolean_ret = Serial1.setRxFIFOFull(128);
  TEST_ASSERT_EQUAL(false, boolean_ret);

  log_d("Checking if Serial 1 is available when stopped");
  boolean_ret = Serial1.available();
  TEST_ASSERT_EQUAL(false, boolean_ret);

  log_d("Checking if Serial 1 is writable when stopped");
  boolean_ret = Serial1.availableForWrite();
  TEST_ASSERT_EQUAL(false, boolean_ret);

  log_d("Checking if Serial 1 is peekable when stopped");
  integer_ret = Serial1.peek();
  TEST_ASSERT_EQUAL(-1, integer_ret);

  log_d("Checking if Serial 1 is readable when stopped");
  integer_ret = Serial1.read();
  TEST_ASSERT_EQUAL(-1, integer_ret);

  log_d("Checking if Serial 1 can read bytes when stopped");
  integer_ret = Serial1.readBytes(test_buf, 1);
  TEST_ASSERT_EQUAL(0, integer_ret);

  log_d("Checking if Serial 1 can retrieve the baudrate when stopped");
  integer_ret = Serial1.baudRate();
  TEST_ASSERT_EQUAL(0, integer_ret);

  log_d("Checking if Serial 1 can set the flow control when stopped");
  boolean_ret = Serial1.setHwFlowCtrlMode(UART_HW_FLOWCTRL_DISABLE, 64);
  TEST_ASSERT_EQUAL(false, boolean_ret);

  log_d("Checking if Serial 1 can set the mode when stopped");
  boolean_ret = Serial1.setMode(UART_MODE_UART);
  TEST_ASSERT_EQUAL(false, boolean_ret);

  log_d("Checking if Serial 1 set the baudrate when stopped");
  Serial1.updateBaudRate(9600);
  integer_ret = Serial1.baudRate();
  TEST_ASSERT_EQUAL(0, integer_ret);

  // Tests without return values. Just check for crashes.

  log_d("Checking if Serial 1 event queue can be reset when stopped");
  Serial1.eventQueueReset();

  log_d("Checking if Serial 1 can be flushed when stopped");
  Serial1.flush();

  log_d("Checking if Serial 1 debug output can be enabled when stopped");
  Serial1.setDebugOutput(true);
  Serial1.setDebugOutput(false);
  Serial.setDebugOutput(true);  // restore the Console log output

  log_d("Checking if Serial 1 RX can be inverted when stopped");
  Serial1.setRxInvert(true);
  Serial1.setRxInvert(false);

  log_d("Checking if Serial 1 TX can be inverted when stopped");
  Serial1.setTxInvert(true);
  Serial1.setTxInvert(false);

  log_d("Checking if Serial 1 pin options can be set when stopped");
  TEST_ASSERT_TRUE(Serial1.enableRxInternalPull(true));
  reset_serial_pin_options(Serial1);

  Serial.println("Disabled UART calls test successful");
}

// This test checks if the pins can be changed and if the message can be transmitted and received correctly after the change
void change_pins_test(void) {
  log_d("Disabling UART loopback");

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    esp_rom_gpio_connect_out_signal(config.default_rx_pin, SIG_GPIO_OUT_IDX, false, false);
  }

  log_d("Swapping UART pins and testing transmission");

  if (TEST_UART_NUM == 1) {
    UARTTestConfig &config = *uart_test_configs[0];
    // pinMode will force enabling the internal pullup resistor (IDF 5.3.2 Change)
    pinMode(NEW_RX1, INPUT_PULLUP);
    // Detaching both pins will result in stopping the UART driver
    // Only detach one of the pins
    config.serial.setPins(NEW_RX1, /*NEW_TX1*/ -1);
    TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(config.uart_num));
    //TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(config.uart_num));

    uart_internal_loopback(config.uart_num, NEW_RX1);
    uart_test_register_on_receive(config);
    config.transmit_and_check_msg("using new pins");
  } else {
    for (int i = 0; i < TEST_UART_NUM; i++) {
      UARTTestConfig &config = *uart_test_configs[i];
      UARTTestConfig &next_uart = *uart_test_configs[(i + 1) % TEST_UART_NUM];
      // Detaching both pins will result in stopping the UART driver
      // Only detach one of the pins
      config.serial.setPins(next_uart.default_rx_pin, /*next_uart.default_tx_pin*/ -1);
      TEST_ASSERT_EQUAL(uart_get_RxPin(config.uart_num), next_uart.default_rx_pin);
      //TEST_ASSERT_EQUAL(uart_get_TxPin(config.uart_num), next_uart.default_tx_pin);

      uart_internal_loopback(config.uart_num, next_uart.default_rx_pin);
      uart_test_register_on_receive(config);
      config.transmit_and_check_msg("using new pins");
    }
  }

  Serial.println("Change pins test successful");
}

// This test checks if the auto baudrate detection works on ESP32 and ESP32-S2
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2
void auto_baudrate_test(void) {
  log_d("Starting auto baudrate test");

  HardwareSerial *selected_serial;
  unsigned long baudrate;

  log_d("Stopping test serial. Using Serial2 for ESP32 and Serial1 for ESP32-S2.");

  if (TEST_UART_NUM == 1) {
    selected_serial = &Serial1;
    uart_internal_loopback(0, RX1);
  } else {
#ifdef RX2
    selected_serial = &Serial2;
    uart_internal_loopback(1, RX2);
#endif
  }

  //selected_serial->end(false);

  log_d("Starting delayed task to send message");

  xTaskCreate(task_delayed_msg, "task_delayed_msg", 2048, NULL, 2, NULL);

  log_d("Starting serial with auto baudrate detection");

  selected_serial->begin(0);
  baudrate = selected_serial->baudRate();

  if (TEST_UART_NUM == 1) {
    Serial.end();
    Serial.begin(115200);
    Serial.setDebugOutput(true);
  }

  TEST_ASSERT_UINT_WITHIN(2304, 115200, baudrate);

  Serial.println("Auto baudrate test successful");
}
#endif

// This test checks if the peripheral manager can properly manage UART pins
void periman_test(void) {
  log_d("Checking if peripheral manager can properly manage UART pins");

  Wire.end();

  log_d("Setting up I2C on the same pins as UART");

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    // Detaching both pins will result in stopping the UART driver
    // Only detach one of the pins
    Wire.begin(config.default_rx_pin, /*config.default_tx_pin*/ -1);
    config.recv_msg = "";

    log_d("Trying to send message using UART%d with I2C enabled", config.uart_num);
    config.transmit_and_check_msg("while used by I2C", false);
    TEST_ASSERT_EQUAL_STRING("", config.recv_msg.c_str());

    log_d("Disabling I2C and re-enabling UART%d", config.uart_num);

    Wire.end();
    config.serial.setPins(config.default_rx_pin, config.default_tx_pin);
    uart_test_register_on_receive(config);
    uart_internal_loopback(config.uart_num, config.default_rx_pin);

    log_d("Trying to send message using UART%d with I2C disabled", config.uart_num);
    config.transmit_and_check_msg("while I2C is disabled");
  }

  Wire.end();

  Serial.println("Peripheral manager test successful");
}

// This test checks if messages can be transmitted and received correctly after changing the CPU frequency
void change_cpu_frequency_test(void) {
  uint32_t old_freq = getCpuFrequencyMhz();
  uint32_t new_freq = getXtalFrequencyMhz();

  log_d("Changing CPU frequency from %" PRIu32 "MHz to %" PRIu32 "MHz", old_freq, new_freq);
  Serial.flush();
  setCpuFrequencyMhz(new_freq);

  Serial.updateBaudRate(115200);

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    log_d("Trying to send message with the new CPU frequency on UART%d", config.uart_num);
    config.transmit_and_check_msg("with new CPU frequency");
  }

  log_d("Changing CPU frequency back to %" PRIu32 "MHz", old_freq);
  Serial.flush();
  setCpuFrequencyMhz(old_freq);

  Serial.updateBaudRate(115200);

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    log_d("Trying to send message with the original CPU frequency on UART%d", config.uart_num);
    config.transmit_and_check_msg("with the original CPU frequency");
  }

  Serial.println("Change CPU frequency test successful");
}

// This test checks if hardware flow control (RTS/CTS) works correctly with internal loopback
void hardware_flow_control_test(void) {
  log_d("Starting hardware flow control test");

  // Use board I2C pads (SDA/SCL) for CTS/RTS; default RX/TX stay on UART1 pins.
  const int8_t TEST_RTS_PIN = NEW_TX1;
  const int8_t TEST_CTS_PIN = NEW_RX1;

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;

    // Configure pins with CTS and RTS (can be called after begin())
    log_d("Setting UART%d pins: RX=%d, TX=%d, CTS=%d, RTS=%d", config.uart_num, config.default_rx_pin, config.default_tx_pin, TEST_CTS_PIN, TEST_RTS_PIN);
    bool pins_set = config.serial.setPins(config.default_rx_pin, config.default_tx_pin, TEST_CTS_PIN, TEST_RTS_PIN);
    TEST_ASSERT_TRUE(pins_set);

    // Enable hardware flow control
    log_d("Enabling hardware flow control (RTS + CTS)");
    bool flow_ctrl_set = config.serial.setHwFlowCtrlMode(UART_HW_FLOWCTRL_CTS_RTS, 64);
    TEST_ASSERT_TRUE(flow_ctrl_set);

    // Set up internal loopbacks: TX->RX and RTS->CTS
    log_d("Setting up internal loopbacks: TX->RX and RTS->CTS");
    uart_internal_loopback(config.uart_num, config.default_rx_pin);
    uart_internal_hw_flow_ctrl_loopback(config.uart_num, TEST_CTS_PIN);
    uart_test_register_on_receive(config);

    delay(100);
    config.transmit_and_check_msg("Hardware Flow Control ON");

    // Test that flow control can be disabled
    log_d("Testing disabling hardware flow control");
    bool flow_ctrl_disabled = config.serial.setHwFlowCtrlMode(UART_HW_FLOWCTRL_DISABLE, 64);
    TEST_ASSERT_TRUE(flow_ctrl_disabled);

    // Test transmission still works after disabling flow control
    delay(50);
    config.transmit_and_check_msg("Hardware Flow Control OFF");
  }

  Serial.println("Hardware flow control test successful");
}

// This test checks if IRDA mode (setMode and setIrdaDirection) works correctly
void irda_mode_test(void) {
  log_d("Starting IRDA mode test");

  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;

    // Test 1: Verify setIrdaDirection fails when IRDA mode is not enabled
    log_d("Verifying UART%d rejects IRDA TX mode while in regular UART mode", config.uart_num);
    bool mode_set = config.serial.setMode(UART_MODE_UART);
    TEST_ASSERT_TRUE(mode_set);
    bool irda_tx_set = config.serial.setIrdaDirection(ESP32_UART_IRDA_TX);
    TEST_ASSERT_FALSE(irda_tx_set);

    // Test 2: Enable IRDA mode
    log_d("Setting UART%d to IRDA mode", config.uart_num);
    mode_set = config.serial.setMode(UART_MODE_IRDA);
    TEST_ASSERT_TRUE(mode_set);

    // Test 3: Set IRDA TX mode
    log_d("Setting UART%d to IRDA TX mode (transmit)", config.uart_num);
    irda_tx_set = config.serial.setIrdaDirection(ESP32_UART_IRDA_TX);
    TEST_ASSERT_TRUE(irda_tx_set);

    delay(50);

    // Test 4: Set IRDA RX mode
    log_d("Setting UART%d to IRDA RX mode (receive)", config.uart_num);
    bool irda_rx_set = config.serial.setIrdaDirection(ESP32_UART_IRDA_RX);
    TEST_ASSERT_TRUE(irda_rx_set);

    delay(50);

    // Test 5: Switch back to TX mode
    log_d("Switching UART%d back to IRDA TX mode", config.uart_num);
    irda_tx_set = config.serial.setIrdaDirection(ESP32_UART_IRDA_TX);
    TEST_ASSERT_TRUE(irda_tx_set);

    // Test 6: Return to regular UART mode for next tests
    log_d("Setting UART%d back to regular UART mode", config.uart_num);
    mode_set = config.serial.setMode(UART_MODE_UART);
    TEST_ASSERT_TRUE(mode_set);
  }

  // Functional behavior test with two UARTs:
  // UART A in IRDA RX mode should receive UART B data when UART B is in IRDA TX mode.
  // After switching UART A to IRDA TX mode, it should no longer receive UART B data.
  if (TEST_UART_NUM >= 2) {
    UARTTestConfig &uartA = *uart_test_configs[0];
    UARTTestConfig &uartB = *uart_test_configs[1];

    // IrDA uses narrow pulses (3/16 of bit period); at high baud rates
    // the pulses are too short for reliable cross-UART GPIO matrix loopback.
    uartA.serial.updateBaudRate(9600);
    uartB.serial.updateBaudRate(9600);
    delay(500);

    // Set both UARTs to IRDA mode
    bool mode_set = uartA.serial.setMode(UART_MODE_IRDA);
    TEST_ASSERT_TRUE(mode_set);
    mode_set = uartB.serial.setMode(UART_MODE_IRDA);
    TEST_ASSERT_TRUE(mode_set);

    // Configure: UART A in RX mode, UART B in TX mode
    bool irda_rx_set = uartA.serial.setIrdaDirection(ESP32_UART_IRDA_RX);
    TEST_ASSERT_TRUE(irda_rx_set);
    bool irda_tx_set = uartB.serial.setIrdaDirection(ESP32_UART_IRDA_TX);
    TEST_ASSERT_TRUE(irda_tx_set);

    // Set up internal loopback: UART B TX -> UART A RX
    uart_internal_loopback(uartB.uart_num, uartA.default_rx_pin);
    delay(50);

    // Test 1: UART A should receive when in RX mode
    log_d("Testing UART%d reception in IRDA RX mode", uartA.uart_num);
    const char *msg_rx_enabled = "IRDA_RX_ENABLED";
    uartA.reset_buffers();
    uartA.clear_rx_buffer();
    delay(50);
    uartB.serial.print(msg_rx_enabled);
    uartB.serial.flush();
    delay(200);  // Give more time for IRDA hardware to process and callback to fire
    log_d("UART%d received: '%s'", uartA.uart_num, uartA.recv_msg.c_str());
    TEST_ASSERT_EQUAL_STRING(msg_rx_enabled, uartA.recv_msg.c_str());

    // Test 2: Switch UART A to TX mode - should NOT receive
    log_d("Switching UART%d to IRDA TX mode - should no longer receive", uartA.uart_num);
    irda_tx_set = uartA.serial.setIrdaDirection(ESP32_UART_IRDA_TX);
    TEST_ASSERT_TRUE(irda_tx_set);
    delay(50);

    const char *msg_rx_disabled = "IRDA_RX_DISABLED";
    uartA.reset_buffers();
    uartA.clear_rx_buffer();
    delay(50);
    uartB.serial.print(msg_rx_disabled);
    uartB.serial.flush();
    delay(200);  // Give time for any data to arrive (should be none)
    log_d("UART%d received after TX mode switch: '%s' (should be empty)", uartA.uart_num, uartA.recv_msg.c_str());
    TEST_ASSERT_EQUAL(0, uartA.recv_msg.length());

    // Return both UARTs to regular UART mode
    mode_set = uartA.serial.setMode(UART_MODE_UART);
    TEST_ASSERT_TRUE(mode_set);
    mode_set = uartB.serial.setMode(UART_MODE_UART);
    TEST_ASSERT_TRUE(mode_set);
    uart_internal_loopback(uartA.uart_num, uartA.default_rx_pin);
    uart_internal_loopback(uartB.uart_num, uartB.default_rx_pin);
  } else {
    log_d("Skipping functional IRDA direction behavior check: requires at least 2 UARTs");
  }

  Serial.println("IRDA mode test successful");
}

// Pause a UART remap inside the GPIO deinit callback, while another task
// releases an RX pin belonging to a different UART.
struct RemapDetachContext {
  void *gpio_bus;
  peripheral_bus_deinit_cb_t gpio_deinit;
  SemaphoreHandle_t done;
  uint8_t other_rx;
  bool invoked;
  bool detached;
};

static RemapDetachContext *remap_detach_context = nullptr;

static void detach_other_uart_rx(void *arg) {
  RemapDetachContext *ctx = static_cast<RemapDetachContext *>(arg);
  ctx->detached = perimanClearPinBus(ctx->other_rx);
  xSemaphoreGive(ctx->done);
  vTaskDelete(NULL);
}

static bool gpio_deinit_during_uart_remap(void *bus) {
  RemapDetachContext *ctx = remap_detach_context;
  if (bus != ctx->gpio_bus || ctx->invoked) {
    return ctx->gpio_deinit(bus);
  }
  ctx->invoked = true;
  if (xTaskCreate(detach_other_uart_rx, "uart_detach", 4096, ctx, 1, NULL) != pdPASS) {
    return false;
  }
  // Do not return or destroy the test context while the worker may still
  // access it. A timeout indicates an unexpected deadlock.
  if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(2000)) != pdTRUE) {
    log_e("Timed out detaching the other UART during pin remap");
    abort();
  }
  return ctx->gpio_deinit(bus);
}

void concurrent_uart_pin_detach_test(void) {
  if (TEST_UART_NUM < 2) {
    TEST_PASS_MESSAGE("Skipping: test requires 2+ UARTs");
    return;
  }

  UARTTestConfig &uart1 = *uart_test_configs[0];
  UARTTestConfig &uart2 = *uart_test_configs[1];
  TEST_ASSERT_TRUE(uart1.serial);
  TEST_ASSERT_TRUE(uart2.serial);

  const int8_t other_rx = uart_get_RxPin(uart2.uart_num);
  const int8_t other_tx = uart_get_TxPin(uart2.uart_num);
  TEST_ASSERT_TRUE(other_rx >= 0 && other_tx >= 0 && other_rx != other_tx);
  TEST_ASSERT_TRUE(NEW_RX1 != other_rx && NEW_RX1 != other_tx);
  TEST_ASSERT_TRUE(NEW_RX1 != uart_get_RxPin(uart1.uart_num) && NEW_RX1 != uart_get_TxPin(uart1.uart_num));

  // Arrange for the remap to invoke a GPIO deinit callback.
  pinMode(NEW_RX1, INPUT);
  RemapDetachContext ctx = {};
  ctx.gpio_bus = perimanGetPinBus(NEW_RX1, ESP32_BUS_TYPE_GPIO);
  ctx.gpio_deinit = perimanGetBusDeinit(ESP32_BUS_TYPE_GPIO);
  TEST_ASSERT_NOT_NULL(ctx.gpio_bus);
  TEST_ASSERT_TRUE(ctx.gpio_deinit != nullptr);
  ctx.other_rx = other_rx;
  ctx.done = xSemaphoreCreateBinary();
  TEST_ASSERT_NOT_NULL(ctx.done);

  remap_detach_context = &ctx;
  bool installed = perimanSetBusDeinit(ESP32_BUS_TYPE_GPIO, gpio_deinit_during_uart_remap);
  bool remapped = installed && uart1.serial.setPins(NEW_RX1, -1);

  // Restore the callback and release test resources before Unity assertions.
  bool restored = perimanSetBusDeinit(ESP32_BUS_TYPE_GPIO, ctx.gpio_deinit);
  remap_detach_context = nullptr;
  vSemaphoreDelete(ctx.done);

  TEST_ASSERT_TRUE(installed && restored);
  TEST_ASSERT_TRUE(ctx.invoked);
  TEST_ASSERT_TRUE(remapped);
  TEST_ASSERT_TRUE(ctx.detached);
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(other_rx));
  TEST_ASSERT_EQUAL(-1, uart_get_RxPin(uart2.uart_num));
  TEST_ASSERT_EQUAL(other_tx, uart_get_TxPin(uart2.uart_num));
  TEST_ASSERT_TRUE(uart2.serial);
  TEST_ASSERT_TRUE(uart1.serial);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(uart1.uart_num));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX, perimanGetPinBusType(NEW_RX1));
}

// Detach this UART's still-registered TX pin from inside its own RX detach
// callback, while uartSetPins() holds the UART mutex mid-remap (old RX already
// detached, TX not yet). Without the _remapping guard, _uartDetachBus_TX sees
// RX already detached and calls hardware_serial_end(), which deadlocks on the
// non-recursive UART mutex (same task) instead of letting the remap finish.
struct MidRemapDetachContext {
  void *uart_bus;
  peripheral_bus_deinit_cb_t rx_deinit;
  int8_t tx_pin;
  bool invoked;
  bool detached;
};

static MidRemapDetachContext *mid_remap_ctx = nullptr;

static bool rx_deinit_during_uart_remap(void *bus) {
  MidRemapDetachContext *ctx = mid_remap_ctx;
  if (bus != ctx->uart_bus || ctx->invoked) {
    return ctx->rx_deinit(bus);
  }
  ctx->invoked = true;
  ctx->detached = perimanClearPinBus(ctx->tx_pin);
  return ctx->rx_deinit(bus);
}

void mid_remap_detach_test(void) {
  UARTTestConfig &config = *uart_test_configs[0];
  TEST_ASSERT_TRUE(config.serial);

  const int8_t old_rx = uart_get_RxPin(config.uart_num);
  const int8_t old_tx = uart_get_TxPin(config.uart_num);
  TEST_ASSERT_TRUE(old_rx >= 0 && old_tx >= 0 && old_rx != old_tx);
  TEST_ASSERT_TRUE(NEW_RX1 != old_rx && NEW_RX1 != old_tx && NEW_TX1 != old_rx && NEW_TX1 != old_tx && NEW_RX1 != NEW_TX1);

  pinMode(NEW_RX1, INPUT);
  pinMode(NEW_TX1, INPUT);
  MidRemapDetachContext ctx = {};
  ctx.uart_bus = perimanGetPinBus(old_rx, ESP32_BUS_TYPE_UART_RX);
  ctx.rx_deinit = perimanGetBusDeinit(ESP32_BUS_TYPE_UART_RX);
  ctx.tx_pin = old_tx;
  TEST_ASSERT_NOT_NULL(ctx.uart_bus);
  TEST_ASSERT_TRUE(ctx.rx_deinit != nullptr);

  mid_remap_ctx = &ctx;
  bool installed = perimanSetBusDeinit(ESP32_BUS_TYPE_UART_RX, rx_deinit_during_uart_remap);
  bool remapped = installed && config.serial.setPins(NEW_RX1, NEW_TX1);

  // Restore the callback before Unity assertions.
  bool restored = perimanSetBusDeinit(ESP32_BUS_TYPE_UART_RX, ctx.rx_deinit);
  mid_remap_ctx = nullptr;

  TEST_ASSERT_TRUE(installed && restored);
  TEST_ASSERT_TRUE(ctx.invoked);
  TEST_ASSERT_TRUE(ctx.detached);
  TEST_ASSERT_TRUE(remapped);
  // Driver must not have been terminated mid-remap; it now runs on the new pins.
  TEST_ASSERT_TRUE(config.serial);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(config.uart_num));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(config.uart_num));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(old_rx));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(old_tx));
}

// Detach the remapping UART's last remaining data pin (old TX) from a separate
// FreeRTOS task while uartSetPins() holds the UART mutex (old RX already -1,
// _remapping == true). Without the _remapping guard, the worker task would call
// hardware_serial_end() -> uartEnd() and block on the mutex held by the remapping
// task (deadlocking while the hook waits on the worker).
struct CrossTaskMidRemapContext {
  void *uart_bus;
  peripheral_bus_deinit_cb_t rx_deinit;
  SemaphoreHandle_t done;
  int8_t tx_pin;
  bool invoked;
  bool detached;
};

static CrossTaskMidRemapContext *cross_task_mid_remap_ctx = nullptr;

static void detach_remapping_uart_tx(void *arg) {
  CrossTaskMidRemapContext *ctx = static_cast<CrossTaskMidRemapContext *>(arg);
  ctx->detached = perimanClearPinBus(ctx->tx_pin);
  xSemaphoreGive(ctx->done);
  vTaskDelete(NULL);
}

static bool cross_task_rx_deinit_during_uart_remap(void *bus) {
  CrossTaskMidRemapContext *ctx = cross_task_mid_remap_ctx;
  if (bus != ctx->uart_bus || ctx->invoked) {
    return ctx->rx_deinit(bus);
  }
  ctx->invoked = true;
  if (xTaskCreate(detach_remapping_uart_tx, "uart_mid_det", 4096, ctx, 1, NULL) != pdPASS) {
    return false;
  }
  if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(2000)) != pdTRUE) {
    log_e("Timed out detaching remapping UART TX from worker task");
    abort();
  }
  return ctx->rx_deinit(bus);
}

void cross_task_mid_remap_detach_test(void) {
  UARTTestConfig &config = *uart_test_configs[0];
  TEST_ASSERT_TRUE(config.serial);

  const int8_t old_rx = uart_get_RxPin(config.uart_num);
  const int8_t old_tx = uart_get_TxPin(config.uart_num);
  TEST_ASSERT_TRUE(old_rx >= 0 && old_tx >= 0 && old_rx != old_tx);
  TEST_ASSERT_TRUE(NEW_RX1 != old_rx && NEW_RX1 != old_tx);

  pinMode(NEW_RX1, INPUT);
  CrossTaskMidRemapContext ctx = {};
  ctx.uart_bus = perimanGetPinBus(old_rx, ESP32_BUS_TYPE_UART_RX);
  ctx.rx_deinit = perimanGetBusDeinit(ESP32_BUS_TYPE_UART_RX);
  ctx.tx_pin = old_tx;
  ctx.done = xSemaphoreCreateBinary();
  TEST_ASSERT_NOT_NULL(ctx.uart_bus);
  TEST_ASSERT_TRUE(ctx.rx_deinit != nullptr);
  TEST_ASSERT_NOT_NULL(ctx.done);

  cross_task_mid_remap_ctx = &ctx;
  bool installed = perimanSetBusDeinit(ESP32_BUS_TYPE_UART_RX, cross_task_rx_deinit_during_uart_remap);
  bool remapped = installed && config.serial.setPins(NEW_RX1, -1);

  // Restore callback and release resources before Unity assertions.
  bool restored = perimanSetBusDeinit(ESP32_BUS_TYPE_UART_RX, ctx.rx_deinit);
  cross_task_mid_remap_ctx = nullptr;
  vSemaphoreDelete(ctx.done);

  TEST_ASSERT_TRUE(installed && restored);
  TEST_ASSERT_TRUE(ctx.invoked);
  TEST_ASSERT_TRUE(ctx.detached);
  TEST_ASSERT_TRUE(remapped);
  // Worker detached old TX while RX was moving to NEW_RX1: driver stays installed on (NEW_RX1, -1).
  TEST_ASSERT_TRUE(config.serial);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(config.uart_num));
  TEST_ASSERT_EQUAL(-1, uart_get_TxPin(config.uart_num));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(old_rx));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(old_tx));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX, perimanGetPinBusType(NEW_RX1));
}

// This test checks that moving both UART RX and TX pins to another UART terminates the source UART
void inter_uart_pin_move_test(void) {
  if (TEST_UART_NUM < 2) {
    TEST_PASS_MESSAGE("Skipping: test requires 2+ UARTs");
    return;
  }

  UARTTestConfig &uart1 = *uart_test_configs[0];
  UARTTestConfig &uart2 = *uart_test_configs[1];

  // Both UARTs should be running at test start (setUp ensures this)
  TEST_ASSERT_TRUE(uart1.serial);
  TEST_ASSERT_TRUE(uart2.serial);

  // Move uart1 to use uart2's default pins: uart2 should be terminated
  log_d("Moving UART%d to use UART%d pins (%d, %d)", uart1.uart_num, uart2.uart_num, uart2.default_rx_pin, uart2.default_tx_pin);
  uart1.serial.setPins(uart2.default_rx_pin, uart2.default_tx_pin);

  // uart2 should now be terminated (it lost both its RX and TX pins)
  TEST_ASSERT_FALSE(uart2.serial);

  // uart1 should still be running and using uart2's former pins
  TEST_ASSERT_TRUE(uart1.serial);
  TEST_ASSERT_EQUAL(uart2.default_rx_pin, uart_get_RxPin(uart1.uart_num));
  TEST_ASSERT_EQUAL(uart2.default_tx_pin, uart_get_TxPin(uart1.uart_num));

  // Confirm uart1 can still transmit on its new pins
  uart_internal_loopback(uart1.uart_num, uart2.default_rx_pin);
  uart1.transmit_and_check_msg("after inter-UART pin move");

  Serial.println("Inter-UART pin move test successful");
}

// This test checks that swapping RX and TX pins within the same UART keeps it running
void same_uart_pin_swap_test(void) {
  UARTTestConfig &config = *uart_test_configs[0];

  TEST_ASSERT_TRUE(config.serial);

  int8_t orig_rx = config.default_rx_pin;
  int8_t orig_tx = config.default_tx_pin;

  // Swap RX and TX on the same UART
  log_d("Swapping RX(%d) and TX(%d) on UART%d", orig_rx, orig_tx, config.uart_num);
  bool ret = config.serial.setPins(orig_tx, orig_rx);
  TEST_ASSERT_TRUE(ret);

  // UART should still be running after a pin swap
  TEST_ASSERT_TRUE(config.serial);
  TEST_ASSERT_EQUAL(orig_tx, uart_get_RxPin(config.uart_num));
  TEST_ASSERT_EQUAL(orig_rx, uart_get_TxPin(config.uart_num));

  // Confirm transmission still works with swapped pins (re-set loopback for swapped RX)
  uart_internal_loopback(config.uart_num, orig_tx);
  config.transmit_and_check_msg("after pin swap");

  Serial.println("Same UART pin swap test successful");
}

// This test checks that moving a UART's RX/TX to CTS/RTS (same UART) terminates the UART
void move_rx_tx_to_cts_rts_test(void) {
  UARTTestConfig &config = *uart_test_configs[0];

  TEST_ASSERT_TRUE(config.serial);

  // Move the UART's own RX and TX to CTS and RTS – it should no longer have valid RX/TX
  log_d("Moving UART%d RX(%d)/TX(%d) to CTS/RTS", config.uart_num, config.default_rx_pin, config.default_tx_pin);
  config.serial.setPins(-1, -1, config.default_rx_pin, config.default_tx_pin);

  // UART should be terminated because it has no RX or TX pins
  TEST_ASSERT_FALSE(config.serial);

  Serial.println("Move RX/TX to CTS/RTS terminates UART test successful");
}

// This test checks that assigning another UART's RX/TX pins as CTS/RTS terminates the source UART
void cross_uart_cts_rts_test(void) {
  if (TEST_UART_NUM < 2) {
    TEST_PASS_MESSAGE("Skipping: test requires 2+ UARTs");
    return;
  }

  UARTTestConfig &uart1 = *uart_test_configs[0];
  UARTTestConfig &uart2 = *uart_test_configs[1];

  TEST_ASSERT_TRUE(uart1.serial);
  TEST_ASSERT_TRUE(uart2.serial);

  // uart2 takes uart1's RX/TX pins as its CTS/RTS.
  // uart1 should be terminated (lost its only RX and TX pins).
  // uart2 keeps its own RX/TX and additionally gets CTS/RTS.
  log_d("UART%d taking UART%d pins (%d, %d) as CTS/RTS", uart2.uart_num, uart1.uart_num, uart1.default_rx_pin, uart1.default_tx_pin);
  uart2.serial.setPins(-1, -1, uart1.default_rx_pin, uart1.default_tx_pin);

  // uart1 should be terminated (lost its RX and TX)
  TEST_ASSERT_FALSE(uart1.serial);

  // uart2 should still be running (its own RX/TX are untouched)
  TEST_ASSERT_TRUE(uart2.serial);

  // Confirm uart2 can still transmit on its own RX/TX pins
  uart_internal_loopback(uart2.uart_num, uart2.default_rx_pin);
  uart2.transmit_and_check_msg("after cross-UART CTS/RTS assignment");

  Serial.println("Cross-UART CTS/RTS terminates source UART test successful");
}

void rx_pull_pre_begin_api_test(void) {
  log_d("RX pull API must be pre-begin only");

  Serial1.end();
  reset_serial_pin_options(Serial1);
  TEST_ASSERT_TRUE(Serial1.enableRxInternalPull(true));

  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  TEST_ASSERT_FALSE(Serial1.enableRxInternalPull(true));
  Serial1.end();

  Serial.println("RX pull pre-begin API test successful");
}

void rx_pull_inversion_test(void) {
  log_d("RX internal pull vs inversion");

  Serial1.end();
  reset_serial_pin_options(Serial1);

  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));
  Serial1.end();

  test_serial_begin(Serial1, NEW_RX1, NEW_TX1, 115200, true);
  TEST_ASSERT_EQUAL(GPIO_PULLDOWN_ONLY, read_rx_pull_mode(NEW_RX1));
  Serial1.end();

  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  Serial1.setRxInvert(true);
  TEST_ASSERT_EQUAL(GPIO_PULLDOWN_ONLY, read_rx_pull_mode(NEW_RX1));
  Serial1.end();

  test_serial_begin(Serial1, NEW_RX1, NEW_TX1, 115200, true);
  Serial1.setRxInvert(false);
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));
  Serial1.end();

  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  Serial1.setTxInvert(true);
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));
  Serial1.end();

  Serial1.end();
  reset_serial_pin_options(Serial1);
  Serial1.enableRxInternalPull(false);
  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  TEST_ASSERT_EQUAL(GPIO_FLOATING, read_rx_pull_mode(NEW_RX1));
  Serial1.end();

  Serial.println("RX pull inversion test successful");
}

void same_pin_validation_test(void) {
  log_d("Same-pin auto-detects one-wire; -1 keep-current also enables it");

  Serial1.end();
  reset_serial_pin_options(Serial1);
  TEST_ASSERT_TRUE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN));
  TEST_ASSERT_EQUAL(TEST_AUX_PIN, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(TEST_AUX_PIN, uart_get_TxPin(1));
  Serial1.end();

  // Explicit (p, p) then begin: shared periman type
  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  TEST_ASSERT_FALSE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN, TEST_AUX_PIN, -1));
  TEST_ASSERT_FALSE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN, -1, TEST_AUX_PIN));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(1));
  TEST_ASSERT_TRUE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(TEST_AUX_PIN));
  TEST_ASSERT_EQUAL(TEST_AUX_PIN, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(TEST_AUX_PIN, uart_get_TxPin(1));
  TEST_ASSERT_FALSE(Serial1.setPins(-1, -1, TEST_AUX_PIN, -1));
  TEST_ASSERT_FALSE(Serial1.setPins(-1, -1, -1, TEST_AUX_PIN));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(TEST_AUX_PIN));
  TEST_ASSERT_TRUE(read_open_drain_enabled(TEST_AUX_PIN));

  // Keeping both data pins while adding CTS must preserve one-wire ownership and the driver.
  TEST_ASSERT_TRUE(Serial1.setPins(-1, -1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(TEST_AUX_PIN));
  TEST_ASSERT_TRUE(Serial1.setPins(-1, -1, NEW_RX1, -1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(TEST_AUX_PIN, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(TEST_AUX_PIN, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(TEST_AUX_PIN));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_CTS, perimanGetPinBusType(NEW_RX1));
  Serial1.end();

  // Back to split, then implicit one-wire via setPins(-1, currentRx)
  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  TEST_ASSERT_TRUE(Serial1.setPins(-1, NEW_RX1));
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(NEW_RX1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(NEW_TX1));
  TEST_ASSERT_EQUAL(GPIO_FLOATING, read_rx_pull_mode(NEW_RX1));
  TEST_ASSERT_TRUE(read_open_drain_enabled(NEW_RX1));

  // Leave one-wire while keeping RX via -1; the kept RX must regain its pull.
  TEST_ASSERT_TRUE(Serial1.setPins(-1, NEW_TX1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX, perimanGetPinBusType(NEW_RX1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_TX, perimanGetPinBusType(NEW_TX1));
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));
  TEST_ASSERT_FALSE(read_open_drain_enabled(NEW_RX1));

  // Enter through the other implicit form, then leave while keeping TX via -1.
  TEST_ASSERT_TRUE(Serial1.setPins(NEW_TX1, -1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(NEW_TX1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(NEW_RX1));
  TEST_ASSERT_EQUAL(GPIO_FLOATING, read_rx_pull_mode(NEW_TX1));
  TEST_ASSERT_TRUE(read_open_drain_enabled(NEW_TX1));
  TEST_ASSERT_TRUE(Serial1.setPins(NEW_RX1, -1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX, perimanGetPinBusType(NEW_RX1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_TX, perimanGetPinBusType(NEW_TX1));
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));
  TEST_ASSERT_FALSE(read_open_drain_enabled(NEW_TX1));

  // Explicit split -> one-wire collapsing onto the former RX pad, then re-expand to split.
  TEST_ASSERT_TRUE(Serial1.setPins(NEW_RX1, NEW_RX1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(NEW_RX1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(NEW_TX1));
  TEST_ASSERT_EQUAL(GPIO_FLOATING, read_rx_pull_mode(NEW_RX1));
  TEST_ASSERT_TRUE(read_open_drain_enabled(NEW_RX1));
  TEST_ASSERT_TRUE(Serial1.setPins(NEW_RX1, NEW_TX1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX, perimanGetPinBusType(NEW_RX1));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_TX, perimanGetPinBusType(NEW_TX1));
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));
  TEST_ASSERT_FALSE(read_open_drain_enabled(NEW_RX1));
  Serial1.end();

  Serial.println("Same-pin validation test successful");
}

void same_pin_pull_disabled_test(void) {
  log_d("One-wire mode disables RX internal pull");

  Serial1.end();
  reset_serial_pin_options(Serial1);
  test_serial_begin(Serial1, TEST_AUX_PIN, TEST_AUX_PIN, 115200, true);
  TEST_ASSERT_EQUAL(GPIO_FLOATING, read_rx_pull_mode(TEST_AUX_PIN));
  TEST_ASSERT_TRUE(read_open_drain_enabled(TEST_AUX_PIN));
  Serial1.end();

  Serial.println("Same-pin pull disabled test successful");
}

void same_pin_transmission_test(void) {
  log_d("One-wire UART echo on shared pin");

  Serial1.end();
  String recv;
  reset_serial_pin_options(Serial1);
  test_serial_begin(Serial1, TEST_AUX_PIN, TEST_AUX_PIN);
  Serial1.onReceive([&recv]() {
    while (Serial1.available()) {
      char c = Serial1.read();
      if (c > 31 && c < 128) {
        recv += c;
      }
    }
  });
  uart_internal_loopback(1, TEST_AUX_PIN);
  // The HAL configures the shared pad open-drain, whose released-HIGH level is only
  // defined by an external pull-up. This CI sketch must run with no external parts
  // (including in simulators), so drive the loopback push-pull for a deterministic
  // pad level here. OD configuration itself is asserted in the validation/pull tests.
  force_push_pull_for_loopback(TEST_AUX_PIN);
  delay(50);
  recv = "";
  Serial1.print("ONEWIRE");
  Serial1.flush();
  delay(150);
  TEST_ASSERT_EQUAL_STRING("ONEWIRE", recv.c_str());
  Serial1.end();

  Serial.println("Same-pin transmission test successful");
}

void same_pin_periman_test(void) {
  log_d("One-wire pin uses UART_RX_TX periman type; external deinit terminates UART");

  Serial1.end();
  reset_serial_pin_options(Serial1);
  test_serial_begin(Serial1, TEST_AUX_PIN, TEST_AUX_PIN);
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_UART_RX_TX, perimanGetPinBusType(TEST_AUX_PIN));
  TEST_ASSERT_TRUE(Serial1);

  pinMode(TEST_AUX_PIN, INPUT);
  delay(50);
  TEST_ASSERT_FALSE(Serial1);
  Serial1.end();

  Serial.println("Same-pin periman test successful");
}

void same_pin_mode_rejection_test(void) {
  log_d("RS485 and IrDA reject same-pin configuration; setMode rejects active one-wire");

  Serial1.end();
  reset_serial_pin_options(Serial1);
  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);

  TEST_ASSERT_TRUE(Serial1.setMode(UART_MODE_RS485_HALF_DUPLEX));
  TEST_ASSERT_FALSE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN));

  TEST_ASSERT_TRUE(Serial1.setMode(UART_MODE_UART));
  TEST_ASSERT_TRUE(Serial1.setMode(UART_MODE_IRDA));
  TEST_ASSERT_FALSE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN));

  TEST_ASSERT_TRUE(Serial1.setMode(UART_MODE_UART));
  TEST_ASSERT_TRUE(Serial1.setPins(TEST_AUX_PIN, TEST_AUX_PIN));
  TEST_ASSERT_FALSE(Serial1.setMode(UART_MODE_RS485_HALF_DUPLEX));
  TEST_ASSERT_FALSE(Serial1.setMode(UART_MODE_IRDA));
  TEST_ASSERT_TRUE(Serial1.setMode(UART_MODE_UART));
  Serial1.end();

  Serial.println("Same-pin mode rejection test successful");
}

void same_pin_split_transition_test(void) {
  log_d("Split <-> one-wire transitions keep driver alive");

  Serial1.end();
  String recv;
  reset_serial_pin_options(Serial1);
  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  Serial1.onReceive([&recv]() {
    while (Serial1.available()) {
      char c = Serial1.read();
      if (c > 31 && c < 128) {
        recv += c;
      }
    }
  });
  uart_internal_loopback(1, NEW_RX1);
  delay(50);
  recv = "";
  Serial1.print("SPLIT");
  Serial1.flush();
  delay(150);
  TEST_ASSERT_EQUAL_STRING("SPLIT", recv.c_str());
  TEST_ASSERT_TRUE(Serial1);

  Serial1.end();
  test_serial_begin(Serial1, TEST_AUX_PIN, TEST_AUX_PIN);
  Serial1.onReceive([&recv]() {
    while (Serial1.available()) {
      char c = Serial1.read();
      if (c > 31 && c < 128) {
        recv += c;
      }
    }
  });
  TEST_ASSERT_TRUE(Serial1);
  uart_internal_loopback(1, TEST_AUX_PIN);
  // Same-pin loopback is driven push-pull for a deterministic pad level with no
  // external pull-up (see same_pin_transmission_test).
  force_push_pull_for_loopback(TEST_AUX_PIN);
  recv = "";
  Serial1.print("SHARED");
  Serial1.flush();
  delay(150);
  TEST_ASSERT_EQUAL_STRING("SHARED", recv.c_str());

  TEST_ASSERT_TRUE(Serial1.setPins(NEW_RX1, NEW_TX1));
  TEST_ASSERT_TRUE(Serial1);
  TEST_ASSERT_EQUAL(NEW_RX1, uart_get_RxPin(1));
  TEST_ASSERT_EQUAL(NEW_TX1, uart_get_TxPin(1));
  uart_internal_loopback(1, NEW_RX1);
  recv = "";
  Serial1.print("SPLIT2");
  Serial1.flush();
  delay(150);
  TEST_ASSERT_EQUAL_STRING("SPLIT2", recv.c_str());
  Serial1.end();

  Serial.println("Same-pin split transition test successful");
}

void rx_pull_setpins_reattach_test(void) {
  log_d("RX pull follows pin changes and setRxInvert()");

  Serial1.end();
  reset_serial_pin_options(Serial1);
  test_serial_begin(Serial1, NEW_RX1, NEW_TX1);
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_RX1));

  TEST_ASSERT_TRUE(Serial1.setPins(NEW_TX1, NEW_RX1));
  TEST_ASSERT_EQUAL(GPIO_PULLUP_ONLY, read_rx_pull_mode(NEW_TX1));

  Serial1.setRxInvert(true);
  TEST_ASSERT_EQUAL(GPIO_PULLDOWN_ONLY, read_rx_pull_mode(NEW_TX1));
  Serial1.end();

  Serial.println("RX pull setPins reattach test successful");
}

/* Main functions */

void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);
  while (!Serial) {
    delay(10);
  }

  uart_test_configs = {
#if SOC_UART_HP_NUM >= 2 && defined(RX1) && defined(TX1)
#if CONFIG_IDF_TARGET_ESP32P4
    // Using an ESP32-P4X-Function-EV-Board requires the broken-out pins on J1
    new UARTTestConfig(1, Serial1, 2, 3),  // RX1 = 2, TX1 = 3; ESP32-P4 only: TAB5 (ECO-2) = OK || P4X EV board = OK
#else
    // Non-ESP32-P4 targets should use the regular UART1 pins
    new UARTTestConfig(1, Serial1, RX1, TX1),
#endif
#endif
#if SOC_UART_HP_NUM >= 3 && defined(RX2) && defined(TX2)
    new UARTTestConfig(2, Serial2, RX2, TX2),
#endif
#if SOC_UART_HP_NUM >= 4 && defined(RX3) && defined(TX3)
    new UARTTestConfig(3, Serial3, RX3, TX3),
#endif
#if SOC_UART_HP_NUM >= 5 && defined(RX4) && defined(TX4)
    new UARTTestConfig(4, Serial4, RX4, TX4)
#endif
  };

  if (TEST_UART_NUM == 0) {
    log_e("This test requires at least one UART besides UART0 configured");
    abort();
  }

  log_d("TEST_UART_NUM = %d", TEST_UART_NUM);
  Serial.printf("UART validation: TEST_UART_NUM=%d\r\n", TEST_UART_NUM);
  for (auto *ref : uart_test_configs) {
    UARTTestConfig &config = *ref;
    Serial.printf("  UART%d default RX=%d TX=%d\r\n", config.uart_num, config.default_rx_pin, config.default_tx_pin);
  }
  Serial.printf("  Serial1 alt split RX=%d TX=%d one-wire=%d\r\n", NEW_RX1, NEW_TX1, TEST_AUX_PIN);
  Serial.flush();

  log_d("Setup done. Starting tests");

  UNITY_BEGIN();
  RUN_TEST(begin_when_running_test);
  RUN_TEST(basic_transmission_test);
  RUN_TEST(resize_buffers_test);
  RUN_TEST(change_baudrate_test);
  RUN_TEST(change_cpu_frequency_test);
  RUN_TEST(disabled_uart_calls_test);
  RUN_TEST(enabled_uart_calls_test);
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2
  RUN_TEST(auto_baudrate_test);
#endif
  RUN_TEST(periman_test);
  RUN_TEST(change_pins_test);
  RUN_TEST(irda_mode_test);
  RUN_TEST(concurrent_uart_pin_detach_test);
  RUN_TEST(mid_remap_detach_test);
  RUN_TEST(cross_task_mid_remap_detach_test);
  RUN_TEST(inter_uart_pin_move_test);
  RUN_TEST(same_uart_pin_swap_test);
  RUN_TEST(move_rx_tx_to_cts_rts_test);
  RUN_TEST(cross_uart_cts_rts_test);
  RUN_TEST(rx_pull_pre_begin_api_test);
  RUN_TEST(rx_pull_inversion_test);
  RUN_TEST(same_pin_validation_test);
  RUN_TEST(same_pin_pull_disabled_test);
  RUN_TEST(same_pin_transmission_test);
  RUN_TEST(same_pin_periman_test);
  RUN_TEST(same_pin_mode_rejection_test);
  RUN_TEST(same_pin_split_transition_test);
  RUN_TEST(rx_pull_setpins_reattach_test);
  RUN_TEST(end_when_stopped_test);
  RUN_TEST(hardware_flow_control_test);
  UNITY_END();
}

void loop() {}

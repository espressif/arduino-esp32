#######
LP Core
#######

About
-----

The ESP32-C5, ESP32-C6, ESP32-P4, and ESP32-S31 have an LP core, a small RISC-V core that keeps running while the main CPU is in deep sleep.
A sketch uses it by placing ``arduino_ulp_lp_code.h`` in the sketch folder. The build compiles that file, links the prebuilt LP runtime from the chip libraries, and embeds the image in the firmware.
The sketch loads the image with ``ulp_lp_core_load_binary()`` and starts it with ``ulp_lp_core_run()``.

A sketch without ``arduino_ulp_lp_code.h`` has no LP program. The build writes a stub header, and calling ``LP_CORE_IMAGE_DECLARE()`` without that file is a compile error. On an LP chip, startup then returns the LP program reserve to ``malloc()``.

The LP program is C. It includes the LP core headers (``ulp_lp_core.h`` and the headers for the peripherals it uses). The sketch does not include ``arduino_ulp_lp_code.h``. The file begins with:

.. code-block:: c

    #ifndef IS_ULP_COCPU
    #error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
    #endif

``IS_ULP_COCPU`` is defined only while that file is compiled for the LP core.

Supported chips
---------------

.. list-table::
    :header-rows: 1

    * - SoC
      - LP core
      - Peripherals used by the examples
    * - ESP32-C5
      - Yes
      - GPIO, LP timer, LP I2C, LP UART
    * - ESP32-C6
      - Yes
      - GPIO, LP timer, LP I2C, LP UART
    * - ESP32-P4
      - Yes
      - Those, plus LP SPI, LP ADC, the LP mailbox, and touch
    * - ESP32-S31
      - Yes
      - Those except LP ADC. Touch uses its own channel map
    * - ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3
      - No
      - These examples do not run on these chips

An example that needs a peripheral the selected chip does not have stops on ``#error`` before the image is linked.

The LP program
--------------

``main()`` runs once each time the LP timer or another wakeup source starts the coprocessor. Returning from ``main()`` halts the LP core until the next wakeup.

A global in ``arduino_ulp_lp_code.h`` is available to the sketch under the name ``ulp_<name>``. A ``static`` variable stays inside the LP image. The access matches the C type: a ``uint16_t readings[3]`` global is a ``volatile uint16_t *``, an ``int32_t`` stays an ``int32_t``, a ``float`` stays a ``float``, and a struct is a ``volatile uint8_t *``.

``AnalogRead`` is the short form. The LP program stores two ADC samples:

.. code-block:: c

    volatile int adc_raw[2] = {0, 0};
    volatile int adc_mv[2] = {0, 0};

    int main(void) {
        int raw0 = 0;
        lp_core_lp_adc_read_channel_raw(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN0, &raw0);
        adc_raw[0] = raw0;
        lp_core_printf("lpadc1 chan0 raw value = %d\r\n", raw0);
        return 0;
    }

The sketch reads those arrays as ``ulp_adc_raw`` and ``ulp_adc_mv``. In this example the LP core prints them on the LP UART, and the sketch does not read them.

The main CPU initializes peripherals before the image runs. ``AnalogRead`` calls ``lp_core_lp_adc_init()``, ``lp_core_lp_adc_config_channel()``, and ``lp_core_uart_init()``, then loads and starts the image:

.. code-block:: arduino

    #include "lp_core_image.h"

    LP_CORE_IMAGE_DECLARE();

    void setup() {
        lp_core_lp_adc_init(ADC_UNIT_1);
        ulp_lp_core_load_binary(lp_core_image, lp_core_image_len);
        ulp_lp_core_run(&lp_cfg);
        esp_deep_sleep_start();
    }

``LP_CORE_IMAGE_DECLARE()`` is required whenever the sketch calls ``ulp_lp_core_load_binary()``: it embeds the image and registers a constructor that keeps the LP program reserve out of the heap. Including ``lp_core_image.h`` and calling ``ulp_lp_core_load_binary()`` without it lets ``initArduino()`` release the reserve to ``malloc()``, and loading the binary would then overwrite heap memory.

Other examples share state the same way. ``Periodic`` uses ``ulp_lp_timer_intr_count``. ``I2C_LightSensor`` uses ``ulp_lux``. ``SPI_TemperatureHumiditySensor`` uses ``ulp_temperature`` and ``ulp_humidity``. ``TouchButton`` uses ``ulp_touch_data``.

Output from ``lp_core_printf()`` and ``lp_core_print_str()`` goes to the LP UART. USB serial is the main CPU. After deep sleep, USB serial stops and the LP UART continues.

LP RAM
------

``CONFIG_ULP_COPROC_RESERVE_MEM`` is the LP program. The build fails when the linked image is larger than that reserve. What remains of LP RAM, about 7 KB, holds the deep-sleep wake stub and ``RTC_DATA_ATTR`` variables. Fixed holes (the RTC timer and bootloader block, and on ESP32-P4 the LP ROM and the deep-sleep workaround) sit outside both of those regions.

A sketch with no ``arduino_ulp_lp_code.h`` does not load an LP program. On the ESP32-C5, ESP32-C6, ESP32-P4, and ESP32-S31, ``initArduino()`` gives that program reserve back to the heap. ``malloc()`` and ``ESP.getFreeHeap()`` can use it. DMA allocations stay in SRAM. The wake stub, ``RTC_DATA_ATTR``, and the fixed holes stay reserved. ``ulp_lp_core_load_binary()`` must not be called in that sketch: it clears the reserve and would overwrite the heap. ``LP_CORE_IMAGE_DECLARE()`` keeps the reserve for the LP image.

.. list-table::
    :header-rows: 1

    * - SoC
      - LP RAM
      - LP program
      - Wake stub and ``RTC_DATA_ATTR``
    * - ESP32-C5, ESP32-C6
      - 16 KB
      - 9176 bytes
      - 7 KB
    * - ESP32-P4 (v3.00 or newer)
      - 32 KB
      - 23680 bytes
      - 7 KB
    * - ESP32-P4 (Before v3.00)
      - 32 KB
      - 23936 bytes
      - 7 KB
    * - ESP32-S31
      - 32 KB
      - 25560 bytes
      - 7 KB

Inside the program reserve, the first 128 bytes are the exception vectors and the last 16 bytes hold the sleep period the main CPU writes before ``ulp_lp_core_run()``. Globals such as ``adc_raw`` live in the middle and appear in the sketch as ``ulp_adc_raw``.

ESP-IDF references
------------------

The calls below are the ESP-IDF LP core component. The chip libraries ship the LP headers and ``libulp_lp_core.a``, and the Arduino build uses them to compile ``arduino_ulp_lp_code.h``. The IDF manual describes the coprocessor, deep sleep, and the same C API:

* `ESP32-C6 LP core <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-reference/system/ulp-lp-core.html>`_
* `ESP32-C5 LP core <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c5/api-reference/system/ulp-lp-core.html>`_
* `ESP32-P4 LP core <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-reference/system/ulp-lp-core.html>`_
* `ESP32-S31 LP core <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s31/api-reference/system/ulp-lp-core.html>`_
* `LP core examples <https://github.com/espressif/esp-idf/tree/v6.1.1/examples/system/ulp/lp_core>`_

The main CPU side (``ulp_lp_core_load_binary()``, ``ulp_lp_core_run()``, ``ulp_lp_core_stop()``, ``lp_core_uart_init()``, ``lp_core_i2c_master_init()``, ``lp_core_lp_adc_init()``, and ``lp_core_lp_spi_bus_initialize()``) is documented on that same IDF page. The coprocessor compiles the LP headers from the chip libraries. The list below is the part those examples call.

LP core API
-----------

Include only the header the program uses. ``ESP_OK`` is 0. A failed call is ``!= ESP_OK``. A timeout of ``-1`` waits until the transfer finishes.

``ulp_lp_core_utils.h``
***********************

``ulp_lp_core_wakeup_main_processor()`` wakes the main CPU from deep sleep. The sketch sees that wake as ``BIT(ESP_SLEEP_WAKEUP_ULP)`` after ``esp_sleep_enable_ulp_wakeup()``.

``ulp_lp_core_delay_us(uint32_t us)`` delays on the LP core. The main CPU stays asleep during the delay.

Returning from ``main()`` halts the LP core until the next timer tick or GPIO wake. ``TimerInterrupt`` does not return. It stays in ``wfi``.

``ulp_lp_core_gpio.h``
**********************

``ulp_lp_core_gpio_init(lp_io_num)`` enables the pad on the LP core. ``ulp_lp_core_gpio_input_enable(lp_io_num)`` makes it an input. ``ulp_lp_core_gpio_get_level(lp_io_num)`` returns 0 or 1. ``ulp_lp_core_gpio_clear_intr_status()`` clears the LP GPIO interrupt after a pin wake, so the same press does not fire again.

``ulp_lp_core_print.h`` and ``ulp_lp_core_uart.h``
**************************************************

The main CPU calls ``lp_core_uart_init()`` before the image runs. Prints go out that UART, not USB serial.

``lp_core_printf(const char *format, ...)`` prints a formatted line. It is large on chips without an LP ROM. ``lp_core_print_str(const char *str)`` prints a string. ``lp_core_print_char(char c)`` prints one character. ``lp_core_print_hex(int h)`` prints eight hex digits. ``lp_core_print_dec_two_digits(int d)`` prints two decimal digits. ``lp_core_uart_tx_flush(uart_port)`` waits until those bytes have left the UART. The port in the examples is ``LP_UART_NUM_0``.

``ulp_lp_core_i2c.h``
*********************

The main CPU calls ``lp_core_i2c_master_init()`` first. On the LP core, ``lp_core_i2c_master_write_to_device()`` writes bytes and ``lp_core_i2c_master_read_from_device()`` reads bytes. The timeout argument is in LP CPU cycles. ``ESP_ERR_INVALID_RESPONSE`` is a NACK.

``ulp_lp_core_spi.h``
*********************

The main CPU calls ``lp_core_lp_spi_bus_initialize()`` and ``lp_core_lp_spi_bus_add_device()`` first. ``lp_core_lp_spi_master_transfer(lp_spi_transaction_t *trans, int32_t cycles_to_wait)`` runs one full-duplex transfer. The transaction names the TX buffer, the RX buffer, and the length in bytes.

``ulp_lp_core_lp_adc_shared.h``
*******************************

ESP32-P4 only. The main CPU calls ``lp_core_lp_adc_init()`` and ``lp_core_lp_adc_config_channel()``. The LP core then calls ``lp_core_lp_adc_read_channel_raw()`` for the 12-bit count and ``lp_core_lp_adc_read_channel_converted()`` for millivolts.

``ulp_lp_core_lp_timer_shared.h`` and ``ulp_lp_core_interrupts.h``
******************************************************************

When the sketch sets ``lp_timer_sleep_duration_us``, returning from ``main()`` arms the next wake and this alarm overrides ``ulp_lp_core_lp_timer_set_wakeup_time()``. ``TimerInterrupt`` leaves that duration at 0 and arms the timer itself.

``ulp_lp_core_intr_enable()`` turns on LP interrupts. ``ulp_lp_core_lp_timer_intr_enable(bool)`` unmasks the timer interrupt. The handler must be named ``ulp_lp_core_lp_timer_intr_handler``. It calls ``ulp_lp_core_lp_timer_intr_clear()`` and then ``ulp_lp_core_lp_timer_set_wakeup_time(uint64_t sleep_duration_us)`` for the next tick.

``ulp_lp_core_touch.h``
***********************

The main CPU starts the touch controller and its filter before the image runs. ``lp_core_touch_pad_read_benchmark(int channel, uint32_t *benchmark)`` reads the idle level. ``lp_core_touch_pad_filter_read_smooth(int channel, uint32_t *smooth)`` reads the filtered level. Each buffer holds one word per enabled sample frequency. The touch example compares the first frequency: ``smooth[0] - benchmark[0]`` above the example threshold.

``ulp_lp_core_mailbox.h``
*************************

ESP32-P4 and ESP32-S31. ``lp_core_mailbox_init(lp_mailbox_t *mailbox, lp_mailbox_config_t *config)`` opens the mailbox. Pass ``NULL`` for the default config. ``lp_core_mailbox_send()`` and ``lp_core_mailbox_receive()`` move one ``uint32_t``. ``lp_core_mailbox_send_async()`` queues one message and returns. The main CPU side of the same mailbox is ``mailbox_hp.c`` in the Mailbox example, because the mailbox types are C.

Examples
--------

The examples are in ``libraries/LPCore/examples``:

* ``PinWake`` - a button on an LP GPIO wakes the main CPU.
* ``Periodic`` - the LP timer wakes the main CPU every 2 seconds.
* ``TimerInterrupt`` - the LP timer interrupt counts while the main CPU stays awake.
* ``I2C_LightSensor`` - a BH1750 on LP I2C wakes the main CPU when the light crosses a threshold.
* ``LPPrint`` - the LP core prints on the LP UART.
* ``SPI_TemperatureHumiditySensor`` - a BME280 on LP SPI. Temperature above 30 °C wakes the main CPU. ESP32-P4 and ESP32-S31.
* ``Mailbox`` - the two cores exchange messages. ESP32-P4 and ESP32-S31.
* ``AnalogRead`` - the LP ADC reads two pins and prints them on the LP UART. ESP32-P4.
* ``TouchButton`` - a debounced touch wakes the main CPU (GPIO2 on ESP32-P4, GPIO6 on ESP32-S31). ESP32-P4 and ESP32-S31.

Open the example ``.ino``. ``arduino_ulp_lp_code.h`` is a second tab and stays in the sketch folder. Select a board from that example's supported-targets table, upload, and open the Serial Monitor at 115200 baud. Examples that print from the LP core also need a USB-to-UART adapter on the LP UART pins listed in the example.

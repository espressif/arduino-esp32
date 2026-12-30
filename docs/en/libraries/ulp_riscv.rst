###
ULP
###

About
-----

The ESP32, ESP32-S2, and ESP32-S3 can run a ULP program from RTC slow memory while the main CPU is in deep sleep. The ESP32-S2 and ESP32-S3 have a ULP RISC-V coprocessor. The ESP32, the ESP32-S2, and the ESP32-S3 have an FSM ULP.

The ULP RISC-V coprocessor is a small RISC-V core.
A sketch uses it by placing ``arduino_ulp_lp_code.h`` in the sketch folder. The build compiles that file with the RISC-V toolchain shipped in the core, links the prebuilt ULP runtime from the chip libraries, and embeds the image in the firmware.
The sketch loads the image with ``ulp_riscv_load_binary()`` and starts it with ``ulp_riscv_config_and_run()`` or ``ulp_riscv_run()``.

These chips use an Xtensa main CPU, while the ULP image still targets RISC-V. The build does not use the sketch compiler for ``arduino_ulp_lp_code.h``.

A sketch without ``arduino_ulp_lp_code.h`` gets a stub header, and calling ``ULP_RISCV_IMAGE_DECLARE()`` without that file is a compile error. On any chip other than the ESP32-S2 and ESP32-S3 the same macro is a compile error. The same build also assembles an FSM program from ``ulp_fsm_main.h``. That file is described under :ref:`ulp-source-files` and :ref:`ulp-fsm`.

.. _ulp-source-files:

Source files
------------

A sketch folder can contain one or both of these files. The sketch does not include either file. The prebuild hook builds the images, and the sketch includes the generated ``ulp_riscv_image.h`` or ``ulp_fsm_image.h``.

.. list-table::
    :header-rows: 1

    * - File
      - Coprocessor
      - Chips
      - Language
    * - ``arduino_ulp_lp_code.h``
      - ULP RISC-V
      - ESP32-S2, ESP32-S3
      - C, compiled by ``riscv32-esp-elf-gcc -x c``. RISC-V instructions go in this same file as GNU ``__asm__`` statements.
    * - ``ulp_fsm_main.h``
      - FSM ULP
      - ESP32, ESP32-S2, ESP32-S3
      - FSM assembly, assembled by ``esp32ulp-elf``. Instructions include ``move``, ``ld``, ``st``, ``add``, ``sub``, ``jump``, ``jumpr``, ``halt``, and ``wake``. Comments use ``/* */`` because the hook preprocesses the file.

``arduino_ulp_lp_code.h`` includes the ULP RISC-V headers (``ulp_riscv.h`` and the headers for the peripherals it uses). The file begins with:

.. code-block:: c

    #ifndef IS_ULP_COCPU
    #error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
    #endif

``IS_ULP_COCPU`` is defined only while that file is compiled for the ULP RISC-V coprocessor. A global in either coprocessor file is available to the sketch as ``ulp_<name>``. A ``static`` variable in the C file stays inside the RISC-V image. For ULP RISC-V, the access matches the C type: a ``uint16_t readings[3]`` global is a ``volatile uint16_t *``, an ``int32_t`` stays an ``int32_t``, a ``float`` stays a ``float``, and a struct is a ``volatile uint8_t *``. The FSM label ``entry`` is ``ulp_entry``.

The hook assembles only ``ulp_fsm_main.h``, and that assembler accepts the FSM instruction set. A ``.S`` file in the sketch folder is compiled for the Xtensa main CPU.

On the ESP32-S2 and ESP32-S3 the two images share the 4096-byte RTC slow-memory reserve and run one at a time. A sketch that contains both files loads one image, stops that coprocessor, then loads the other. ``Mixed_FSM_RISCV_Counter`` does that. The ESP32 reserve for the FSM image is 512 bytes, and that chip has no RISC-V ULP.

Supported chips
---------------

.. list-table::
    :header-rows: 1

    * - SoC
      - ULP RISC-V
      - FSM ULP
      - Peripherals used by the RISC-V examples
    * - ESP32
      - No
      - Yes
      - ``FSM_SmoothBlink`` and ``TouchButton_ESP32``
    * - ESP32-S2
      - Yes
      - Yes
      - GPIO, ULP timer, ADC, RTC I2C, bit-banged UART, 1-Wire
    * - ESP32-S3
      - Yes
      - Yes
      - GPIO, ULP timer, ADC, RTC I2C, bit-banged UART
    * - ESP32-C2, ESP32-C3, ESP32-C5, ESP32-C6, ESP32-C61, ESP32-H2, ESP32-P4, ESP32-S31
      - No
      - No
      - These sketches stop on ``#error``

A sketch that needs a coprocessor the selected chip does not have stops on ``#error`` before the image is linked.

The RISC-V program
------------------

``main()`` in ``arduino_ulp_lp_code.h`` runs once each time the ULP timer or a GPIO wakeup starts the coprocessor. Returning from ``main()`` halts the ULP until the next wakeup. RISC-V instructions in that program are ``__asm__`` statements in this same C file.

``RISCV_AsmCounter`` is ``Periodic`` with the increment written that way. ``t0`` holds the address and ``t1`` holds the value. The C comment is outside the instruction string:

.. code-block:: c

    __asm__ volatile (
        "la   t0, wake_count\n"  /* uint32_t *p = &wake_count; */
        "lw   t1, 0(t0)\n"       /* uint32_t value = *p; */
        "addi t1, t1, 1\n"       /* value = value + 1; */
        "sw   t1, 0(t0)\n"       /* *p = value; */
    );

The wake of the main CPU stays ``ulp_riscv_wakeup_main_processor()``. That call writes the chip RTC register.

``PinWake`` is the short form. The ULP program wakes the main CPU when GPIO0 is low:

.. code-block:: c

    int main(void) {
        ulp_riscv_wakeup_main_processor();
        ulp_riscv_delay_us(500000);
        ulp_riscv_gpio_wakeup_clear();
        return 0;
    }

The GPIO wakeup is level-triggered. The 500 ms delay gives time to release the button. ``ulp_riscv_gpio_wakeup_clear()`` drops the latched wakeup. A pin that is still low after that clear starts ``main()`` again.

The main CPU enables the internal pull-up, arms the low-level wakeup, and holds the pad before loading the image. ``gpio_config()`` with the pull left unset turns the RTC pull-up off, and deep sleep then leaves a released button low. The sketch loads and starts the image only on a cold boot:

.. code-block:: arduino

    #include "ulp_riscv_image.h"

    ULP_RISCV_IMAGE_DECLARE();

    void setup() {
        const bool ulp_wakeup = (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;
        if (!ulp_wakeup) {
            gpio_wakeup_enable(GPIO_NUM_0, GPIO_INTR_LOW_LEVEL);
            ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len);
            ulp_riscv_cfg_t config = {
                .wakeup_source = ULP_RISCV_WAKEUP_SOURCE_GPIO,
            };
            ulp_riscv_config_and_run(&config);
        }
        esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
        esp_sleep_enable_ulp_wakeup();
        esp_deep_sleep_start();
    }

``ULP_RISCV_IMAGE_DECLARE()`` defines ``ulp_riscv_image`` and ``ulp_riscv_image_len``.

RTC slow memory
---------------

``CONFIG_ULP_COPROC_RESERVE_MEM`` is 4096 bytes on the ESP32-S2 and ESP32-S3. The build fails when the linked image is larger than that reserve. ``ulp_riscv_load_binary()`` also rejects a binary above 8 KiB. The Arduino reserve is the limit that applies here.

The ULP linker script places the program at address 0. The same bytes are visible to the main CPU at that address plus ``0x50000000``. A global such as ``count`` therefore appears in the sketch as ``ulp_count``.

ESP-IDF references
------------------

The calls below are the ESP-IDF ULP RISC-V component. The chip libraries ship the ULP headers and ``libulp_riscv.a``, and the Arduino build uses them to compile ``arduino_ulp_lp_code.h``. The IDF manual describes the coprocessor, deep sleep, and the same C API:

* `ESP32-S2 ULP RISC-V <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s2/api-reference/system/ulp-risc-v.html>`_
* `ESP32-S3 ULP RISC-V <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html>`_
* `ULP RISC-V examples <https://github.com/espressif/esp-idf/tree/v6.1.1/examples/system/ulp/ulp_riscv>`_

The main CPU side (``ulp_riscv_load_binary()``, ``ulp_riscv_config_and_run()``, ``ulp_riscv_run()``, ``ulp_set_wakeup_period()``, ``ulp_riscv_timer_stop()``, and ``ulp_riscv_halt()``) is documented on that same IDF page. The coprocessor compiles the ULP headers from the chip libraries. The list below is the part ``PinWake`` and a timer wake call.

ULP RISC-V API
--------------

``ESP_OK`` is 0. A failed call is ``!= ESP_OK``.

``ulp_riscv.h``
***************

``ulp_riscv_load_binary(const uint8_t *program_binary, size_t program_size_bytes)`` copies the embedded image into RTC slow memory.

``ulp_riscv_config_and_run(ulp_riscv_cfg_t *cfg)`` selects the wakeup source and arms the coprocessor. ``ULP_RISCV_WAKEUP_SOURCE_GPIO`` starts it from the RTC GPIO wakeup. ``ULP_RISCV_WAKEUP_SOURCE_TIMER`` starts it from the ULP timer. The call does not start a GPIO-triggered program immediately. The program runs when the selected source fires.

``ulp_riscv_run()`` is ``ulp_riscv_config_and_run()`` with the timer source. On the ESP32-S2 and ESP32-S3 it also runs the loaded program once while it selects the RISC-V coprocessor. Deep sleep clears that wakeup. ``Periodic`` and ``RISCV_AsmCounter`` restore ``ulp_wake_count`` so the printed count increases once per timer period.

``ulp_set_wakeup_period(size_t period_index, uint32_t period_us)`` sets the timer period. ``PinWake`` does not call it. A timer example passes index 0 and the period in microseconds before ``ulp_riscv_run()``. The declaration is in ``ulp_common.h``.

``ulp_riscv_timer_stop()`` stops later timer wakes. It does not abort a program that is already running. ``ulp_riscv_timer_resume()`` starts that timer again.

``ulp_riscv_halt()``, called on the main CPU, stops the timer and suspends the coprocessor. ``ulp_riscv_reset()`` resets the coprocessor from the main CPU.

``driver/gpio.h`` and ``esp_sleep.h``
*************************************

For ``ULP_RISCV_WAKEUP_SOURCE_GPIO``, the main CPU configures the pad before ``ulp_riscv_config_and_run()``. ``gpio_config()`` sets the pin as an input with ``GPIO_PULLUP_ENABLE``. ``gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL)`` arms the low level. ``gpio_hold_en(pin)`` keeps that configuration while the digital domain is off.

``esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)`` keeps the RTC peripherals powered so the pin can be sampled. ``esp_sleep_enable_ulp_wakeup()`` lets the ULP wake the main CPU. The sketch reads that wake with ``BIT(ESP_SLEEP_WAKEUP_ULP)`` from ``esp_sleep_get_wakeup_causes()``.

``ulp_riscv_utils.h``
*********************

These calls run on the coprocessor.

``ulp_riscv_wakeup_main_processor()`` requests a wakeup of the main CPU. The ULP can continue running; halting it is not required for the wakeup.

``ulp_riscv_delay_us(uint32_t us)`` delays execution on the ULP without controlling whether the main CPU is awake.

``ulp_riscv_gpio_wakeup_clear()`` clears the latched GPIO wakeup. Without it, a low pin starts the program again as soon as it halts.

Returning from ``main()`` calls ``ulp_riscv_halt()`` on the coprocessor. If the timer is still running, the next timer tick starts ``main()`` again. ``ulp_riscv_timer_stop()`` on the main CPU prevents that.

``ulp_riscv_adc.h`` and ``ulp_riscv_adc_ulp_core.h``
****************************************************

The main CPU calls ``ulp_riscv_adc_init()`` before ``ulp_riscv_load_binary()``. ``AnalogRead`` uses ADC1 channel 0 on GPIO1, 12 dB attenuation, and ``ADC_ULP_MODE_RISCV``. ``esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)`` keeps that configuration during deep sleep.

The coprocessor calls ``ulp_riscv_adc_read_channel()``. ``AnalogRead`` stores the raw reading and wakes the main CPU when it is above 2000. ``ADC_BITWIDTH_DEFAULT`` is 13 bits on the ESP32-S2 (full scale 8191) and 12 bits on the ESP32-S3 (full scale 4095). The sketch prints that raw reading.

``ulp_riscv_i2c.h``
*******************

The main CPU calls ``ulp_riscv_i2c_master_init()`` before ``ulp_riscv_load_binary()``. ``I2C_BMP180`` uses ``ULP_RISCV_I2C_DEFAULT_CONFIG()``: SDA on GPIO3, SCL on GPIO2, internal pull-ups, and the fast-mode timing for that chip. RTC I2C accepts only GPIO1 or GPIO3 for SDA, and only GPIO0 or GPIO2 for SCL.

On a later wake the sketch calls ``ulp_riscv_timer_stop()`` and ``ulp_riscv_halt()`` before it uses that same peripheral, then ``ulp_riscv_timer_resume()`` before deep sleep. The coprocessor calls ``ulp_riscv_i2c_master_read_from_device()`` and ``ulp_riscv_i2c_master_write_to_device()`` from ``ulp_riscv_i2c_ulp_core.h``.

``ulp_riscv_uart_ulp_core.h`` and ``ulp_riscv_print.h``
*******************************************************

``LPPrint`` runs ``main()`` in a loop, so the ULP does not halt and does not wake the main CPU. ``ulp_riscv_uart_init()`` bit-bangs GPIO4 as an open-drain TX pin. The published runtime uses 9600 baud. ``ulp_riscv_print_str()`` and ``ulp_riscv_print_hex()`` send the count once per second while the main CPU is in deep sleep.

.. _ulp-fsm:

FSM ULP
-------

``ulp_fsm_main.h`` is the FSM program for the ESP32, the ESP32-S2, and the ESP32-S3. The hook preprocesses it and assembles it with the bundled ``esp32ulp-elf`` toolchain (installed with the core tools under ``tools/esp32ulp-elf``; a released core passes its bin directory as ``--fsm-bin``). The generated header is ``ulp_fsm_image.h``. The sketch includes the chip ULP header (``esp32/ulp.h``, ``esp32s2/ulp.h``, or ``esp32s3/ulp.h``), declares the image, and starts it at the ``entry`` label:

.. code-block:: arduino

    #include "ulp_fsm_image.h"

    ULP_FSM_IMAGE_DECLARE();

    ulp_load_binary(0, ulp_fsm_image, ulp_fsm_image_len / sizeof(uint32_t));
    ulp_set_wakeup_period(0, 20000);
    ulp_run(&ulp_entry - RTC_SLOW_MEM);

``ulp_load_binary()`` takes the program size in 32-bit words. ``ulp_run()`` takes the entry address as a word offset from the start of RTC slow memory. ``ulp_timer_stop()`` stops later timer wakes. The program's own ``halt`` instruction waits for the next timer wake.

A counter that adds one on every wake:

.. code-block:: text

    .bss
    .global validation_count
    validation_count:
        .long 0

    .text
    .global entry
    entry:
        move r1, validation_count  /* r1 = &validation_count; */
        ld r0, r1, 0               /* r0 = validation_count; */
        add r0, r0, 1              /* r0 = r0 + 1; */
        st r0, r1, 0               /* validation_count = r0; */
        halt                       /* wait for the next timer wake */

The sketch reads that variable as ``ulp_validation_count``. ``ulp_load_binary()`` clears the FSM ``.bss``, so the sketch writes any initial value after the load and before ``ulp_run()``.

The FSM instruction set and the main-CPU calls are in the ESP-IDF ULP FSM manual:

* `ESP32 ULP FSM <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/ulp.html>`_
* `ESP32-S2 ULP FSM <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s2/api-reference/system/ulp.html>`_
* `ESP32-S3 ULP FSM <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp.html>`_

Examples
--------

The example is in ``libraries/ULP/examples``:

* ``PinWake`` — the BOOT button on GPIO0 wakes the main CPU. The sketch enables the internal pull-up. A released button stays in deep sleep.
* ``Periodic`` — the ULP timer wakes the main CPU every 2 seconds. ``ulp_wake_count`` increases by 1 per wake. No wiring.
* ``RISCV_AsmCounter`` — the same 2-second wake. The increment is four RISC-V instructions in ``arduino_ulp_lp_code.h``. Each instruction has its C statement in a comment. ESP32-S2 and ESP32-S3.
* ``AnalogRead`` — GPIO1 is ADC1 channel 0. The ULP samples it once per second and wakes the main CPU when the raw reading is above 2000.
* ``I2C_BMP180`` — a BMP180 on GPIO3 (SDA) and GPIO2 (SCL). The ULP samples it every 2 seconds and wakes the main CPU when the raw temperature is above 25000 or the raw pressure is above 50000.
* ``LPPrint`` — GPIO4 is a bit-banged UART TX at 9600 baud. The ULP prints a count once per second while the main CPU stays in deep sleep. A second USB-to-serial adapter reads that pin.
* ``DS18B20`` — ESP32-S2 only. A DS18B20 on GPIO4. The ULP starts a conversion, reads it 750 ms later, and wakes the main CPU above 32.5 °C.
* ``Interrupts`` — the ULP triggers a software interrupt once per second and wakes the main CPU every five counts (5, 10, 15, ...). A rising edge on GPIO0 also wakes it. This example requires ``CONFIG_ULP_RISCV_INTERRUPT_ENABLE`` in the published S2/S3 runtime.
* ``Mixed_FSM_RISCV_Counter`` — the ULP FSM counts from 0 to 100, the RISC-V ULP continues from 100 to 500, and the main CPU finishes at 1500. The FSM assembly is in ``ulp_fsm_main.h`` in the sketch folder. The two coprocessors run one after the other in the same RTC reserve.
* ``FSM_SmoothBlink`` — the FSM assembly in ``ulp_fsm_main.h`` fades GPIO2 while the main CPU is in deep sleep. This sketch builds for the ESP32, the ESP32-S2, and the ESP32-S3. The sketch folder contains ``ulp_fsm_main.h``.
* ``RISCV_SmoothBlink`` — the ULP RISC-V program fades GPIO2 while the main CPU is in deep sleep. The main CPU changes the fade time every 5 seconds. ESP32-S2 and ESP32-S3 only.
* ``TouchButton_S2_S3`` — a debounced touch on GPIO1 wakes the main CPU once per press. ESP32-S2 and ESP32-S3.
* ``TouchButton_ESP32`` — the FSM assembly in ``ulp_fsm_main.h`` debounces a touch on GPIO4 and wakes the main CPU once per press. ESP32 only.

Open the example ``.ino``. Leave ``arduino_ulp_lp_code.h``, ``ulp_fsm_main.h``, or both in the sketch folder. A RISC-V sketch needs an ESP32-S2 or ESP32-S3. ``FSM_SmoothBlink`` also accepts the ESP32. ``TouchButton_ESP32`` is the ESP32. ``Mixed_FSM_RISCV_Counter`` needs both coprocessors, so it is the ESP32-S2 or ESP32-S3. Upload and open the Serial Monitor at 115200 baud.

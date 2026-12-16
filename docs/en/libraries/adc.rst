###
ADC
###

About
-----

ADC (analog to digital converter) is a very common peripheral used to convert an analog signal such as voltage
to a digital form so that it can be read and processed by a microcontroller.

ADCs are very useful in control and monitoring applications since most sensors
(e.g., temperature, pressure, force) produce analog output voltages.

.. note:: Each SoC or module has a different number of ADCs with a different number of channels and pins available. Refer to the datasheet of each board for more info.

Arduino-ESP32 ADC API
---------------------

ADC OneShot mode
****************


The ADC OneShot mode API is fully compatible with Arduino's ``analogRead`` function.
When you call the ``analogRead`` or ``analogReadMilliVolts`` function, it returns the result of a single conversion on the requested pin.

.. note::
   On **ESP32-S31** ``analogRead`` logs an error and returns 0. The sample does not fit in a 16-bit linear code. Use ``analogReadComparator`` for the raw sample, or ``analogReadMilliVolts`` for the voltage.

analogRead
^^^^^^^^^^

This function is used to get the ADC raw value for a given pin/ADC channel. On ESP32-S31 it logs an error and returns 0.

.. code-block:: arduino

    uint16_t analogRead(uint8_t pin);

* ``pin`` GPIO pin to read analog value

This function will return analog raw value (non-calibrated).

analogReadComparator
^^^^^^^^^^^^^^^^^^^^

This function is available on **ESP32-S31** only. It returns the full 17-bit comparator vector (0 to 131071).

.. code-block:: arduino

    uint32_t analogReadComparator(uint8_t pin);

* ``pin`` GPIO pin to read the comparator vector

The result is not a linear code: 0 V is not raw 0, and even and odd channels run in opposite directions. Use ``analogReadMilliVolts`` for the voltage.

analogReadMilliVolts
^^^^^^^^^^^^^^^^^^^^

This function is used to get the ADC raw value for a given pin/ADC channel and convert it to a calibrated result in millivolts.

.. code-block:: arduino

    int32_t analogReadMilliVolts(uint8_t pin);

* ``pin`` GPIO pin to read analog value

This function will return an analog value in millivolts (calibrated). The result is signed, so a voltage below 0 V stays negative.

.. note::
   On **ESP32-S31** the calibrated result covers about -2000 mV to +2000 mV. A pin tied to GND reads about 0 mV. Voltages above +2000 mV clip.

.. note::
   Oneshot and continuous cannot run on the same ADC unit. A oneshot read takes over continuous mode only when that pin is the only continuous pin. If continuous owns any other pin, the read fails and continuous keeps running: call ``analogContinuousStop`` and ``analogContinuousDeinit`` first. ``analogContinuous`` takes over oneshot pins only when every oneshot pin on that unit is in its pin list. Call ``analogDetach`` on a oneshot pin that will not be part of that list.

analogDetach
^^^^^^^^^^^^

This function releases a pin from ADC oneshot. The oneshot unit is deleted when this was the last oneshot pin on that unit.

.. code-block:: arduino

    bool analogDetach(uint8_t pin);

* ``pin`` GPIO pin to release

This function returns ``true`` when the pin was in oneshot mode and has been released.
It returns ``false`` when ``pin`` is not an ADC pin or is not in oneshot mode.

analogReadResolution
^^^^^^^^^^^^^^^^^^^^

This function is used to set the resolution of an ``analogRead`` return value. The default is 12 bits (range from 0 to 4095).
When a different resolution is set, the values read will be shifted to match the given resolution.

.. note::
   For **ESP32-S2 chip revision v0.0**, the default ADC resolution is 13 bits (0-8191) due to the `ADC-112 errata <https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32s2/03-errata-description/esp32s2/sar-adc-bit1-no-flip.html>`_. This is fixed in later revisions (v1.0+), which use the standard 12-bit resolution.

.. note::
   On **ESP32-S31** ``analogReadResolution`` is not supported and logs an error. ``analogReadComparator`` always returns the full 17-bit vector. Shifting that vector would corrupt the sample.

Range is 1 - 16. The default value will be used, if this function is not used.

.. note:: For the ESP32, the resolution is between 9 to 12 and it will change the ADC hardware resolution. Else the value will be shifted.

.. code-block:: arduino

    void analogReadResolution(uint8_t bits);

* ``bits`` sets analog read resolution

analogSetAttenuation
^^^^^^^^^^^^^^^^^^^^

This function is used to set the attenuation for all channels.

Input voltages can be attenuated before being input to the ADCs.
There are 4 available attenuation options; the higher the attenuation is, the higher the measurable input voltage could be.

ESP32-S31 has a single attenuation option, ``ADC_11db``. The name matches the other chips. Electrically it is 0 dB (``ADC_ATTEN_DB_0``), with a calibrated range of about -2000 mV to +2000 mV. ``analogSetAttenuation`` and ``analogSetPinAttenuation`` are not supported and log an error.

The measurable input voltage differs for each chip. See the table below for detailed information.

.. tabs::

   .. tab:: ESP32

      ================  ===============================
      Attenuation       Measurable input voltage range
      ================  ===============================
      ``ADC_0db``       100 mV ~ 950 mV
      ``ADC_2_5db``     100 mV ~ 1250 mV
      ``ADC_6db``       150 mV ~ 1750 mV
      ``ADC_11db``      150 mV ~ 3100 mV
      ================  ===============================

   .. tab:: ESP32-S2

      ================  ===============================
      Attenuation       Measurable input voltage range
      ================  ===============================
      ``ADC_0db``       0 mV ~ 750 mV
      ``ADC_2_5db``     0 mV ~ 1050 mV
      ``ADC_6db``       0 mV ~ 1300 mV
      ``ADC_11db``      0 mV ~ 2500 mV
      ================  ===============================

   .. tab:: ESP32-C3

      ================  ===============================
      Attenuation       Measurable input voltage range
      ================  ===============================
      ``ADC_0db``       0 mV ~ 750 mV
      ``ADC_2_5db``     0 mV ~ 1050 mV
      ``ADC_6db``       0 mV ~ 1300 mV
      ``ADC_11db``      0 mV ~ 2500 mV
      ================  ===============================

   .. tab:: ESP32-S3

      ================  ===============================
      Attenuation       Measurable input voltage range
      ================  ===============================
      ``ADC_0db``       0 mV ~ 950 mV
      ``ADC_2_5db``     0 mV ~ 1250 mV
      ``ADC_6db``       0 mV ~ 1750 mV
      ``ADC_11db``      0 mV ~ 3100 mV
      ================  ===============================

   .. tab:: ESP32-S31

      ================  ===============================
      Attenuation       Measurable input voltage range
      ================  ===============================
      ``ADC_11db``      -2000 mV ~ 2000 mV
      ================  ===============================

.. code-block:: arduino

    void analogSetAttenuation(adc_attenuation_t attenuation);

* ``attenuation`` sets the attenuation.

analogSetPinAttenuation
^^^^^^^^^^^^^^^^^^^^^^^

This function is used to set the attenuation for a specific pin/ADC channel. For more information refer to `analogSetAttenuation`_.

.. code-block:: arduino

    void analogSetPinAttenuation(uint8_t pin, adc_attenuation_t attenuation);

* ``pin`` selects the specific pin for attenuation settings.
* ``attenuation`` sets the attenuation.

analogSetWidth
^^^^^^^^^^^^^^

.. note:: This function is only available for ESP32 chip.

This function is used to set the hardware sample bits and read resolution.
Default is 12 bits (0 - 4095).
Range is 9 - 12.

.. code-block:: arduino

    void analogSetWidth(uint8_t bits);

ADC Continuous mode
*******************

ADC Continuous mode is an API designed for performing analog conversions on multiple pins in the background,
with the feature of receiving a callback upon completion of these conversions to access the results.

This API allows you to specify the desired number of conversions per pin within a single cycle, along with its corresponding sampling rate.
The outcome of the ``analogContinuousRead`` function is an array of ``adc_continuous_result_t`` structures.
These structures hold both the raw average value and the average value in millivolts for each pin.

.. note::
   On **ESP32-S31** the raw field is the last comparator-vector sample. Each sample is calibrated on its own, and ``avg_read_mvolts`` is the average of those millivolt results. Averaging the raw vectors would not be the voltage of the average.

analogContinuous
^^^^^^^^^^^^^^^^

This function is used to configure ADC continuous peripheral on selected pins.

.. code-block:: arduino

    bool analogContinuous(const uint8_t pins[], size_t pins_count, uint32_t conversions_per_pin, uint32_t sampling_freq_hz, void (*userFunc)(void));

* ``pins[]`` array of pins to be set up
* ``pins_count`` count of pins in array
* ``conversions_per_pin`` sets how many conversions per pin will run each ADC cycle
* ``sampling_freq_hz`` sets sampling frequency of ADC in Hz
* ``userFunc`` sets callback function to be called after adc conversion is done (can be set to ``NULL``)

This function will return ``true`` if configuration is successful.
If ``false`` is returned, error occurs and ADC continuous was not configured.

analogContinuousRead
^^^^^^^^^^^^^^^^^^^^

This function is used to read ADC continuous data to the result buffer. The result buffer is an array of ``adc_continuous_result_t``.

.. code-block:: arduino

    typedef struct {
        uint8_t pin;           /*!<ADC pin */
        uint8_t channel;       /*!<ADC channel */
        int avg_read_raw;      /*!<ADC average raw data */
        int avg_read_mvolts;   /*!<ADC average voltage in mV */
    } adc_continuous_result_t;

.. code-block:: arduino

    bool analogContinuousRead(adc_continuous_result_t ** buffer, uint32_t timeout_ms);

* ``buffer`` conversion result buffer to read from ADC in adc_continuous_result_t format.
* ``timeout_ms`` time to wait for data in milliseconds.

This function will return ``true`` if reading is successful and ``buffer`` is filled with data.
If ``false`` is returned, reading has failed and ``buffer`` is set to NULL.

analogContinuousStart
^^^^^^^^^^^^^^^^^^^^^

This function is used to start ADC continuous conversions.

.. code-block:: arduino

    bool analogContinuousStart();

This function will return ``true`` if ADC continuous is successfully started.
If ``false`` is returned, starting ADC continuous has failed.

analogContinuousStop
^^^^^^^^^^^^^^^^^^^^

This function is used to stop ADC continuous conversions.

.. code-block:: arduino

    bool analogContinuousStop();

This function will return ``true`` if ADC continuous is successfully stopped.
If ``false`` is returned, stopping ADC continuous has failed.

analogContinuousDeinit
^^^^^^^^^^^^^^^^^^^^^^

This function is used to deinitialize ADC continuous peripheral.

.. code-block:: arduino

    bool analogContinuousDeinit();

This function will return ``true`` if ADC continuous is successfully deinitialized.
If ``false`` is returned, deinitilization of ADC continuous has failed.

analogContinuousSetAtten
^^^^^^^^^^^^^^^^^^^^^^^^

This function is used to set the attenuation for ADC continuous peripheral. For more information refer to `analogSetAttenuation`_.

.. code-block:: arduino

    void analogContinuousSetAtten(adc_attenuation_t attenuation);

* ``attenuation`` sets the attenuation (default is ``ADC_11db``).

.. note::
   On **ESP32-S31**, ``analogContinuousSetAtten`` is not supported and logs an error. The only range is already active: ``ADC_11db``, 0 dB, about -2000 mV to +2000 mV. See `analogSetAttenuation`_.

analogContinuousSetWidth
^^^^^^^^^^^^^^^^^^^^^^^^

This function is used to set the hardware resolution bits.
Default value is 12 bits (0 - 4095), except on ESP32-S31 where it is fixed at 17 bits.

.. note:: On ESP32, the supported range is 9 to 12 bits. On ESP32-S31 ``analogContinuousSetWidth`` is not supported and logs an error. The width stays at 17 bits.

.. code-block:: arduino

    void analogContinuousSetWidth(uint8_t bits);

* ``bits`` sets resolution bits.


Example Applications
********************

Here is an example of how to use the ADC in OneShot mode or you can run Arduino example 01.Basics -> AnalogReadSerial.

.. literalinclude:: ../../../libraries/ESP32/examples/AnalogRead/AnalogRead.ino
    :language: arduino

Here is an example of how to use the ADC in Continuous mode.

.. literalinclude:: ../../../libraries/ESP32/examples/AnalogReadContinuous/AnalogReadContinuous.ino
    :language: arduino

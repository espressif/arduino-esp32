/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif

#include "soc/soc_caps.h"

#if !SOC_LP_ADC_SUPPORTED
#error "AnalogRead requires a target with LP ADC hardware (SOC_LP_ADC_SUPPORTED, e.g. ESP32-P4)."
#endif

#include <stdint.h>
#include "ulp_lp_core_print.h"
#include "ulp_lp_core_lp_adc_shared.h"
#include "ulp_lp_core_uart.h"

/* ESP32-P4 LP ADC1 channels 4 and 5 map to GPIO20 and GPIO21. */
#define EXAMPLE_LP_ADC1_CHAN0 ADC_CHANNEL_4
#define EXAMPLE_LP_ADC1_CHAN1 ADC_CHANNEL_5

/*
 * These arrays are exported to the sketch as ulp_adc_raw and ulp_adc_mv.
 * A static variable in this file would stay private to the LP image.
 * This example prints the samples on the LP UART. The sketch does not read them.
 * lp_core_lp_adc_init() has to run on the main CPU before this image starts,
 * or both channels stay at 0.
 */
volatile int adc_raw[2] = {0, 0};
volatile int adc_mv[2] = {0, 0};

/* One LP timer wake. Returning from main() halts the LP core until the next second. */
int main(void) {
  int raw0 = 0, raw1 = 0;
  int mv0 = 0, mv1 = 0;

  lp_core_lp_adc_read_channel_raw(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN0, &raw0);
  lp_core_lp_adc_read_channel_converted(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN0, &mv0);
  adc_raw[0] = raw0;
  adc_mv[0] = mv0;
  lp_core_printf("lpadc1 chan0 raw value = %d\r\n", raw0);
  lp_core_printf("lpadc1 chan0 converted value = %d mV\r\n", mv0);

  lp_core_lp_adc_read_channel_raw(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN1, &raw1);
  lp_core_lp_adc_read_channel_converted(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN1, &mv1);
  adc_raw[1] = raw1;
  adc_mv[1] = mv1;
  lp_core_printf("lpadc1 chan1 raw value = %d\r\n", raw1);
  lp_core_printf("lpadc1 chan1 converted value = %d mV\r\n", mv1);

  lp_core_printf("\n");
  lp_core_uart_tx_flush(LP_UART_NUM_0);

  return 0;
}

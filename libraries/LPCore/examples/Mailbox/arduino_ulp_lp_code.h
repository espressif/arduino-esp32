/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif

#include <stdint.h>
#include "ulp_lp_core_utils.h"
#include "ulp_lp_core_mailbox.h"

static lp_mailbox_t mailbox;

#define VALUES_COUNT 10

/* The sum goes back through lp_core_mailbox_send_async(). The squares of the ten values add up to 2957. */
int main(void) {
  uint32_t sum = 0;
  lp_message_t messages[VALUES_COUNT] = {
    2, 5, 7, 9, 11, 13, 17, 23, 27, 31,
  };

  lp_core_mailbox_init(&mailbox, NULL);

  for (int i = 0; i < VALUES_COUNT; i++) {
    if (lp_core_mailbox_send(mailbox, messages[i], -1) != ESP_OK) {
      break;
    }
  }

  for (int i = 0; i < VALUES_COUNT; i++) {
    if (lp_core_mailbox_receive(mailbox, &messages[i], -1) != ESP_OK) {
      break;
    }
    sum += messages[i];
  }

  ulp_lp_core_delay_us(10000);
  lp_core_mailbox_send_async(mailbox, sum);

  while (1) {
  }

  return 0;
}

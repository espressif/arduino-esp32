/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mailbox_hp.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lp_core_mailbox.h"

#define VALUES_COUNT 10

static lp_mailbox_t s_mailbox;
static lp_message_t s_values[VALUES_COUNT];
static SemaphoreHandle_t s_ready;
static volatile int s_idx;

static void rcv_callback(lp_message_t msg) {
  BaseType_t task_awoken = pdFALSE;
  if (s_idx < VALUES_COUNT) {
    s_values[s_idx++] = msg;
  }
  if (s_idx == VALUES_COUNT) {
    xSemaphoreGiveFromISR(s_ready, &task_awoken);
    if (task_awoken != pdFALSE) {
      portYIELD_FROM_ISR();
    }
  }
}

esp_err_t mailbox_exchange(int *sum_out) {
  lp_message_t sum = 0;
  esp_err_t err;

  if (sum_out == NULL) {
    return ESP_ERR_INVALID_ARG;
  }

  s_idx = 0;
  s_ready = xSemaphoreCreateBinary();
  if (s_ready == NULL) {
    return ESP_ERR_NO_MEM;
  }

  /* Let the LP core reach lp_core_mailbox_init() before this side opens the mailbox. */
  vTaskDelay(pdMS_TO_TICKS(100));

  err = lp_core_mailbox_init(&s_mailbox, NULL);
  if (err != ESP_OK) {
    vSemaphoreDelete(s_ready);
    return err;
  }

  err = lp_core_mailbox_receive_async(s_mailbox, VALUES_COUNT, rcv_callback);
  if (err != ESP_OK) {
    lp_core_mailbox_deinit(s_mailbox);
    vSemaphoreDelete(s_ready);
    return err;
  }

  if (xSemaphoreTake(s_ready, portMAX_DELAY) != pdTRUE) {
    lp_core_mailbox_deinit(s_mailbox);
    vSemaphoreDelete(s_ready);
    return ESP_ERR_TIMEOUT;
  }

  for (int i = 0; i < VALUES_COUNT; i++) {
    lp_message_t squared = s_values[i] * s_values[i];
    err = lp_core_mailbox_send(s_mailbox, squared, portMAX_DELAY);
    if (err != ESP_OK) {
      lp_core_mailbox_deinit(s_mailbox);
      vSemaphoreDelete(s_ready);
      return err;
    }
  }

  err = lp_core_mailbox_receive(s_mailbox, &sum, portMAX_DELAY);
  lp_core_mailbox_deinit(s_mailbox);
  vSemaphoreDelete(s_ready);
  if (err != ESP_OK) {
    return err;
  }

  *sum_out = (int)sum;
  return ESP_OK;
}

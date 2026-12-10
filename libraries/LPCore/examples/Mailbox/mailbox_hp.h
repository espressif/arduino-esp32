#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The IDF header declares `typedef struct lp_mailbox_t* lp_mailbox_t`, which is
 * valid C and not valid C++. This file is compiled as C and runs the exchange.
 * The LP core must already be running.
 */
esp_err_t mailbox_exchange(int *sum_out);

#ifdef __cplusplus
}
#endif

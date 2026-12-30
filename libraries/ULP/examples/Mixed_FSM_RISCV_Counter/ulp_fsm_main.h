/* clang-format off */
/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "soc/rtc_cntl_reg.h"
#include "soc/soc_ulp.h"

	.bss
	.global fsm_counter
fsm_counter:
	.long 0

	.text
	.global entry
entry:
	/* if (fsm_counter >= 100) wake the main CPU. Otherwise fsm_counter++ and wait. */
	move r1, fsm_counter   /* r1 = &fsm_counter; */
	ld r0, r1, 0           /* r0 = fsm_counter; */
	jumpr done, 100, ge    /* if (r0 >= 100) goto done; */
	add r0, r0, 1          /* r0 = r0 + 1; */
	st r0, r1, 0           /* fsm_counter = r0; */
	halt                   /* wait for the next timer wake */

done:
	wake                   /* wake the main CPU */
	halt                   /* wait for the next timer wake */
         /* clang-format on */

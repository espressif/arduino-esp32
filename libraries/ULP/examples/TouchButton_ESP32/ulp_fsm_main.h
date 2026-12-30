/* clang-format off */
/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "TouchButton_ESP32 FSM source requires the original ESP32."
#endif

#include "soc/rtc_cntl_reg.h"
#include "soc/sens_reg.h"
#include "soc/soc_ulp.h"

	.bss
	/* The sketch stores an idle reading minus 1000. A finger lowers the raw count. */
	.global threshold
threshold:
	.long 0

	.global touch_data
touch_data:
	.long 0

	.global active_count
active_count:
	.long 0

	.global latched
latched:
	.long 0

	.text
	.global entry
entry:
	/* r3 = touch measurement. Pad 0 is the high half of SENS_SAR_TOUCH_OUT1. 0 means no sample yet. */
	READ_RTC_REG(SENS_SAR_TOUCH_OUT1_REG, SENS_TOUCH_MEAS_OUT0_S, 16) /* r0 = measurement; */
	move r3, r0            /* r3 = measurement; */
	move r0, r3            /* r0 = r3; jumpr compares R0 */
	jumpr have_meas, 1, ge /* if (r0 >= 1) goto have_meas; */
	jump idle              /* goto idle; */

have_meas:
	/*
	 * A finger lowers the count, so a press is threshold - measurement > 0.
	 * ov means the subtraction underflowed (measurement > threshold).
	 * eq means the two values are equal.
	 */
	move r1, threshold     /* r1 = &threshold; */
	ld r1, r1, 0           /* r1 = threshold; */
	sub r0, r1, r3         /* r0 = threshold - measurement; */
	jump idle, ov          /* if (measurement > threshold) goto idle; */
	jump idle, eq          /* if (measurement == threshold) goto idle; */

	/* active_count = min(active_count + 1, 3); */
	move r1, active_count  /* r1 = &active_count; */
	ld r2, r1, 0           /* r2 = active_count; */
	move r0, r2            /* r0 = r2; */
	jumpr at_limit, 3, ge  /* if (r0 >= 3) goto at_limit; */
	add r2, r2, 1          /* r2 = r2 + 1; */
	st r2, r1, 0           /* active_count = r2; */
at_limit:
	move r0, r2            /* r0 = active_count; */
	jumpr check_latch, 3, ge /* if (r0 >= 3) goto check_latch; */
	jump done              /* goto done; */
check_latch:
	/* if (!latched && rdy_for_wakeup) { latched = 1; touch_data = 1; wake(); } */
	move r1, latched       /* r1 = &latched; */
	ld r0, r1, 0           /* r0 = latched; */
	jumpr done, 1, ge      /* if (r0 >= 1) goto done; */
	READ_RTC_REG(RTC_CNTL_LOW_POWER_ST_REG, RTC_CNTL_RDY_FOR_WAKEUP_S, 1)
	jumpr done, 1, lt      /* if (!rdy_for_wakeup) goto done; retry next tick */
	move r0, 1             /* r0 = 1; */
	st r0, r1, 0           /* latched = 1; */
	move r1, touch_data    /* r1 = &touch_data; */
	st r0, r1, 0           /* touch_data = 1; */
	wake                   /* wake the main CPU */
	jump done              /* goto done; */

idle:
	/* if (active_count == 0) halt; else active_count--. Reaching 0 releases the latch. */
	move r1, active_count  /* r1 = &active_count; */
	ld r2, r1, 0           /* r2 = active_count; */
	move r0, r2            /* r0 = r2; */
	jumpr idle_dec, 1, ge  /* if (r0 >= 1) goto idle_dec; */
	jump done              /* goto done; */
idle_dec:
	sub r2, r2, 1          /* r2 = r2 - 1; */
	st r2, r1, 0           /* active_count = r2; */
	move r0, r2            /* r0 = r2; */
	jumpr done, 1, ge      /* if (r0 >= 1) goto done; */
	move r1, latched       /* r1 = &latched; */
	move r0, 0             /* r0 = 0; */
	st r0, r1, 0           /* latched = 0; */

done:
	halt                   /* wait for the next timer wake */
/* clang-format on */

/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "soc/rtc_io_channel.h"
#include "soc/rtc_io_reg.h"
#include "soc/soc_ulp.h"

/* GPIO2's RTC channel and the OUT data shift differ per chip. Both come from that chip's headers. */
#define LED_BIT (RTCIO_GPIO2_CHANNEL + RTC_GPIO_OUT_DATA_S)

.bss.global duty duty
  :.long 0

     .global direction direction
  :.long 0

     /* The main CPU writes this. Each outer loop reads it once. 0 would wrap the repeat count, so it becomes 1. */
     .global fade_delay fade_delay
  :.long 0

     .text.global entry entry :
  /* duty = 0;  jumpr compares R0, so the value to test is copied there first. */
  move r1,
  duty /* r1 = &duty; */
    move r0,
  0 /* r0 = 0; */
  st r0,
  r1,
  0 /* duty = r0; */
  /* direction = 1; */
  move r1,
  direction /* r1 = &direction; */
    move r0,
  1 /* r0 = 1; */
  st r0,
  r1,
  0 /* direction = r0; */

  loop :
  /* r3 = fade_delay; if (r3 < 1) r3 = 1; */
  move r3,
  fade_delay /* r3 = &fade_delay; */
    ld r3,
  r3,
  0 /* r3 = fade_delay; */
  move r0,
  r3 /* r0 = r3; */
    jumpr pwm_burst,
  1,
  ge /* if (r0 >= 1) goto pwm_burst; */
    move r3,
  1 /* r3 = 1; */

  pwm_burst :
  /* if (duty >= 1) keep GPIO2 on for duty loop counts. */
  move r2,
  duty /* r2 = &duty; */
    ld r2,
  r2,
  0 /* r2 = duty; */
  move r0,
  r2 /* r0 = r2; */
    jumpr led_on,
  1,
  ge             /* if (r0 >= 1) goto led_on; */
    jump led_off /* goto led_off; */

      led_on : WRITE_RTC_REG(RTC_GPIO_OUT_W1TS_REG, LED_BIT, 1, 1) /* GPIO2 = 1; */
               on_wait :
  /* while (r2 >= 1) r2--; */
  sub r2,
  r2,
  1 /* r2 = r2 - 1; */
  move r0,
  r2 /* r0 = r2; */
  jumpr on_wait,
  1,
  ge /* if (r0 >= 1) goto on_wait; */

  led_off :
  /* r2 = 100 - duty; if (r2 >= 1) keep GPIO2 off for that many counts. */
  move r2,
  duty /* r2 = &duty; */
  ld r2,
  r2,
  0 /* r2 = duty; */
  move r0,
  100 /* r0 = 100; */
  sub r0,
  r0,
  r2 /* r0 = 100 - duty; */
  move r2,
  r0 /* r2 = r0; */
  jumpr led_clear,
  1,
  ge              /* if (r0 >= 1) goto led_clear; */
  jump burst_done /* goto burst_done; */

  led_clear : WRITE_RTC_REG(RTC_GPIO_OUT_W1TC_REG, LED_BIT, 1, 1) /* GPIO2 = 0; */
              off_wait :
  /* while (r2 >= 1) r2--; */
  sub r2,
  r2,
  1 /* r2 = r2 - 1; */
  move r0,
  r2 /* r0 = r2; */
  jumpr off_wait,
  1,
  ge /* if (r0 >= 1) goto off_wait; */

  burst_done :
  /* r3--; if (r3 >= 1) repeat this PWM burst. */
  sub r3,
  r3,
  1 /* r3 = r3 - 1; */
  move r0,
  r3 /* r0 = r3; */
  jumpr pwm_burst,
  1,
  ge /* if (r0 >= 1) goto pwm_burst; */

  /* if (direction >= 1) raise the duty, otherwise lower it. */
  move r1,
  duty /* r1 = &duty; */
  ld r1,
  r1,
  0 /* r1 = duty; */
  move r2,
  direction /* r2 = &direction; */
  ld r2,
  r2,
  0 /* r2 = direction; */
  move r0,
  r2 /* r0 = r2; */
  jumpr duty_up,
  1,
  ge /* if (r0 >= 1) goto duty_up; */

  move r0,
  r1 /* r0 = duty; */
  jumpr duty_down,
  1,
  ge /* if (r0 >= 1) goto duty_down; */
  /* duty is 0: reverse and start raising it. */
  move r2,
  direction /* r2 = &direction; */
  move r0,
  1 /* r0 = 1; */
  st r0,
  r2,
  0            /* direction = 1; */
  jump duty_up /* goto duty_up; */

  duty_down :
  /* duty = duty - 2; */
  sub r1,
  r1,
  2 /* r1 = r1 - 2; */
  move r0,
  duty /* r0 = &duty; */
  st r1,
  r0,
  0         /* duty = r1; */
  jump loop /* goto loop; */

  duty_up : move r0,
            r1 /* r0 = duty; */
            jumpr duty_top,
            100,
            ge /* if (r0 >= 100) goto duty_top; */
            /* duty = duty + 2; */
            add r1,
            r1,
            2 /* r1 = r1 + 2; */
            move r0,
            duty /* r0 = &duty; */
            st r1,
            r0,
            0         /* duty = r1; */
            jump loop /* goto loop; */

            duty_top :
  /* direction = 0; then lower the duty. */
  move r2,
  direction /* r2 = &direction; */
  move r0,
  0 /* r0 = 0; */
  st r0,
  r2,
  0              /* direction = 0; */
  jump duty_down /* goto duty_down; */

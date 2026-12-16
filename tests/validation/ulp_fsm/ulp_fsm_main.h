/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

	.bss
	.global validation_count
validation_count:
	.long 0

	.text
	.global entry
entry:
	/* validation_count++; then wait for the next timer wake. The sketch reads ulp_validation_count. */
	move r1, validation_count /* r1 = &validation_count; */
	ld r0, r1, 0              /* r0 = validation_count; */
	add r0, r0, 1             /* r0 = r0 + 1; */
	st r0, r1, 0              /* validation_count = r0; */
	halt                      /* wait for the next timer wake */

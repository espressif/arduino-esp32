/* clang-format off */
/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

	.bss
	.global validation_count
validation_count:
	.long 0

	.global validation_double
validation_double:
	.long 0

	.text
	.global entry
entry:
	/* validation_count++ and validation_double += 2; then wait for the next timer wake. */
	move r1, validation_count /* r1 = &validation_count; */
	ld r0, r1, 0              /* r0 = validation_count; */
	add r0, r0, 1             /* r0 = r0 + 1; */
	st r0, r1, 0              /* validation_count = r0; */
	move r1, validation_double /* r1 = &validation_double; */
	ld r0, r1, 0               /* r0 = validation_double; */
	add r0, r0, 2              /* r0 = r0 + 2; */
	st r0, r1, 0               /* validation_double = r0; */
	halt                       /* wait for the next timer wake */
  /* clang-format on */

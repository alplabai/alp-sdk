/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test stand-in for hal_alif's header of the same name: the request header
 * se_soc_reset.c fills, with hal_alif v2.4.0's layout.
 */
#ifndef TEST_FAKE_SERVICES_LIB_PROTOCOL_H
#define TEST_FAKE_SERVICES_LIB_PROTOCOL_H

#include <stdint.h>

typedef struct {
	volatile uint16_t hdr_service_id;
	volatile uint16_t hdr_flags;
	volatile uint16_t hdr_error_code;
	volatile uint16_t hdr_padding;
} service_header_t;

#endif /* TEST_FAKE_SERVICES_LIB_PROTOCOL_H */

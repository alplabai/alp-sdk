/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Plain-CMake tests for the Yocto/libmosquitto MQTT backend
 * (src/backends/mqtt/yocto_drv.c, dispatched through
 * src/mqtt_dispatch.c since the #33 registry migration).
 *
 * Mostly failure paths.  Message delivery is covered against a small
 * scripted broker on 127.0.0.1 (#3253); a full roundtrip needs a real
 * Mosquitto broker on the runner, which is parked behind
 * docs/ci/HW-IN-LOOP.md alongside the on-device coverage.
 *
 * Build with:
 *   cmake -B build -DALP_OS=yocto -DALP_BUILD_TESTS=ON
 *   cmake --build build --target alp_test_iot_mqtt
 *   ctest --test-dir build -R alp_test_iot_mqtt
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "alp/iot.h"
#include "alp/peripheral.h"

#include "test_assert.h"

static void test_null_cfg_returns_null_and_stamps_invalid(void)
{
	alp_mqtt_t *m = alp_mqtt_open(NULL);
	ALP_ASSERT_NULL(m);
	ALP_ASSERT_EQ_INT(alp_last_error(), ALP_ERR_INVAL);
}

static void test_null_broker_uri_returns_null_and_stamps_invalid(void)
{
	alp_mqtt_config_t cfg = {
		.broker_uri    = NULL,
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_NULL(m);
	ALP_ASSERT_EQ_INT(alp_last_error(), ALP_ERR_INVAL);
}

static void test_mqtts_uri_with_default_tls_opens(void)
{
	/* mqtts:// + tls=NULL falls back to the system CA path; open()
     * should succeed (connect() is what proves the TLS handshake
     * against a real broker, parked behind HIL). */
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtts://example.com:8883",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
		.tls           = NULL,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_TRUE(m != NULL);
	if (m != NULL) {
		alp_mqtt_close(m);
	}
}

static void test_mqtts_uri_default_port_8883(void)
{
	/* No explicit port -- the parser should default to 8883 for
     * mqtts://.  Open succeeds regardless; this just confirms the
     * URI parser accepts the bare host. */
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtts://example.com",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_TRUE(m != NULL);
	if (m != NULL) {
		alp_mqtt_close(m);
	}
}

static void test_mqtts_uri_with_explicit_ca_bundle_opens(void)
{
	/* Mosquitto accepts the CA file path eagerly (loads + parses
     * here).  Use /etc/ssl/certs/ca-certificates.crt which exists
     * on every Debian/Ubuntu/Yocto runner libmosquitto-dev ships
     * on; a malformed path is exercised in the next test. */
	alp_mqtt_tls_config_t tls = {
		.ca_file = "/etc/ssl/certs/ca-certificates.crt",
	};
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtts://example.com:8883",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
		.tls           = &tls,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_TRUE(m != NULL);
	if (m != NULL) {
		alp_mqtt_close(m);
	}
}

static void test_mqtts_uri_with_missing_ca_file_fails(void)
{
	/* Bogus CA path -- mosquitto_tls_set fails immediately; we
     * surface that as ALP_ERR_IO via mosq_to_alp. */
	alp_mqtt_tls_config_t tls = {
		.ca_file = "/nonexistent/path/ca.pem",
	};
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtts://example.com:8883",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
		.tls           = &tls,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_NULL(m);
	/* mosquitto returns MOSQ_ERR_INVAL for a missing CA file in
     * some versions and an error mapped to IO in others; we just
     * assert the open refused. */
	ALP_ASSERT_TRUE(alp_last_error() != ALP_OK);
}

static void test_mqtts_uri_insecure_flag_accepted(void)
{
	/* insecure=true is a dev-only escape hatch; it must not break
     * open() and must not require a CA file. */
	alp_mqtt_tls_config_t tls = {
		.insecure = true,
	};
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtts://example.com:8883",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
		.tls           = &tls,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_TRUE(m != NULL);
	if (m != NULL) {
		alp_mqtt_close(m);
	}
}

static void test_unknown_scheme_returns_invalid(void)
{
	alp_mqtt_config_t cfg = {
		.broker_uri    = "http://example.com",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_NULL(m);
	ALP_ASSERT_EQ_INT(alp_last_error(), ALP_ERR_INVAL);
}

static void test_empty_host_returns_invalid(void)
{
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtt://",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_NULL(m);
	ALP_ASSERT_EQ_INT(alp_last_error(), ALP_ERR_INVAL);
}

static void test_bad_port_returns_invalid(void)
{
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtt://example.com:99999",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_NULL(m);
	ALP_ASSERT_EQ_INT(alp_last_error(), ALP_ERR_INVAL);
}

static void test_valid_uri_opens_successfully(void)
{
	/* Open succeeds even without a reachable broker -- connect()
     * is what actually contacts the broker.  This proves the URI
     * parser + mosquitto_new + callback setup all work. */
	alp_mqtt_config_t cfg = {
		.broker_uri    = "mqtt://127.0.0.1:1883",
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	alp_mqtt_t *m = alp_mqtt_open(&cfg);
	ALP_ASSERT_TRUE(m != NULL);
	if (m != NULL) {
		alp_mqtt_close(m);
	}
}

static void test_publish_on_null_returns_not_ready(void)
{
	/* Dispatcher contract (matches the Zephyr side since #33): a NULL
	 * handle is NOT_READY; INVAL is for bad args on a live handle. */
	const uint8_t payload[] = "hello";
	alp_status_t  rc = alp_mqtt_publish(NULL, "t", payload, sizeof(payload), ALP_MQTT_QOS_0, false);
	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOT_READY);
}

static void test_subscribe_on_null_returns_not_ready(void)
{
	alp_status_t rc =
	    alp_mqtt_subscribe(NULL, "t", ALP_MQTT_QOS_0, (alp_mqtt_msg_cb_t)0, (void *)0);
	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOT_READY);
}

static void test_loop_on_null_returns_not_ready(void)
{
	alp_status_t rc = alp_mqtt_loop(NULL, 100);
	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOT_READY);
}

static void test_close_null_is_safe(void)
{
	alp_mqtt_close(NULL);
	ALP_TEST_PASS();
}

static void test_message_size_on_null_returns_zero(void)
{
	ALP_ASSERT_EQ_INT(alp_mqtt_message_size(NULL), 0);
}

/* ---- Message size inside the callback (#3253) ----------------------- */

/* The same two sizes the Zephyr test uses: its default receive buffer,
 * and one byte more. */
#define EXACT_LEN    256u
#define ONE_OVER_LEN 257u

/* Sends one QoS 0 PUBLISH on topic "t".  Every payload used here gives a
 * two-byte MQTT remaining length. */
static void broker_send_publish(int sock, size_t payload_len)
{
	uint8_t      pkt[6 + ONE_OVER_LEN];
	const size_t rem = 3u + payload_len;

	pkt[0] = 0x30;
	pkt[1] = (uint8_t)((rem % 128u) | 0x80u);
	pkt[2] = (uint8_t)(rem / 128u);
	pkt[3] = 0x00;
	pkt[4] = 0x01;
	pkt[5] = 't';
	memset(&pkt[6], 'x', payload_len);
	(void)send(sock, pkt, 6u + payload_len, MSG_NOSIGNAL);
}

/* Reads exactly one MQTT packet and stores what follows its fixed header
 * in body.  TCP does not keep packet boundaries: the client may send
 * SUBSCRIBE before it has seen the CONNACK, so one recv() can return both
 * CONNECT and SUBSCRIBE.  The packets used here are short enough for a
 * one-byte remaining length.  Returns the body length, or -1. */
static int broker_read_packet(int sock, uint8_t type, uint8_t *body, size_t cap)
{
	uint8_t hdr[2];

	if (recv(sock, hdr, sizeof(hdr), MSG_WAITALL) != (ssize_t)sizeof(hdr)) return -1;
	if ((hdr[0] & 0xF0u) != type || hdr[1] >= 0x80u || hdr[1] > cap) return -1;
	if (recv(sock, body, hdr[1], MSG_WAITALL) != (ssize_t)hdr[1]) return -1;
	return hdr[1];
}

/* How the scripted broker answers CONNECT. */
enum connack_mode {
	CONNACK_ACCEPT,
	CONNACK_IN_TWO_PARTS, /* accepts, the second half 200 ms after the first */
	CONNACK_REFUSE,       /* "not authorised" */
	CONNACK_NEVER,
};

struct broker {
	enum connack_mode mode;
	int               listen_sock;
	pthread_t         thread;
	char              uri[40];
};

static void broker_send_connack(int sock, enum connack_mode mode)
{
	const uint8_t connack[] = { 0x20, 0x02, 0x00, (mode == CONNACK_REFUSE) ? 0x05 : 0x00 };

	if (mode == CONNACK_NEVER) return;
	if (mode == CONNACK_IN_TWO_PARTS) {
		const struct timespec pause = { .tv_nsec = 200 * 1000 * 1000 };

		(void)send(sock, connack, 2, MSG_NOSIGNAL);
		(void)nanosleep(&pause, NULL);
		(void)send(sock, &connack[2], 2, MSG_NOSIGNAL);
		return;
	}
	(void)send(sock, connack, sizeof(connack), MSG_NOSIGNAL);
}

/* Scripted broker: CONNECT -> CONNACK, SUBSCRIBE -> SUBACK plus the two
 * messages, then hold the connection until the client closes it. */
static void *broker_thread(void *arg)
{
	const struct broker *b = (const struct broker *)arg;
	uint8_t              buf[128];
	int                  sock = accept(b->listen_sock, NULL, NULL);

	if (sock < 0) return NULL;
	if (broker_read_packet(sock, 0x10, buf, sizeof(buf)) > 0) {
		broker_send_connack(sock, b->mode);
	}
	if (broker_read_packet(sock, 0x80, buf, sizeof(buf)) >= 2) {
		/* The SUBSCRIBE body starts with the packet identifier. */
		const uint8_t suback[] = { 0x90, 0x03, buf[0], buf[1], 0x00 };
		(void)send(sock, suback, sizeof(suback), MSG_NOSIGNAL);
		broker_send_publish(sock, EXACT_LEN);
		broker_send_publish(sock, ONE_OVER_LEN);
	}
	while (recv(sock, buf, sizeof(buf), 0) > 0) {
	}
	close(sock);
	return NULL;
}

/* Returns 0, or -1 after reporting the failure. */
static int broker_start(struct broker *b, enum connack_mode mode)
{
	struct sockaddr_in addr     = { .sin_family = AF_INET };
	socklen_t          addr_len = sizeof(addr);
	int                sock     = socket(AF_INET, SOCK_STREAM, 0);

	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	b->mode              = mode;
	b->listen_sock       = sock;
	if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
	    listen(sock, 1) != 0 || getsockname(sock, (struct sockaddr *)&addr, &addr_len) != 0 ||
	    pthread_create(&b->thread, NULL, broker_thread, b) != 0) {
		ALP_TEST_FAIL("could not start the test broker");
		if (sock >= 0) close(sock);
		return -1;
	}
	(void)snprintf(b->uri, sizeof(b->uri), "mqtt://127.0.0.1:%u", (unsigned)ntohs(addr.sin_port));
	return 0;
}

/* Call it after alp_mqtt_close(). */
static void broker_stop(struct broker *b)
{
	/* Unblocks accept() if the client never connected. */
	(void)shutdown(b->listen_sock, SHUT_RDWR);
	(void)pthread_join(b->thread, NULL);
	close(b->listen_sock);
}

static long elapsed_ms(const struct timespec *start)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (now.tv_sec - start->tv_sec) * 1000L + (now.tv_nsec - start->tv_nsec) / 1000000L;
}

/* Connects to a broker that answers as mode says (#3267). */
static void
check_connect(enum connack_mode mode, uint16_t keepalive_s, uint32_t timeout_ms, alp_status_t want)
{
	struct broker b;

	if (broker_start(&b, mode) != 0) return;
	alp_mqtt_config_t cfg = {
		.broker_uri    = b.uri,
		.client_id     = "alp-test",
		.keepalive_s   = keepalive_s,
		.clean_session = true,
	};
	alp_mqtt_t     *m = alp_mqtt_open(&cfg);
	struct timespec start;

	ALP_ASSERT_TRUE(m != NULL);
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	ALP_ASSERT_EQ_INT(alp_mqtt_connect(m, timeout_ms), want);

	const long took = elapsed_ms(&start);

	if (want == ALP_ERR_TIMEOUT && timeout_ms < keepalive_s * 1000u) {
		/* 2 ms for the rounding of both clock readings. */
		ALP_ASSERT_TRUE(took + 2 >= (long)timeout_ms);
	}
	ALP_ASSERT_TRUE(took < (long)timeout_ms + 2000);
	alp_mqtt_close(m);
	broker_stop(&b);
}

static void test_connect_waits_for_the_whole_connack(void)
{
	check_connect(CONNACK_IN_TWO_PARTS, 30, 5000, ALP_OK);
}

static void test_connect_times_out_without_a_connack(void)
{
	check_connect(CONNACK_NEVER, 30, 300, ALP_ERR_TIMEOUT);
	/* libmosquitto itself gives up after the keepalive time. */
	check_connect(CONNACK_NEVER, 5, 8000, ALP_ERR_TIMEOUT);
}

static void test_connect_reports_a_refusal(void)
{
	check_connect(CONNACK_REFUSE, 30, 5000, ALP_ERR_NOT_READY);
}

struct size_capture {
	alp_mqtt_t *client;
	int         count;
	size_t      len[2];
	size_t      full[2];
};

static void on_msg_size(const char *topic, const uint8_t *payload, size_t len, void *user)
{
	struct size_capture *cap = (struct size_capture *)user;

	(void)topic;
	(void)payload;
	if (cap->count < 2) {
		cap->len[cap->count]  = len;
		cap->full[cap->count] = alp_mqtt_message_size(cap->client);
	}
	cap->count++;
}

static void test_message_size_matches_delivered_length(void)
{
	struct broker b;

	if (broker_start(&b, CONNACK_ACCEPT) != 0) return;
	alp_mqtt_config_t cfg = {
		.broker_uri    = b.uri,
		.client_id     = "alp-test",
		.keepalive_s   = 30,
		.clean_session = true,
	};
	struct size_capture cap = { .client = alp_mqtt_open(&cfg) };

	ALP_ASSERT_TRUE(cap.client != NULL);
	ALP_ASSERT_EQ_INT(alp_mqtt_connect(cap.client, 3000), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_mqtt_subscribe(cap.client, "t", ALP_MQTT_QOS_0, on_msg_size, &cap),
	                  ALP_OK);
	for (int i = 0; i < 20 && cap.count < 2; ++i) {
		(void)alp_mqtt_loop(cap.client, 500);
	}

	/* The Linux backend delivers both messages whole, and the full size
	 * says so: len == full means "complete" on every backend. */
	ALP_ASSERT_EQ_INT(cap.count, 2);
	ALP_ASSERT_EQ_INT(cap.len[0], EXACT_LEN);
	ALP_ASSERT_EQ_INT(cap.full[0], EXACT_LEN);
	ALP_ASSERT_EQ_INT(cap.len[1], ONE_OVER_LEN);
	ALP_ASSERT_EQ_INT(cap.full[1], ONE_OVER_LEN);
	ALP_ASSERT_EQ_INT(alp_mqtt_message_size(cap.client), 0);

	alp_mqtt_close(cap.client);
	broker_stop(&b);
}

int main(void)
{
	test_null_cfg_returns_null_and_stamps_invalid();
	test_null_broker_uri_returns_null_and_stamps_invalid();
	test_mqtts_uri_with_default_tls_opens();
	test_mqtts_uri_default_port_8883();
	test_mqtts_uri_with_explicit_ca_bundle_opens();
	test_mqtts_uri_with_missing_ca_file_fails();
	test_mqtts_uri_insecure_flag_accepted();
	test_unknown_scheme_returns_invalid();
	test_empty_host_returns_invalid();
	test_bad_port_returns_invalid();
	test_valid_uri_opens_successfully();
	test_publish_on_null_returns_not_ready();
	test_subscribe_on_null_returns_not_ready();
	test_loop_on_null_returns_not_ready();
	test_close_null_is_safe();
	test_message_size_on_null_returns_zero();
	test_connect_waits_for_the_whole_connack();
	test_connect_times_out_without_a_connack();
	test_connect_reports_a_refusal();
	test_message_size_matches_delivered_length();

	ALP_TEST_SUMMARY();
}

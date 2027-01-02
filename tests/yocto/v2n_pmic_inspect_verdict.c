/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * v2n-pmic-inspect's verdict and exit code (#1160).  Compiles the example's
 * real main.c and the three real PMIC drivers against a fake I2C bus: a
 * read that fails on a chip that answered must fail the run, while a
 * kernel-owned chip and an absent optional one must not.
 */

#define main pmic_inspect_main
#include "../../examples/v2n/v2n-pmic-inspect/src/main.c"
#undef main

#include <assert.h>

#define NO_ADDR 0xFFu

static uint8_t regs[128][256];
static uint8_t fail_addr, fail_reg, busy_addr;
static int     fail_skip; /* good reads of fail_reg before it starts failing */
static int     reg_writes;

static bool on_bus(uint8_t addr)
{
	return addr == 0x25u || addr == 0x26u || addr == 0x1Eu || addr == 0x44u || addr == 0x48u ||
	       addr == 0x4Fu; /* 0x4D: assembly option, not fitted */
}

alp_i2c_t *alp_i2c_open(const alp_i2c_config_t *cfg)
{
	(void)cfg;
	return (alp_i2c_t *)regs;
}

void alp_i2c_close(alp_i2c_t *bus)
{
	(void)bus;
}

alp_status_t alp_i2c_write(alp_i2c_t *bus, uint8_t addr, const uint8_t *data, size_t len)
{
	(void)bus;
	(void)data;
	if (addr == busy_addr) return ALP_ERR_BUSY;
	if (len > 0u) reg_writes++;
	return ALP_OK;
}

alp_status_t alp_i2c_write_read(alp_i2c_t     *bus,
                                uint8_t        addr,
                                const uint8_t *wr,
                                size_t         wr_len,
                                uint8_t       *rd,
                                size_t         rd_len)
{
	(void)bus;
	assert(wr_len == 1u);
	if (!on_bus(addr)) return ALP_ERR_IO;
	if (addr == fail_addr && wr[0] == fail_reg) {
		if (fail_skip == 0) return ALP_ERR_IO;
		fail_skip--;
	}
	for (size_t i = 0; i < rd_len; i++)
		rd[i] = regs[addr][(uint8_t)(wr[0] + i)];
	return ALP_OK;
}

/* Referenced by --deepx-rail-sequence and the drivers, never reached here. */
alp_gpio_t *alp_gpio_open(uint32_t pin)
{
	(void)pin;
	return NULL;
}
void alp_gpio_close(alp_gpio_t *pin)
{
	(void)pin;
}
alp_status_t alp_gpio_configure(alp_gpio_t *pin, alp_gpio_dir_t dir, alp_gpio_pull_t pull)
{
	(void)pin;
	(void)dir;
	(void)pull;
	return ALP_ERR_NOSUPPORT;
}
alp_status_t alp_gpio_write(alp_gpio_t *pin, bool level)
{
	(void)pin;
	(void)level;
	return ALP_ERR_NOSUPPORT;
}
alp_status_t alp_gpio_read(alp_gpio_t *pin, bool *level)
{
	(void)pin;
	(void)level;
	return ALP_ERR_NOSUPPORT;
}
void alp_delay_us(uint32_t us)
{
	(void)us;
}
void alp_delay_ms(uint32_t ms)
{
	(void)ms;
}
const char *alp_status_name(alp_status_t s)
{
	(void)s;
	return "status";
}

static char out[16384];

/* Run the example with stdout captured into out[]. */
static int run(int argc, char **argv)
{
	FILE *f = tmpfile();
	assert(f != NULL);
	fflush(stdout);
	int saved = dup(STDOUT_FILENO);
	assert(saved >= 0 && dup2(fileno(f), STDOUT_FILENO) >= 0);

	memset(&g, 0, sizeof(g));
	int rc = pmic_inspect_main(argc, argv);

	fflush(stdout);
	assert(dup2(saved, STDOUT_FILENO) >= 0);
	close(saved);
	rewind(f);
	size_t n = fread(out, 1u, sizeof(out) - 1u, f);
	out[n]   = '\0';
	fclose(f);
	return rc;
}

static void healthy(void)
{
	memset(regs, 0, sizeof(regs)); /* every ACT88760 / DA9292 rail off */
	regs[0x25][0x10] = V2N_POWER_ACT8760_GPIO4_EXPECTED_MODE;
	regs[0x1E][0x19] = V2N_POWER_DA9292_DEV_ID;
	regs[0x1E][0x1A] = V2N_POWER_DA9292_REV_ID;
	regs[0x1E][0x1B] = V2N_POWER_DA9292_CFG_REV;
	for (unsigned r = 0x0Au; r <= 0x0Du; r++)
		regs[0x1E][r] = 0x50u; /* any decodable setpoint */
	regs[0x44][0x01] = 0x82u;  /* 1.05 V */
	regs[0x48][0x01] = 0x5Au;  /* 0.85 V */
	regs[0x4F][0x01] = 0x14u;  /* 0.50 V */
	regs[0x44][0x03] = regs[0x48][0x03] = regs[0x4F][0x03] = 0x6Fu;

	fail_addr = busy_addr = NO_ADDR;
	fail_skip             = 0;
	reg_writes            = 0;
}

int main(void)
{
	char *read_only[] = { "v2n-pmic-inspect", "--family", "v2n-m1", NULL };

	healthy();
	assert(run(3, read_only) == EXIT_OK);
	assert(strstr(out, "VERDICT: matches metadata") != NULL);
	assert(strstr(out, "DEV_ID 0xEA") != NULL);
	assert(strstr(out, "tps628640 0x44:   present") != NULL);
	assert(strstr(out, "tps628640 0x4D:   absent") != NULL);
	assert(strstr(out, "READ ERROR") == NULL && strstr(out, " ERR ") == NULL);

	healthy();
	busy_addr = 0x48u; /* a kernel driver owns it */
	assert(run(3, read_only) == EXIT_OK);
	assert(strstr(out, "tps628640 0x48:   kernel-owned") != NULL);

	static const struct {
		uint8_t     addr, reg;
		int         skip;
		const char *line;
	} cases[] = {
		{ 0x25u, 0x10u, 0, "READ ERROR: GPIO4: MODE4" },
		{ 0x25u, 0x42u, 0, "READ ERROR: buck1: rail state" },
		{ 0x25u, 0x2Cu, 0, "READ ERROR: buck1: voltage (BAND_SEL)" },
		{ 0x1Eu, 0x1Bu, 0, "READ ERROR: da9292: identity" },
		{ 0x1Eu, 0x02u, 0, "READ ERROR: da9292: events" },
		{ 0x44u, 0x03u, 0, ": probe" },
		{ 0x48u, 0x01u, 1, ": voltage" },
		{ 0x4Fu, 0x03u, 1, ": CONTROL" },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		healthy();
		fail_addr = cases[i].addr;
		fail_reg  = cases[i].reg;
		fail_skip = cases[i].skip;
		int rc    = run(3, read_only);

		if (rc != EXIT_MISMATCH || strstr(out, cases[i].line) == NULL ||
		    strstr(out, "VERDICT: read errors, not verified") == NULL ||
		    strstr(out, "MISMATCH") != NULL) {
			fprintf(stderr, "case %zu (%s): rc=%d\n%s\n", i, cases[i].line, rc, out);
			return 1;
		}
	}

	/* A read error blocks every write. */
	char *write[] = {
		"v2n-pmic-inspect", "--family", "v2n-m1", "--write", "--enable", "buck1", NULL
	};

	healthy();
	fail_addr = 0x1Eu;
	fail_reg  = 0x1Bu;
	assert(run(6, write) == EXIT_MISMATCH);
	assert(reg_writes == 0);

	puts("v2n_pmic_inspect_verdict: PASS");
	return 0;
}

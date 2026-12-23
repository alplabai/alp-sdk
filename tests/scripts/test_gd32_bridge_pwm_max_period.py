# SPDX-License-Identifier: Apache-2.0
"""The Linux GD32 bridge PWM provider at its longest period (#3269).

Compiles gd32_bridge_pwm_apply() exactly as the kernel patch adds it, against a
model of the firmware's range check (gd32-bridge-firmware hal/gd32/pwm_set.c,
pwm_counter_values(), edge-aligned): the auto-reload and the compare value are
both 16-bit, the period is `reload + 1` ticks of 1 us, and a compare value of
65536 is refused.
"""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
PATCH = (ROOT / "meta-alp-sdk/recipes-kernel/linux/linux-renesas"
         / "0027-pwm-gd32-bridge-provider-over-cmd-pwm-set-get.patch")

SHIM = r"""
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#define EPROBE_DEFER 517
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#define BIT(n) (1u << (n))
#define GENMASK(h, l) (((~0u) >> (31 - (h))) & ~(BIT(l) - 1u))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define dev_dbg(...) do { } while (0)
struct mutex { int x; };
static void mutex_lock(struct mutex *m) { (void)m; }
static void mutex_unlock(struct mutex *m) { (void)m; }
enum { PWM_POLARITY_NORMAL };
struct pwm_chip { void *dev; };
struct pwm_device { unsigned int hwpwm; };
struct pwm_state { u64 period, duty_cycle; int polarity; bool enabled; };
struct gd32_bridge_gpio {
	struct pwm_chip pwm;
	struct mutex pwm_lock;
	u32 pwm_on;
	u32 pwm_period[2];
};
static int gd32_bridge_cam_ldo_status(struct gd32_bridge_gpio *g) { (void)g; return 0; }
static int gd32_bridge_resolve_late(struct gd32_bridge_gpio *g,
				    int (*f)(struct gd32_bridge_gpio *)) { return f(g); }
static int gd32_bridge_defer_or_again(int r) { return r; }
static void put_unaligned_le32(u32 v, u8 *p)
{
	for (int i = 0; i < 4; i++)
		p[i] = (u8)(v >> (8 * i));
}
static u32 le32(const u8 *p)
{
	return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static u32 fw_arr, fw_compare;
static int gd32_bridge_xfer(struct gd32_bridge_gpio *g, u8 cmd, const u8 *req, int len,
			    u8 *rsp, int rlen)
{
	u32 period = le32(&req[2]) / 1000, duty = le32(&req[6]) / 1000;

	(void)g; (void)cmd; (void)len; (void)rsp; (void)rlen;
	if (!period || period > 65536 || duty > 65535)
		return -ERANGE;
	fw_arr = period - 1;
	fw_compare = duty;
	return 0;
}
"""

MAIN = r"""
int main(void)
{
	static const u64 periods[] = { 1000000, 65535000, 65535999, 65536000, 100000000 };
	struct gd32_bridge_gpio g = { 0 };
	struct pwm_device p0 = { 0 }, p1 = { 1 };

	for (unsigned int i = 0; i < sizeof(periods) / sizeof(periods[0]); i++) {
		for (u64 pct = 0; pct <= 100; pct += 50) {
			struct pwm_state s = { periods[i], 0, PWM_POLARITY_NORMAL, true };
			struct pwm_state sib;
			int r, r1;

			s.duty_cycle = s.period * pct / 100;
			sib = s;
			sib.duty_cycle = s.period / 4;
			g.pwm_on = 0;
			r1 = gd32_bridge_pwm_apply(&g.pwm, &p1, &sib);
			r = gd32_bridge_pwm_apply(&g.pwm, &p0, &s);
			printf("%llu %llu %d %d %u %u\n", (unsigned long long)s.period,
			       (unsigned long long)pct, r1, r, fw_arr + 1, fw_compare);
		}
	}
	return 0;
}
"""


def _provider_source() -> str:
    """The lines the patch adds, from the opcode defines to the end of apply()."""
    added = "\n".join(line[1:] for line in PATCH.read_text(encoding="utf-8").splitlines()
                      if line.startswith("+") and not line.startswith("+++"))
    start = added.index("#define GD32_CMD_PWM_SET")
    apply_at = added.index("static int gd32_bridge_pwm_apply(")
    return added[start:added.index("\n}\n", apply_at) + 3]


@pytest.mark.skipif(shutil.which("gcc") is None, reason="needs host gcc")
def test_every_duty_works_at_the_longest_period(tmp_path):
    src = tmp_path / "t.c"
    exe = tmp_path / "t.exe"
    src.write_text(SHIM + _provider_source() + MAIN, encoding="utf-8")
    subprocess.run(["gcc", "-std=gnu11", "-Wall", str(src), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8",
                         timeout=60, check=True).stdout

    rows = [tuple(map(int, line.split())) for line in out.splitlines()]
    assert len(rows) == 15
    for period_ns, pct, sibling_rc, rc, ticks, compare in rows:
        row = f"period {period_ns} ns, duty {pct} %"
        # The sibling runs first: the two channels share one timer period, so a
        # period that depended on the duty would fail with -EBUSY.
        assert (sibling_rc, rc) == (0, 0), f"{row}: apply returned {sibling_rc}, {rc}"
        # Never longer than asked, and at most one 1 us tick below the 65536 us
        # the timer can count.
        want = min(period_ns // 1000, 65536)
        assert want - 1 <= ticks <= want, f"{row}: {ticks} us"
        if pct == 0:
            assert compare == 0, row
        elif pct == 100:
            assert compare >= ticks, f"{row}: the output is not constantly high"
        else:
            assert compare == min(period_ns // 2000, ticks), row

/*
 * Boot-time switched-rail self-test (v3.1+, needs the rail-sense inputs).
 *
 * hw_domain_request() already verifies that a rail comes UP before it lets
 * anything drive into the domain, and alerts if it does not.  What it cannot
 * check on its own is the opposite fault — a load switch that stays on, or a
 * sense line stuck at the "rail present" level — because that only shows up
 * after the enable is dropped.  This runs each fitted domain through one
 * on/off cycle at boot and reports what the request path would not.
 *
 * Timing note: none of these rails is actively discharged, so the fall time
 * is set by the load.  PP3V3_CAN carries 10.2 uF and drains mainly through
 * the parked CAN_CS/CAN_INT pulldowns in series with their 10K pull-ups once
 * the MCP2518FD and MAX33041 drop out of regulation (~130 ms); PP12V_K is
 * ~100 nF against the 280K sense divider plus the TJA1027T's sleep current
 * (tens of ms).  The off-check therefore polls with a generous timeout
 * instead of sampling once after a fixed settle — a fixed 20 ms sample
 * reports a healthy board as "stuck".
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "app.h"
#include "hw_common.h"
#include "hw_domain.h"
#include "io_exp.h"
#include "pins.h"

LOG_MODULE_REGISTER(hw_selftest, CONFIG_APP_LOG_LEVEL);

#if IS_ENABLED(CONFIG_APP_BOARD_HAS_RAIL_SENSE)

#define RAIL_OFF_TIMEOUT_MS 500
#define RAIL_POLL_MS        5

/* Rail-status polarity: the 3.3V senses are plain dividers off their rail
 * (high = up); the 12V sense is inverted by a 2N7002 with a pull-up to the
 * always-on rail (low = up).  rail_level() takes the logical "rail should be
 * up" state and applies the inversion. */
static int rail_level(int up)
{
	return IS_ENABLED(CONFIG_APP_BOARD_RAIL_ST_12V_ACTIVE_LOW) ? !up : up;
}

/* Poll one sense line until it reads `expect`.  Returns 0 on success. */
static int wait_rail(int pin, int expect, const char *label)
{
	if (!hw_rail_sense_present(pin)) {
		return 0;
	}
	for (int waited = 0;; waited += RAIL_POLL_MS) {
		int val = hw_rail_sense_get(pin);
		if (val < 0 && io_exp_sense_is(pin)) {
			return 0;	/* not a stuck rail: io_exp has said */
		}
		if (val < 0) {
			LOG_ERR("%s: gpio read error %d", label, val);
			return -EIO;
		}
		if (val == expect) {
			LOG_INF("%s: OK", label);
			return 0;
		}
		if (waited >= RAIL_OFF_TIMEOUT_MS) {
			LOG_ERR("%s: expected %d, still %d after %d ms",
				label, expect, val, waited);
			return -EFAULT;
		}
		k_msleep(RAIL_POLL_MS);
	}
}

/* A sense line read once it has had up to timeout_ms to reach `expect`;
 * quiet, unlike wait_rail().  False on a read error too. */
static bool rail_reads(int pin, int expect, int timeout_ms)
{
	for (int waited = 0;; waited += RAIL_POLL_MS) {
		if (hw_rail_sense_get(pin) == expect) {
			return true;
		}
		if (waited >= timeout_ms) {
			return false;
		}
		k_msleep(RAIL_POLL_MS);
	}
}

/* One request/release cycle of a domain with the senses read in between, for
 * installation mode's report.  Returns false if the domain did not come up or
 * a sense line disagreed.  A domain somebody else already holds is left as it
 * was, so its fall is not waited for. */
static bool domain_cycle(enum hw_domain d, int pin_a, int up_a, int pin_b, int up_b)
{
	bool held = hw_domain_is_on(d);
	bool ok = true;

	if (hw_domain_request(d, HW_DOMAIN_USER_TEST)) {
		return false;
	}
	if (pin_a >= 0 && !rail_reads(pin_a, up_a, RAIL_OFF_TIMEOUT_MS)) {
		ok = false;
	}
	if (pin_b >= 0 && !rail_reads(pin_b, up_b, RAIL_OFF_TIMEOUT_MS)) {
		ok = false;
	}
	hw_domain_release(d, HW_DOMAIN_USER_TEST);
	if (!held) {
		if (pin_a >= 0 && !rail_reads(pin_a, !up_a, RAIL_OFF_TIMEOUT_MS)) {
			ok = false;
		}
		if (pin_b >= 0 && !rail_reads(pin_b, !up_b, RAIL_OFF_TIMEOUT_MS)) {
			ok = false;
		}
	}
	return ok;
}

void hw_rail_check_all(signed char out[HW_RAIL_COUNT])
{
	for (int i = 0; i < HW_RAIL_COUNT; i++) {
		out[i] = -1;
	}
	if (hw_rail_sense_present(PIN_GPS_RAIL_ST)) {
		out[HW_RAIL_GPS3V3] = hw_domain_is_on(HW_DOMAIN_AUX) &&
				      !hw_domain_faulted(HW_DOMAIN_AUX) &&
				      rail_reads(PIN_GPS_RAIL_ST, 1, 50);
	}
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_CAN) &&
	    hw_rail_sense_present(PIN_CAN_RAIL_ST)) {
		out[HW_RAIL_CAN3V3] = domain_cycle(hw_can_domain(), PIN_CAN_RAIL_ST, 1,
						   -1, 0);
	}
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_KLINE) &&
	    (hw_rail_sense_present(PIN_K3V3_RAIL_ST) ||
	     hw_rail_sense_present(PIN_K12V_RAIL_ST))) {
		bool ok = domain_cycle(HW_DOMAIN_K, PIN_K3V3_RAIL_ST, 1,
				       PIN_K12V_RAIL_ST, rail_level(1));

		/* One enable gates both rails; the cycle cannot say which of the
		 * two disagreed, so a failure is reported against both. */
		if (PIN_K3V3_RAIL_ST >= 0) {
			out[HW_RAIL_K3V3] = ok;
		}
		if (PIN_K12V_RAIL_ST >= 0) {
			out[HW_RAIL_K12V] = ok;
		}
	}
}

int hw_selftest(void)
{
	int fails = 0;

	LOG_INF("=== power rail self-test ===");

	/* The GPS/AUX domain is already up (hw_aux_power_on at boot) and is
	 * held there for the whole session, so only its present state can be
	 * checked — powering it down here would drop the bias tee.  A failure
	 * to come up was already logged and alerted by hw_domain_request(),
	 * which leaves GPS_ENABLE asserted regardless (no signal pins live on
	 * this rail), so don't spend a second slot in the alert queue on it.
	 * (On v4.0 the receiver's UART pins do live on it, and a rail that
	 * does not come up is parked instead: the domain reads off.) */
	if (!hw_domain_is_on(HW_DOMAIN_AUX)) {
		LOG_ERR(GPS_RAIL_NAME ": domain off");
		fails++;
	} else if (hw_domain_faulted(HW_DOMAIN_AUX)) {
		LOG_ERR(GPS_RAIL_NAME ": rail fault at boot (enable left high)");
		fails++;
	} else if (wait_rail(PIN_GPS_RAIL_ST, 1, GPS_RAIL_NAME)) {
		alert_enqueue("SELFTEST:GPS rail fail", 1);
		fails++;
	}

	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_CAN)) {
		/* CAN: PP3V3_CAN only. */
		if (hw_domain_request(HW_DOMAIN_CAN, HW_DOMAIN_USER_MAIN)) {
			fails++;   /* logged and alerted by hw_domain */
		} else {
			hw_domain_release(HW_DOMAIN_CAN, HW_DOMAIN_USER_MAIN);
			if (wait_rail(PIN_CAN_RAIL_ST, 0, "PP3V3_CAN off")) {
				alert_enqueue("SELFTEST:CAN 3V3 stuck", 1);
				fails++;
			}
		}
	}
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_KLINE)) {
		/* K-line: PP3V3_K and PP12V_K share K_EN — hw_domain_request
		 * only reports success when both sense lines confirm. */
		if (hw_domain_request(HW_DOMAIN_K, HW_DOMAIN_USER_MAIN)) {
			fails++;
		} else {
			hw_domain_release(HW_DOMAIN_K, HW_DOMAIN_USER_MAIN);
			if (wait_rail(PIN_K3V3_RAIL_ST, 0, "PP3V3_K off")) {
				alert_enqueue("SELFTEST:K 3V3 stuck", 1);
				fails++;
			}
			if (wait_rail(PIN_K12V_RAIL_ST, rail_level(0),
				      "PP12V_K off")) {
				alert_enqueue("SELFTEST:K 12V stuck", 1);
				fails++;
			}
		}
	}

	/* v5.0p2: the receiver's backup supply, checked as it was switched on.
	 * Not cycled here: the receiver would lose what it keeps. */
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_IO_EXPANDER) &&
	    hw_gnss_backup_faulted()) {
		LOG_ERR("PP3V3_GNSS_BCKP: did not come up");
		fails++;
	}

	if (fails) {
		LOG_ERR("self-test: %d rail failure(s)", fails);
	} else if (IS_ENABLED(CONFIG_APP_BOARD_HAS_IO_EXPANDER) && !io_exp_ok()) {
		LOG_WRN("self-test: rails not checked (no GPIO expander)");
	} else {
		LOG_INF("self-test: all rails OK");
	}
	return fails ? -EFAULT : 0;
}

#else

int hw_selftest(void)
{
	return 0;
}

void hw_rail_check_all(signed char out[HW_RAIL_COUNT])
{
	for (int i = 0; i < HW_RAIL_COUNT; i++) {
		out[i] = -1;
	}
}

#endif

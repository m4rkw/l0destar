/*
 * The last good GNSS position, kept in __noinit RAM so it survives every
 * software reset: sys_reboot (a FOTA install, the reboot command), the
 * watchdog and a fatal error.  A power loss or a pin reset wipes it, so the
 * store carries a magic and a checksum (lastpos_core.h) and anything else
 * reads as none.  No flash: the settings/NVS partition faults under TF-M.
 *
 * lastpos_settle() is called as the unit goes to sleep and as it goes into
 * ignition sleep, and every valid fix refreshes it too; a RAM write costs
 * nothing, so there is no rate limit.
 *
 * The stored position is never put in g_gnss: it is not a fix, and
 * have_position() and the dead reckoning keep meaning "a fix since boot".
 * collect_data() reads it through lastpos_get() for the records that have
 * nothing fresher.
 */

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "app.h"
#include "lastpos_core.h"

LOG_MODULE_REGISTER(lastpos, CONFIG_APP_LOG_LEVEL);

static __noinit struct lp_store s_store;
static bool s_have;

void lastpos_init(void)
{
	s_have = lp_store_ok(&s_store);
	if (!s_have) {
		/* Power-on garbage must not pass for a position later. */
		memset(&s_store, 0, sizeof(s_store));
	}
}

bool lastpos_get(struct gnss_fix *out)
{
	if (!s_have) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	lp_fmt(s_store.pos.lat_e6, out->lat_str, sizeof(out->lat_str));
	lp_fmt(s_store.pos.lon_e6, out->lon_str, sizeof(out->lon_str));
	out->altitude_m = s_store.pos.alt_dm / 10.0f;
	out->heading_deg = s_store.pos.hdg_d10 / 10.0f;
	return true;
}

void lastpos_settle(void)
{
	struct lp_pos now;

	if (!g_gnss.valid ||
	    !lp_from_text(g_gnss.lat_str, g_gnss.lon_str, g_gnss.altitude_m,
			  g_gnss.heading_deg, &now)) {
		return;
	}
	lp_store_put(&s_store, &now);
	s_have = true;
}

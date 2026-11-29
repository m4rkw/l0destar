/*
 * Settings the server can change at run time (the "tu=" token of a reply).
 * Each accessor returns the override if the server has set one, else the
 * value the firmware was built with (its Kconfig).  The overrides live in RAM
 * only: after a reboot the built values hold until the first reply.
 * Parsing and limits: tunables_core.h.
 */
#ifndef TUNABLES_H
#define TUNABLES_H

#include <stdbool.h>
#include <stddef.h>

/* Make the overrides equal to a reply's tu= value (up to the next ',' or the
 * end of the string); one log line per effective value that changed. */
void tun_apply(const char *list);

int  tun_tow_tilt_deg(void);
int  tun_parked_impact_mg(void);
int  tun_impact_immediate_mg(void);
int  tun_accel_alert_priority(void);
int  tun_accel_alert_backoff_s(void);
const char *tun_obd_alerts(void);
/* The OBD PIDs to capture, concatenated 2-digit hex ("0C05"); parsed by obd_pids.h. */
const char *tun_obd_pids(void);
int  tun_ignition_on_sleep_s(void);
int  tun_battery_warning_mv(void);
int  tun_battery_poweroff_mv(void);
bool tun_drive_stream(void);
int  tun_drive_stream_interval_s(void);
/* Longest gap between accel/gyro readings in streamed records (0 = every record). */
int  tun_drive_stream_accel_ms(void);
/* Accel/gyro in the drive stream at all. */
bool tun_drive_stream_accel(void);
/* With it off, still capture an impact (the record and alert carry ax..gz). */
bool tun_drive_stream_impact(void);
int  tun_databuf_drain_s(void);
int  tun_network_search_s(void);
int  tun_resp_poll_s(void);
bool tun_led_accel_wake(void);
/* Weak-signal send hold (weak_hold.h): hold at or below this RSRP in dBm
 * (-140..-100; 0 or above -100 = the hold is off), or at or below this SNR in
 * dB, for at most this many seconds. */
int  tun_weak_hold_rsrp_dbm(void);
int  tun_weak_hold_snr_db(void);
int  tun_weak_hold_max_s(void);
/* Intelligent power saving (smart_power.h): on at all, the RSRP and battery
 * thresholds, the battery drop that sends, and the longest between parked
 * reports. */
bool tun_smart_power(void);
int  tun_smart_power_rsrp_dbm(void);
int  tun_smart_power_battery_mv(void);
int  tun_smart_power_battery_drop_mv(void);
int  tun_smart_power_max_defer_s(void);
/* Log lines held at or below this RSRP in dBm (log_hold.h; -140..-90, 0 or
 * above -90 = nothing is held). */
int  tun_log_hold_rsrp_dbm(void);

/* v5.0p2's low-side outputs (xe1, xe2) have no accessor: tun_apply() drives
 * them itself (extio.h). */

/* The built values as "tb=" text (tunables_core.h); returns the length or -1. */
int tun_built_string(char *out, size_t cap);

#endif

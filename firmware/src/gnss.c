/*
 * GNSS using the nRF9151's built-in receiver via nrf_modem_gnss.  Replaces
 * the BG96-driven NMEA parsing from gps.ino — fixes are delivered as parsed
 * PVT structs, no NMEA assembly required.
 *
 * Operating mode: continuous fix at 1 Hz once started.  collect() blocks
 * until a fix arrives or the timeout expires.
 */

#include <string.h>
#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <nrf_modem_gnss.h>

#include "app.h"
#include "modem_call_mark.h"

LOG_MODULE_REGISTER(gnss, CONFIG_APP_LOG_LEVEL);

struct gnss_fix g_gnss;

static K_SEM_DEFINE(s_fix_sem, 0, 1);
static struct nrf_modem_gnss_pvt_data_frame s_pvt;
/* Uptime the receiver delivered s_pvt at: the fix's epoch for anything that
 * has to line it up with something else measured on the uptime clock (the
 * dead reckoning). */
static int64_t s_pvt_ms;
static struct nrf_modem_gnss_agnss_data_frame s_agnss_req;
static bool s_have_fix;
static bool s_agnss_needed;
static int  s_tracked_sv;
static int  s_best_cn0;             /* strongest of them, tenths of dBHz as the modem gives it */
static bool s_blocked;
/* Fix waits in a row that timed out with the network holding the radio and
 * left the receiver running instead of restarting it (GNSS_KEEP_MAX). */
static int  s_kept_running;

/* Consecutive epochs without a fix that the receiver flagged as short of
 * radio time (NRF_MODEM_GNSS_PVT_FLAG_NOT_ENOUGH_WINDOW_TIME).  Counted in
 * the event handler, which runs in interrupt context and so cannot make the
 * priority request itself; gnss_collect() acts on it from the thread. */
static atomic_t s_starved_epochs;

/* For the gap diagnosis in data.c: time the receiver has spent blocked by
 * LTE, epochs it has flagged as short of radio time, and how long the last
 * gnss_collect() waited.  The first two are updated from the event handler,
 * hence atomics, and are 32-bit milliseconds and counts that the reader
 * takes differences of, which survive the wrap. */
static atomic_t s_blocked_since;        /* uptime ms | 1 while blocked, else 0 */
static atomic_t s_blocked_total;
static atomic_t s_starved_total;
static int32_t  s_last_wait_ms;

static void blocked_end(void)
{
    atomic_val_t since = atomic_set(&s_blocked_since, 0);

    if (since) {
        atomic_add(&s_blocked_total,
                   (atomic_val_t)((uint32_t)k_uptime_get() - (uint32_t)since));
    }
}

uint32_t gnss_blocked_ms(void)
{
    uint32_t since = (uint32_t)atomic_get(&s_blocked_since);
    uint32_t total = (uint32_t)atomic_get(&s_blocked_total);

    return since ? total + ((uint32_t)k_uptime_get() - since) : total;
}

uint32_t gnss_starved_epochs(void)
{
    return (uint32_t)atomic_get(&s_starved_total);
}

int32_t gnss_last_wait_ms(void)
{
    return s_last_wait_ms;
}

/* The SiP's own GNSS has no module to identify. */
const char *gnss_module_version(void)
{
    return "";
}

const char *gnss_hw_part(void)
{
    return "int";
}

static void pvt_to_fix(const struct nrf_modem_gnss_pvt_data_frame *pvt,
                       struct gnss_fix *out)
{
    out->valid         = true;
    out->fix_uptime_ms = k_uptime_get();
    out->epoch_ms      = out->fix_uptime_ms;
    snprintf(out->lat_str, sizeof(out->lat_str), "%.6f", pvt->latitude);
    snprintf(out->lon_str, sizeof(out->lon_str), "%.6f", pvt->longitude);
    out->speed_kmh   = pvt->speed * 3.6f;
    out->altitude_m  = pvt->altitude;
    out->heading_deg = pvt->heading;
    out->hdop_x10    = (long)(pvt->hdop * 10.0f);
    long sats = 0;
    for (int i = 0; i < NRF_MODEM_GNSS_MAX_SATELLITES; i++) {
        if (pvt->sv[i].sv != 0 &&
            (pvt->sv[i].flags & NRF_MODEM_GNSS_SV_FLAG_USED_IN_FIX))
            sats++;
    }
    out->sats = sats;
    snprintf(out->time_iso, sizeof(out->time_iso),
             "%02u/%02u/%02u,%02u:%02u:%02u.%06u+00",
             pvt->datetime.day, pvt->datetime.month,
             (unsigned)(pvt->datetime.year % 100),
             pvt->datetime.hour, pvt->datetime.minute,
             pvt->datetime.seconds,
             (unsigned)pvt->datetime.ms * 1000U);
}

static void on_gnss_event(int event)
{
    switch (event) {
    case NRF_MODEM_GNSS_EVT_PVT: {
        struct nrf_modem_gnss_pvt_data_frame pvt;
        if (MCM_GNSS(MCM_GNSS_READ, nrf_modem_gnss_read(&pvt, sizeof(pvt),
                                NRF_MODEM_GNSS_DATA_PVT)) != 0) {
            return;
        }

        int tracked = 0, in_fix = 0;
        int16_t best_cn0 = 0;
        for (int i = 0; i < NRF_MODEM_GNSS_MAX_SATELLITES; i++) {
            if (pvt.sv[i].sv == 0) continue;
            tracked++;
            if (pvt.sv[i].cn0 > best_cn0) best_cn0 = pvt.sv[i].cn0;
            if (pvt.sv[i].flags & NRF_MODEM_GNSS_SV_FLAG_USED_IN_FIX)
                in_fix++;
        }
        s_tracked_sv = tracked;
        s_best_cn0 = best_cn0;

        if ((pvt.flags & NRF_MODEM_GNSS_PVT_FLAG_FIX_VALID) && in_fix > 0) {
            s_pvt = pvt;
            s_pvt_ms = k_uptime_get();
            s_have_fix = true;
            atomic_set(&s_starved_epochs, 0);
            pvt_to_fix(&pvt, &g_gnss);
            k_sem_give(&s_fix_sem);
        } else {
            if (pvt.flags & NRF_MODEM_GNSS_PVT_FLAG_NOT_ENOUGH_WINDOW_TIME) {
                atomic_inc(&s_starved_epochs);
                atomic_inc(&s_starved_total);
            } else {
                atomic_set(&s_starved_epochs, 0);
            }
            if (!s_have_fix && !s_blocked) {
                LOG_INF("searching: %d SVs tracked, best cn0=%d.%d",
                        tracked, best_cn0 / 10, best_cn0 % 10);
            }
        }
        break;
    }
    case NRF_MODEM_GNSS_EVT_BLOCKED:
        /* Routine: the radio is LTE's for the length of every send. */
        LOG_INF("GNSS blocked by LTE");
        s_blocked = true;
        (void)atomic_cas(&s_blocked_since, 0,
                         (atomic_val_t)((uint32_t)k_uptime_get() | 1U));
        break;
    case NRF_MODEM_GNSS_EVT_UNBLOCKED:
        LOG_INF("GNSS unblocked");
        s_blocked = false;
        blocked_end();
        break;
    case NRF_MODEM_GNSS_EVT_AGNSS_REQ:
        if (MCM_GNSS(MCM_GNSS_READ, nrf_modem_gnss_read(&s_agnss_req, sizeof(s_agnss_req),
                                NRF_MODEM_GNSS_DATA_AGNSS_REQ)) == 0) {
            s_agnss_needed = true;
            LOG_INF("A-GNSS data requested (flags=0x%02x)",
                    s_agnss_req.data_flags);
        }
        break;
    case NRF_MODEM_GNSS_EVT_SLEEP_AFTER_TIMEOUT:
        LOG_WRN("GNSS sleep after timeout");
        break;
    default:
        break;
    }
}

int gnss_init(void)
{
    int err = MCM_GNSS(MCM_GNSS_CFG, nrf_modem_gnss_event_handler_set(on_gnss_event));
    if (err) {
        LOG_ERR("event_handler_set: %d", err);
        return err;
    }
    MCM_GNSS(MCM_GNSS_CFG, nrf_modem_gnss_fix_interval_set(1));
    MCM_GNSS(MCM_GNSS_CFG, nrf_modem_gnss_fix_retry_set(0));
    LOG_INF("init ok");
    return 0;
}

int gnss_start(void)
{
    s_have_fix = false;
    s_blocked = false;
    s_kept_running = 0;
    blocked_end();
    atomic_set(&s_starved_epochs, 0);
    k_sem_reset(&s_fix_sem);
    int err = MCM_GNSS(MCM_GNSS_START, nrf_modem_gnss_start());
    if (err) LOG_ERR("start: %d", err);
    return err;
}

int gnss_stop(void)
{
    /* No UNBLOCKED comes for a receiver that is off. */
    blocked_end();
    return MCM_GNSS(MCM_GNSS_STOP, nrf_modem_gnss_stop());
}

int gnss_resume(void)
{
    s_kept_running = 0;
    blocked_end();
    atomic_set(&s_starved_epochs, 0);
    k_sem_reset(&s_fix_sem);
    int err = MCM_GNSS(MCM_GNSS_START, nrf_modem_gnss_start());
    if (err) LOG_ERR("resume: %d", err);
    return err;
}

bool gnss_fix_pending(void)
{
    return k_sem_count_get(&s_fix_sem) > 0;
}

void gnss_sky(int *tracked, int *best_cn0_dbhz)
{
    *tracked = s_tracked_sv;
    *best_cn0_dbhz = (s_best_cn0 + 5) / 10;
}

/* Optional callback run about once a second while gnss_collect() waits.
 * The GPS wait is most of a telemetry cycle and the thread is otherwise
 * asleep on a semaphore, so it is the one place a second subsystem can be
 * sampled at a useful rate without a thread of its own — and being called
 * from this thread, it needs no locking against the code that runs before
 * and after the wait.  Keep whatever runs here short. */
static void (*s_tick_cb)(void);

void gnss_set_tick(void (*cb)(void))
{
	s_tick_cb = cb;
}

int gnss_collect(int timeout_ms, struct gnss_fix *out)
{
    const int64_t entered_ms = k_uptime_get();
    const uint32_t rrc_at_entry = modem_rrc_connected_ms();
    bool cold = !s_have_fix;

    /* A caller's own wait (collect_fix_wait_ms) is kept as it is. */
    if (cold && timeout_ms >= GPS_FIX_TIMEOUT_MS && collect_fix_wait_ms <= 0) {
        timeout_ms = GPS_COLD_FIX_TIMEOUT_MS;
        LOG_INF("cold start: timeout extended to %ds", timeout_ms / 1000);
    }

    /* Fallback path: the receiver asked for something specific after the
     * boot-time fetch.  The request is only cleared once a fetch actually
     * succeeds — clearing it first meant one timeout cost the assistance for
     * the whole cold start.  A failure is retried from the wait below while
     * the receiver keeps searching: a single attempt still left the search
     * unassisted, because nothing asked again until the next cold collect.
     *
     * Not up front for a receiver that is only cold on paper.  A restart
     * after a warm timeout, or a start after a short stop, still holds the
     * ephemerides of a fix minutes old and fixes again on its own as soon
     * as it gets the radio.  The fetch is a TLS exchange that pauses the
     * receiver for its whole duration, and on the marginal link that
     * caused the timeout in the first place it ran 21 s into a connect
     * timeout on 2026-09-19 at 11:01 before the search had even begun.
     * Such a start searches first and asks from the wait if no fix comes
     * within the retry interval. */
    int agnss_left = 0;
    int64_t agnss_next_ms = 0;
    int64_t fix_age_ms = g_gnss.valid ? k_uptime_get() - g_gnss.fix_uptime_ms
                                      : INT64_MAX;

    if (cold && s_agnss_needed && fix_age_ms < AGNSS_FIX_FRESH_MS &&
        timeout_ms > AGNSS_RETRY_INTERVAL_MS) {
        agnss_left = AGNSS_RETRIES;
        agnss_next_ms = k_uptime_get() + AGNSS_RETRY_INTERVAL_MS;
        LOG_INF("A-GNSS wanted, last fix %llds ago — searching first",
                fix_age_ms / 1000);
    } else if (cold && s_agnss_needed) {
        if (agnss_fetch(&s_agnss_req) == 0) {
            s_agnss_needed = false;
        } else if (timeout_ms > AGNSS_RETRY_INTERVAL_MS) {
            agnss_left = AGNSS_RETRIES;
            agnss_next_ms = k_uptime_get() + AGNSS_RETRY_INTERVAL_MS;
            LOG_WRN("A-GNSS fetch failed — %d retries, %d s apart",
                    AGNSS_RETRIES, AGNSS_RETRY_INTERVAL_MS / 1000);
        } else {
            LOG_WRN("A-GNSS fetch failed — request kept for a retry");
        }
    }

    /* Priority mode is the fallback for PSM and eDRX being off (see
     * apply_link_settings()): idle-mode paging then leaves the receiver only
     * short windows, which can starve a search that has no ephemerides yet.
     * But it takes the radio from LTE's idle-mode work, and this used to hold
     * it for the whole of every cold start by re-arming it every 30 s — over
     * two minutes on 2026-09-13, during which the modem dropped off the
     * network.  So, as Nordic documents, it is only requested once the
     * receiver reports it is being starved, and the modem's own 40 s limit
     * ends each window.
     *
     * Cold searches only.  A warm wait that gets no fix while driving is
     * usually a cell change, and priority takes the radio from the very
     * idle-mode measurements the modem needs to finish one — Nordic's note
     * on the call is to time priority away from anticipated data transfer,
     * and a drive sends every few seconds.  Whether the 11:00 dropout on
     * 2026-09-19 was the receiver starved of windows or blocked outright by
     * an RRC connection is not in the log, because a warm wait recorded
     * neither: so a starved warm wait is logged instead, and the timeout
     * line says what the receiver saw. */
    int64_t prio_at_ms = 0;
    bool prio_logged = false;
    bool starve_logged = false;

    /* A deadline, not a countdown of the semaphore waits: the tick runs
     * the OBD poll for half a second between them, which stretched the
     * 60 s warm wait to 88 s on 2026-09-19 at 11:01. */
    const int64_t deadline = k_uptime_get() + timeout_ms;
    int64_t last_log_ms = k_uptime_get();
    int err = -EAGAIN;
    const int tick = 1000;

    /* The key turning ends the wait: whatever the caller wanted a fix for,
     * the ignition change is now the thing to report, and the caller only
     * looks at the line once this returns.  On 2026-10-10 a key-off in an
     * underground car park waited out a 300 s cold search, then a second
     * one for the ignition-off record itself.  A change has to hold before
     * it counts: the car's line drops out while the starter turns, and the
     * backup module's wake pulse holds it on for a moment with the key off. */
    const int ign_at_entry = ignition_read();
    int64_t ign_changed_ms = 0;

    for (;;) {
        int64_t left = deadline - k_uptime_get();

        if (left <= 0) {
            err = -EAGAIN;
            break;
        }
        err = k_sem_take(&s_fix_sem, K_MSEC((int)MIN(left, tick)));
        if (err == 0) {
            break;
        }
        watchdog_kick();

        if (s_tick_cb) {
            s_tick_cb();
        }

        int64_t now = k_uptime_get();
        int ign = ignition_read();

        if (ign == ign_at_entry) {
            ign_changed_ms = 0;
        } else if (ign_changed_ms == 0) {
            ign_changed_ms = now;
        }
        if (ign_changed_ms != 0 &&
            now - ign_changed_ms >= (ign == 0 ? BACKUP_PULSE_MAX_MS
                                              : IGN_CRANK_MAX_MS)) {
            LOG_INF("ignition %s — fix wait ended after %llds",
                    ign == 0 ? "on" : "off", (now - entered_ms) / 1000);
            err = -EINTR;
            break;
        }

        int starved = (int)atomic_get(&s_starved_epochs);

        if (!cold) {
            /* Diagnostics only, once per wait: a starved warm search is a
             * few seconds without a fix while driving, so this is a
             * handful of lines per long drive. */
            if (starved >= GNSS_PRIO_STARVED_EPOCHS && !starve_logged) {
                starve_logged = true;
                LOG_WRN("warm search starved for %d epochs (%d SVs%s)",
                        starved, s_tracked_sv,
                        s_blocked ? ", blocked" : "");
            }
            continue;
        }

        if (starved >= GNSS_PRIO_STARVED_EPOCHS &&
            (prio_at_ms == 0 || now - prio_at_ms >= GNSS_PRIO_WINDOW_MS)) {
            atomic_set(&s_starved_epochs, 0);
            if (MCM_GNSS(MCM_GNSS_PRIO, nrf_modem_gnss_prio_mode_enable()) == 0) {
                prio_at_ms = now;
                if (!prio_logged) {
                    prio_logged = true;
                    LOG_WRN("GNSS starved for %d epochs — priority for "
                            "up to %d s", starved,
                            GNSS_PRIO_WINDOW_MS / 1000);
                } else {
                    LOG_INF("GNSS still starved — priority again");
                }
            }
        }

        /* The interval before asking nRF Cloud for help is time the receiver
         * had the radio to search with.  With the network holding it the
         * receiver is searching nothing, and a hold can run for minutes (EE
         * in Devon and Cornwall on 2026-10-24: up to 347 s), so counted from
         * the start the retries went into it, each a TLS exchange that keeps
         * the radio busy, and one of them stalled the main loop past the
         * watchdog window.  The fix came within seconds of those holds
         * ending, with no assistance.  Read from the RRC state rather than
         * s_blocked: the receiver's blocked events are edges, and a stop and
         * start with the radio still held (a fetch pauses it) raises none. */
        if (agnss_left > 0 && modem_rrc_connected()) {
            agnss_next_ms = now + AGNSS_RETRY_INTERVAL_MS;
        }

        if (s_agnss_needed && agnss_left > 0 &&
            now >= agnss_next_ms && modem_is_registered()) {
            agnss_left--;
            if (agnss_fetch(&s_agnss_req) == 0) {
                s_agnss_needed = false;
                LOG_WRN("A-GNSS fetched on retry %d",
                        AGNSS_RETRIES - agnss_left);
            } else if (agnss_left > 0) {
                agnss_next_ms = k_uptime_get() + AGNSS_RETRY_INTERVAL_MS;
                LOG_WRN("A-GNSS retry failed — %d left", agnss_left);
            } else {
                LOG_WRN("A-GNSS retries failed — searching unassisted");
            }
        }

        now = k_uptime_get();
        if (now - last_log_ms >= 30000) {
            last_log_ms = now;
            LOG_INF("cold start: %llds remaining, %d SVs%s",
                    (deadline - now) / 1000, s_tracked_sv,
                    s_blocked ? " (blocked)" : "");
        }
    }

    MCM_GNSS(MCM_GNSS_PRIO, nrf_modem_gnss_prio_mode_disable());
    s_last_wait_ms = (int32_t)(k_uptime_get() - entered_ms);

    if (err == -EINTR) {
        /* Not a failed search: the receiver keeps what it has. */
        out->valid = false;
        return err;
    }
    if (err) {
        uint32_t held_ms = modem_rrc_connected_ms() - rrc_at_entry;

        /* The network held the radio for most of the wait, and still does:
         * the receiver was never given it to search with, so there is
         * nothing for a restart to repair, and it turns the next wait cold
         * (the extended timeout, the A-GNSS wanted/retry path).  On
         * 2026-10-24, 60 of the 64 restarts were these, on a drive where the
         * network held the radio for up to 347 s at a time and the fix came
         * within seconds of each release.  A few in a row are left alone;
         * past that the receiver is taken to have stopped hearing the
         * radio's events, and restarted as before. */
        if (modem_rrc_connected() && held_ms * 2 >= (uint32_t)s_last_wait_ms &&
            s_kept_running < GNSS_KEEP_MAX) {
            s_kept_running++;
            LOG_WRN("%s fix timeout — radio held by LTE for %u of %d s, "
                    "GNSS left running (%d SVs)",
                    cold ? "cold" : "warm",
                    (unsigned)((held_ms + 500) / 1000),
                    (int)((s_last_wait_ms + 500) / 1000), s_tracked_sv);
            out->valid = false;
            return err;
        }
        s_kept_running = 0;
        LOG_WRN("%s fix timeout — restarting GNSS (%d SVs%s, %d starved)",
                cold ? "cold" : "warm", s_tracked_sv,
                s_blocked ? ", blocked by LTE" : "",
                (int)atomic_get(&s_starved_epochs));
        MCM_GNSS(MCM_GNSS_STOP, nrf_modem_gnss_stop());
        k_msleep(500);
        s_have_fix = false;
        k_sem_reset(&s_fix_sem);
        MCM_GNSS(MCM_GNSS_START, nrf_modem_gnss_start());
        out->valid = false;
        return err;
    }

    s_kept_running = 0;
    pvt_to_fix(&s_pvt, out);
    out->epoch_ms = s_pvt_ms;
    return 0;
}

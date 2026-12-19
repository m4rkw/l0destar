/*
 * Shared application state, types and inter-module function prototypes.
 * The original Arduino code kept these as file-scope globals across all .ino
 * files; here they live behind a single header included by every module.
 */

#ifndef APP_H_
#define APP_H_

#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <zephyr/kernel.h>

#include "config.h"

/* -- settings (was struct settings in firmware.ino) ------------------------ */
struct app_settings {
    char    apn[64];
    char    user[20];
    char    pwd[20];
    char    imei[20];
    int     loop_interval;
    /* Timed-report interval while the inline backup module is carrying the
     * rail, from the server's reply (backup=<s>); 0 = same as loop_interval.
     * Only the server sets it, so unlike loop_interval it is not reported
     * back.  See report_interval() in main.c. */
    int     backup_interval;
    int8_t  movement_alarm;
    uint8_t psk[32];
};

extern struct app_settings g_settings;

/* -- GNSS fix exposed to telemetry ----------------------------------------- */
struct gnss_fix {
    bool    valid;
    int64_t fix_uptime_ms;
    /* Uptime when the receiver delivered the fix, which is when it was taken
     * give or take the receiver's latency.  fix_uptime_ms is when the caller
     * picked it up, which a busy loop can make seconds later. */
    int64_t epoch_ms;
    char    lat_str[16];     /* preformatted "%.6f" — matches the legacy CSV */
    char    lon_str[16];
    float   speed_kmh;
    float   altitude_m;
    float   heading_deg;
    long    hdop_x10;        /* HDOP × 10 to match legacy gps_hdop scale */
    long    sats;
    char    time_iso[40];    /* "DD/MM/YY,HH:MM:SS.uuuuuu+00" */
};

extern struct gnss_fix g_gnss;

/* -- cell tower info ------------------------------------------------------- */
struct cell_info {
    int mcc;
    int mnc;
    uint32_t cid;
    /* The cell mcc/mnc were last read on.  The cell event carries no PLMN,
     * so a drive that crosses from one operator to another (O2 B20 to EE B3,
     * say) kept the boot's operator on every record after.  A cell that is
     * not this one means the PLMN wants reading again; see
     * modem_refresh_plmn().  Not the TAC: O2 and Vodafone both use 4096. */
    uint32_t plmn_cid;
    uint32_t tac;
    /* Serving-cell signal quality from AT%XMONITOR, converted to the units
     * the 3GPP indices mean (see modem_read_signal).  signal_valid is false
     * until a reading has been taken on this cell — an unregistered modem
     * has nothing to report — and snr_db is 0 both for "0 dB" and for a
     * network that gave no SNR, which is why only rsrp gates validity. */
    int16_t  rsrp_dbm;
    int16_t  snr_db;
    uint8_t  band;
    bool     signal_valid;
    /* Uptime of the reading.  A signal figure is a measurement, not a
     * condition: g_cell.dirty is also raised by a cell change, which carries
     * no fresh reading with it, so without a timestamp a record built after
     * one would have emitted an RSRP measured hours earlier on a different
     * cell — dressed up as this record's own.  See SIGNAL_FRESH_MS. */
    int64_t  signal_ms;
    /* From lte_lc_conn_eval_params_get(), which unlike %XMONITOR costs an
     * evaluation and can be refused outright — "radio busy" is what a drive
     * with GNSS running usually answers.  conn_valid says whether the last
     * attempt produced anything; the %XMONITOR figures above stand on their
     * own either way.
     *
     * pathloss_db is the one worth having.  RSRP says how strong the signal
     * arrived; path loss says how much was lost getting here, normalised
     * against what the cell says it transmits, so it compares across cells
     * and distances where a raw RSRP does not.  Excess attenuation in the
     * antenna path shows up in it directly. */
    int16_t  pathloss_db;
    int16_t  rsrq_x10;      /* tenths of a dB; the index has 0.5 dB steps */
    int16_t  tx_rep;
    int8_t   ce_level;
    bool     conn_valid;
    bool valid;
    bool dirty;
};

extern struct cell_info g_cell;

/* -- shared runtime state -------------------------------------------------- */
extern char  data_current[DATA_LIMIT];
extern int   data_index;
extern char  pending_server_cmd[128];
extern bool  send_int_to_server;
extern bool  read_udp_response;
extern bool  last_send_ok;
extern bool  power_reboot;
extern int   gsm_send_failures;
extern bool  network_ready;
extern bool  use_cached_gps;
/* Build the record even without a GPS fix (last known position, flagged
 * cl=1).  Set only for ignition changes — see collect_data(). */
extern bool  force_record;
/* Build the record at once from the last known position, or with none at all
 * (empty latitude and longitude, cl=1): no fix is awaited and nothing is
 * dropped for lacking one.  For the boot check-in and the bounded key-on
 * wait, whose point is that the server hears from the unit. */
extern bool  record_no_position;
/* Set by collect_data(): the record it just built has no live fix behind it. */
extern bool  last_record_stale;
/* The drive stream (APP_DRIVE_STREAM) asks collect_data() for two things.
 * collect_fix_wait_ms, when above 0, replaces how long it waits for a fix
 * (callers set it for one call and clear it); running out of it is the
 * stream's normal fallback, so the receiver driver does not warn about it.
 * stream_keeps_records holds the
 * records of a streamed send until the server's reply comes back, as a send
 * that is not streamed does. */
extern int   collect_fix_wait_ms;
extern bool  stream_keeps_records;
/* Lean: the modem's temperature and supply, AT commands that cost tens of
 * milliseconds each for figures that move over minutes, are read at most once
 * a second instead of for every record.  For a stream above 1 Hz. */
void data_set_lean(bool on);
/* The awake impact detection fired: with the drive stream's accelerometer off
 * (xia) and impact capture on (xic), the next streamed record carries ax..gz. */
void data_impact_note(void);
extern bool  powered_on;
extern char  ignition;
extern int8_t previous_ignition;
extern bool  engine_running;
extern float battery_v;
/* How long the last engine-off telemetry wake took, and which record it
 * belongs to.  ms is measured from the moment the sleep loop woke to the
 * moment it settled back down with the send done and the modem off (or left
 * to fall into PSM); rec_id is the rid= of the record that wake produced, 0
 * when there is nothing to report (both are set and cleared together).
 *
 * The figure cannot ride the record it describes — the device is still awake
 * when it builds one, and the expensive part of a bad wake comes after the
 * send, while the loop waits for a registration that never arrives.  So it is
 * finished once the wake is over and carried on the next record as
 * wt=<rec_id>:<ms>, and the server files it against that record rather than
 * against whatever happened to arrive before it.  Naming the record is what
 * makes a wake whose own send failed reportable: that record goes to the
 * backlog and is delivered after the wt= that describes it, so arrival order
 * says nothing.  Cleared by append_sync_fields() as it emits them. */
struct wake_report {
    uint32_t rec_id;
    int64_t  ms;
    /* How much of ms went on the LTE attach, which is what actually varies:
     * the send is uniformly sub-second, so a wake that took 44 s spent 41 of
     * them registering.  -1 when there was no attach to pay for (the modem
     * was already registered) or it never completed. */
    int32_t  attach_ms;
    /* The serving cell as the wake left it, when its record went out without
     * a reading of its own.  A wake that finds the modem in PSM builds its
     * record before the radio is up, and a sleeping modem has no measurement
     * to give; the send wakes it, so the reading is taken once the reply is
     * in.  Carried beside wt= as ws=<rec_id>:<rsrp>:<snr>:<band> and filed
     * against the same record.  signal is false when there is none. */
    bool     signal;
    int16_t  rsrp_dbm;
    int16_t  snr_db;
    uint8_t  band;
};

extern struct wake_report wake_pending;
/* Live verdict from the ECU's RPM when a fresh figure exists, else from
 * battery_v, GNSS speed and a hold timer — see the note on the definition
 * for why the fallback cannot be a bare voltage threshold.  Callers deciding
 * cadence or state should use this rather than test battery_v themselves.
 * Reads battery_v and engine_running and advances the fallback's hold timer,
 * so call it once per fresh battery_v rather than treating it as a free
 * query. */
bool engine_is_running(void);
/* Sleep entry: the next key-on starts from "engine not running". */
void engine_verdict_reset(void);

/* -- module init / lifecycle ----------------------------------------------- */
int  crypto_init(void);
int  crypto_random(uint8_t *out, size_t len);
int  crypto_psk_from_hex(const char *hex, uint8_t out[32]);
int  crypto_encrypt(const uint8_t *pt, size_t pt_len,
                    const uint8_t *aad, size_t aad_len,
                    const uint8_t nonce[12],
                    uint8_t *out, size_t out_size, size_t *out_len);
int  crypto_decrypt(const uint8_t *ct, size_t ct_len,
                    const uint8_t *aad, size_t aad_len,
                    const uint8_t nonce[12],
                    uint8_t *out, size_t out_size, size_t *out_len);

void settings_load(void);
void settings_print(void);

/* The last good fix, kept in __noinit RAM across software resets, not power
 * loss (lastpos.c).  Never in
 * g_gnss: it is not a fix.  lastpos_get() fills the position fields of a stale
 * record, false if none is stored. */
#if IS_ENABLED(CONFIG_APP_LAST_POSITION)
void lastpos_init(void);
bool lastpos_get(struct gnss_fix *out);
void lastpos_settle(void);      /* keep g_gnss as the last position */
#else
static inline void lastpos_init(void) {}
static inline bool lastpos_get(struct gnss_fix *out) { (void)out; return false; }
static inline void lastpos_settle(void) {}
#endif

int  modem_init(void);
int  modem_provision_tls(void);
int  modem_connect(void);
int  modem_radio_up(void);              /* settings + CFUN=1, no wait */
void modem_power_off(void);             /* CFUN=0 on purpose: not an outage */
/* The way into sleep: PSM when the network has granted it (the modem stays
 * registered and sleeps itself), else modem_power_off(). */
void modem_sleep(void);
#if IS_ENABLED(CONFIG_APP_PSM_PROBE)
bool modem_psm_granted(void);           /* the network gave us an active time */
bool modem_psm_asleep(void);            /* the modem says it is in PSM now */
#else
static inline bool modem_psm_granted(void) { return false; }
static inline bool modem_psm_asleep(void)  { return false; }
#endif
#if IS_ENABLED(CONFIG_APP_PSM_SLEEP)
/* Milliseconds since the radio's last registration, RRC change or wake from
 * PSM: how long a modem that is not in PSM has had to get there. */
int64_t modem_radio_quiet_ms(void);
#else
static inline int64_t modem_radio_quiet_ms(void) { return 0; }
#endif
int  modem_get_imei(char *out, size_t out_len);
int  modem_get_network_status(void);   /* 1=home, 5=roaming */
void modem_set_apn(const char *apn);
int  modem_at(const char *cmd, char *resp, size_t resp_len);
int  modem_recover(void);               /* policy lives in modem.c */
bool modem_is_registered(void);         /* from the LTE event handler, not inferred */
/* Called from the LTE event handler's thread each time registration arrives.
 * Keep it to signalling a waiter. */
void modem_on_registered(void (*cb)(void));
int  modem_unregistered_s(void);        /* seconds up without a registration, -1 if not searching */
void modem_send_ok(void);               /* a send got through: clear the stuck timer */
int  modem_update_cell_info(void);
/* Serving-cell RSRP/SNR/band into g_cell; folded into modem_update_cell_info,
 * so callers refreshing cell context get it without asking. */
int  modem_read_signal(void);
/* The serving cell's RSRP from one neighbour-cell measurement, for a registered
 * modem with no RRC connection, PSM included.  Blocks for up to timeout_ms and
 * a little more while the modem goes back to sleep; stop() true abandons it
 * (-ECANCELED).  -ENOTSUP without APP_SMART_POWER_NCELL. */
int  modem_measure_rsrp(int *rsrp_dbm, int timeout_ms, bool (*stop)(void));
/* mcc/mnc from one %XMONITOR, when the serving cell has changed since they
 * were read.  No signal reading and no connection evaluation, so it is cheap
 * enough to run on every cell change, GNSS running or not. */
int  modem_refresh_plmn(void);
/* How long the last attach took, in ms, or -1 if none has completed since the
 * search began.  Measured from the registration event, not the 1 Hz poll. */
int  modem_attach_ms(void);
/* For explaining a gap between fixes (data.c), as running totals that wrap:
 * take differences.  RRC connected time is time the network held the radio,
 * which GNSS cannot then have; losses counts registrations lost. */
uint32_t modem_rrc_connected_ms(void);
bool     modem_rrc_connected(void);     /* now, from the LTE events */
uint32_t modem_reg_losses(void);
const char *modem_rat(void);           /* "CATM1" / "NBIOT" / "UNKNOWN" */
bool modem_is_nbiot(void);
int  modem_rescan_plmn(int timeout_s); /* force cell/PLMN reselection */
int  modem_net_scan(char *out, size_t cap); /* sweep for cells -> "F,scan,..." */
/* Commands that answer with a report (reports.c): requested from cmd_run(),
 * run by jobs_service() at the main loop's safe point, each result sent as
 * its own "F,rep,<name>,<text>" datagram (netscan: "F,scan,"). */
enum job { JOB_NETSCAN, JOB_SELFTEST, JOB_STATUS, JOB_GNSSSTAT, JOB_BACKLOG,
           JOB_BACKLOG_FLUSH, JOB_LOGDUMP };
void job_request(enum job j);
void jobs_service(void);
bool jobs_pending(void);
void sleep_once_request(int secs);   /* sleep=<s>: the next wait, once */
/* Allow NB-IoT (LTE-M preferred) or go back to LTE-M only.  With the radio
 * up this is CFUN=4, the mode, then a full bring-up; with it down it only
 * takes effect at the next one. */
int  modem_nbiot_fallback(bool on);
bool modem_nbiot_fallback_on(void);

int  gnss_init(void);
int  gnss_start(void);
int  gnss_stop(void);
int  gnss_collect(int timeout_ms, struct gnss_fix *out);  /* blocking with timeout */
/* Register a callback run roughly once a second while gnss_collect() waits.
 * NULL to unregister.  Runs on the caller's thread, so it needs no locking
 * against code that runs outside the wait. */
void gnss_set_tick(void (*cb)(void));
int  gnss_resume(void);   /* restart without resetting fix state (warm) */
/* A fix has been announced that no gnss_collect() has taken.  The drive stream
 * uses it to keep a fix that came while it was busy, and to cut a poll of the
 * K wire short for it. */
bool gnss_fix_pending(void);
/* The sky as the receiver last reported it: space vehicles with a signal, and
 * the strongest signal in dBHz.  Both 0 until it has said anything.  The
 * running firmware logs them as "searching: N SVs tracked, best cn0=X dBHz";
 * the board test prints them. */
void gnss_sky(int *tracked, int *best_cn0_dbhz);
/* For explaining a gap between fixes (data.c).  Running totals in 32-bit
 * milliseconds and counts, which wrap: take differences.  Blocked is time
 * the receiver ran but LTE had the radio; starved is epochs it flagged as
 * short of radio time.  The last wait is the last gnss_collect()'s. */
uint32_t gnss_blocked_ms(void);
uint32_t gnss_starved_epochs(void);
int32_t  gnss_last_wait_ms(void);

/* What the receiver said it is, e.g. "MAX-M10S SPG 5.10", or "" before it has
 * answered.  The SiP's own receiver (gnss.c) has no such thing and gives "". */
const char *gnss_module_version(void);

/* The receiver for the hw= field: "int" for the SiP's own, the external one's
 * module name ("MAX-M10S"), "none" if it never answered, NULL while it has
 * not yet. */
const char *gnss_hw_part(void);

/* The hw= string (hw_ident.c): role:value tokens, at most 120 chars.  Tokens
 * for parts whose identity is not in yet are left out. */
size_t hw_ident_string(char *buf, size_t size);
void   hw_ident_set_modem_fw(const char *fw);

#ifdef CONFIG_APP_BOARD_HAS_EXT_GNSS
/* With the external receiver (src/gnss_ext.c) gnss_blocked_ms() and
 * gnss_starved_epochs() are always 0: nothing takes its radio.
 *
 * Fixes per second the external receiver is asked for (1 to 10), from now and
 * at every power-up until changed; the satellite list stays at about one a
 * second.  The receiver's thread applies it, so this returns at once.
 * -ENOTSUP when the receiver takes no commands (its NMEA is being read). */
int  gnss_set_rate_hz(int hz);
#endif

#ifdef CONFIG_APP_DEMO_MODE
/* Placeholder printed in place of a latitude or longitude in demo mode. */
#define DEMO_COORD_MASK "xxxx.xx"
/* Copy `len` bytes of `in` into `out` with any coordinate replaced by the
 * placeholder, NUL-terminated; returns `out`.  Console output only — see
 * gnss.c. */
const char *demo_mask_coords(const char *in, size_t len,
                             char *out, size_t out_sz);
#endif

/* A-GNSS assistance for the built-in receiver, from nRF Cloud.  Not built
 * with the external one (CONFIG_APP_BOARD_HAS_EXT_GNSS), which has none; main.c
 * does not call these there. */
int  agnss_init(void);
int  agnss_fetch(void *agnss_request);  /* NULL = request all; else nrf_modem_gnss_agnss_data_frame* */

/* -- telemetry transport ----------------------------------------------------
 * transport.c, the l0destar server's encrypted UDP, or traccar.c, Traccar's
 * OsmAnd protocol over HTTP (CONFIG_APP_TRACCAR); one of the two is built.
 * Both take the same payload: newline-separated lines in the server
 * protocol's format (records, "A," alerts, "D," fault codes, "L," log
 * lines), which is what data.c, databuf.c and alert.c produce. */
int  transport_open(void);
/* The exchange is over: let the radio go.  The UDP transport closes its
 * socket, after reading any replies already in, and a reply that arrives
 * later has nowhere to land — so its send stays unanswered and its records
 * are sent again; databuf_settle() first if that matters.  The Traccar one
 * keeps its TCP connection for the next send and only hints the release,
 * since closing would cost a fresh RRC connection for the FIN. */
void transport_close(void);
/* Streaming: keep the socket and the RRC connection up between sends
 * (RAI_ONGOING) instead of releasing the radio after each one.  Only
 * sensible with GNSS stopped, since the radio is then LTE's anyway. */
void transport_set_streaming(bool on);
/* The drive stream's short send timeout (APP_DRIVE_STREAM_SEND_TIMEOUT_MS) on
 * or off.  Only the drive stream turns it on: its records can wait in the
 * backlog when a send is given up.  Off with streaming. */
void transport_set_short_send(bool on);
/* Drop the socket, hint or no hint: before the modem is powered off or
 * reset, and when a send has failed on it. */
void transport_teardown(void);
/* transport_send() gives this when the modem did not take the datagram inside
 * the short send timeout: a busy or full modem, not a bad socket.  Nothing
 * was queued; the caller keeps the records and nothing counts as a failed
 * send.  Only with the short timeout on. */
#define TRANSPORT_HELD  (-ETIME)
int  transport_send(const uint8_t *plaintext, size_t pt_len);
/* The server's reply to the last send, "1,<interval>,<movement_alarm>[,cmd]".
 * UDP waits up to timeout_ms for the datagram; Traccar already has it (a
 * 2xx, and any queued command) and answers at once.  Replies to earlier
 * sends met on the way go to data_reply(). */
int  transport_recv_response(char *out_plaintext, size_t out_len, int timeout_ms);
/* Delivery.  A UDP send returning 0 means the modem queued the datagram,
 * nothing more; the server's reply is the proof it arrived.  Each send gets
 * an id, and a reply is matched to the send it answers however late it
 * comes, so the records in a datagram can be held until then (databuf_sent).
 * transport_sent_id() is the last send's id, or 0 when that send was its own
 * receipt (Traccar's HTTP 2xx) and there is nothing to wait for.
 * transport_poll() reads whatever replies have come in, without waiting,
 * and hands each to data_reply(); -ENOTCONN with no socket to read. */
uint32_t transport_sent_id(void);
/* Counts the sockets that have been closed.  A send made on one cannot be
 * answered once it has changed (databuf.c).  Only with APP_DRIVE_STREAM. */
uint32_t transport_generation(void);
int  transport_poll(void);
bool transport_is_streaming(void);
/* A reply to an earlier send that was not waited for: the receipt for that
 * datagram (databuf_ack), and whatever settings or commands it carries. */
void data_reply(uint32_t id, const char *resp);

int  collect_data(int ignition_state);
/* The rid= stamped on the most recently built record.  A record is only
 * identifiable to the server once it has one, so this is how a caller names
 * the record it has just built — see wake_pending.  0 before the first. */
uint32_t data_last_rec_id(void);
int  data_send_line(const char *line);   /* one raw line as its own datagram */
/* Send the captured log lines that are pending, up to max_datagrams datagrams
 * of their own, each waited for (timeout_ms) so what is answered is freed.
 * Stops at the first round that frees nothing.  For before a planned restart,
 * with the radio up.  Returns the datagrams sent. */
int  data_send_logs(int timeout_ms, int max_datagrams);

/* -- backlog buffer (src/databuf.c) ----------------------------------------
 * Holds records that could not be sent, so a radio outage delays the track
 * instead of losing it.  Statically sized: see APP_DATABUF_SLOTS.  A full
 * buffer is thinned by half rather than truncated, so a long outage comes
 * back at coarser resolution instead of stopping partway. */
int      databuf_push_lines(const char *buf, size_t len);
int      databuf_flush(int max_datagrams);   /* returns records sent */
int      databuf_count(void);                /* everything waiting: RAM and flash */
int      databuf_ring_count(void);           /* of it, the part held in RAM */
uint32_t databuf_dropped(void);
void     databuf_reset(void);
/* Says what the flash chip's ID read at boot found: one line if it answered, a
 * warning and an alert (APP_HW_FAULT_PRIORITY, once per boot) if it did not.
 * From the main thread's startup, with the other parts that may not answer. */
#if IS_ENABLED(CONFIG_APP_FLASH_BACKLOG)
void     databuf_flash_report(void);
/* The most erase cycles any sector of the flash log has had, or -1 while the
 * log has not been opened this boot (it opens at the first spill). */
int32_t  databuf_flash_cycles(void);
/* Sectors erased since the chip was new, or -1 likewise. */
int32_t  databuf_flash_erases(void);
#else
static inline void databuf_flash_report(void) { }
static inline int32_t databuf_flash_cycles(void) { return -1; }
static inline int32_t databuf_flash_erases(void) { return -1; }
#endif
/* The drive stream is running (true) or not.  While it is, the backlog keeps
 * records APP_DATABUF_STREAM_GAP_S apart by when they were built, so a stream
 * of them does not fill the slots in seconds.  Only with APP_DRIVE_STREAM. */
void     databuf_stream(bool on);
/* Flow control for the stream: false when every unanswered-datagram slot is
 * still taken after up to max_ms, and the caller holds the record in the
 * backlog.  True when a send may go -- also, when nothing at all is being
 * answered, once in a few seconds on a full window, so a link that has come
 * back is found.  Always true when the stream is not running or max_ms is 0. */
bool     databuf_window_wait(int max_ms);
/* Records a send has put out, held under its transport id until the server
 * answers for them (databuf_ack) — see APP_DATABUF_UNACKED_SLOTS.  Records
 * whose answer does not come in APP_ACK_TIMEOUT_S go back into the backlog
 * (databuf_expire), as does whatever is still unanswered when the socket
 * is about to go (databuf_settle). */
void     databuf_sent(uint32_t id, const char *recs, size_t len);
void     databuf_ack(uint32_t id);
int      databuf_expire(void);               /* returns datagrams requeued */
int      databuf_unacked(void);
int64_t  databuf_last_ack_ms(void);          /* when an answer last came in */
/* Wait up to timeout_ms for the answers still owed, then requeue what is
 * left; returns the datagrams requeued. */
int      databuf_settle(int timeout_ms);
/* The radio is about to go down: settle, then send the backlog, a few
 * datagrams at a time.  timeout_ms is how long each round waits for its
 * replies.  No round starts once budget_ms is spent, or once stop() (may be
 * NULL) says something wants the caller back; it ends sooner when the backlog
 * is empty, a round sends nothing, or one goes unanswered.  A round already
 * begun finishes, so it can overrun by one. */
void     databuf_deliver(int timeout_ms, int budget_ms, bool (*stop)(void));
/* Copy newline-separated records, adding age=<s> to any built long enough
 * ago that the server would otherwise file it at the wrong time.  Returns
 * the bytes written, or -1 if they do not fit. */
int      databuf_stamp(const char *in, size_t len, char *out, size_t cap);
void data_reset(void);
/* Intelligent power saving (smart_power.h): a parked wake put its report off
 * (counted into the next record's pd=); whether a record has anything new to
 * tell; and whether one built at this rail voltage would raise an alert. */
void data_report_deferred(void);
bool data_fields_waiting(void);
bool data_alert_due(float v);
/* Log lines held for a better signal (log_hold.h).  data_log_signal_ref()
 * gives the signal to go by when this wake has no reading, or takes it away
 * (false); data_log_due() is the captured log bytes a report sent now, judged
 * with that reference, would have to carry. */
void   data_log_signal_ref(bool valid, int rsrp_dbm);
size_t data_log_due(bool ref_valid, int ref_rsrp_dbm);
int  send_data(void);
/* send_data() for the sends of an awake vehicle, which a very weak serving
 * cell may hold back in the backlog (weak_hold.h, tunable xwr).  `urgent`
 * (the record of an ignition change) is sent whatever the signal.  Every other
 * send_data() caller is exempt: parked wakes, commands, FOTA. */
int  send_data_live(bool urgent);

/* -- captured warnings/errors (src/dbglog.c) --------------------------------
 * A log backend keeps WRN/ERR lines in RAM (kept across a warm reset);
 * send_data() appends them to the outgoing record as
 * "L,<uptime_ms>,<E|W>,<module>: <text>" lines and frees them only once the
 * server has answered the datagram.  See dbglog.c for the policy. */
#if IS_ENABLED(CONFIG_APP_DEBUG_LOG)
size_t      dbglog_pending(void);              /* bytes waiting */
int         dbglog_take(char *out, size_t max);/* append lines; bytes added */
/* The same in weak signal (log_hold.h): the errors only, unless the store is
 * near full or its oldest line older than max_age_ms.  dbglog_due_weak() is
 * the bytes such a take has to send. */
int         dbglog_take_weak(char *out, size_t max, int64_t max_age_ms);
size_t      dbglog_due_weak(int64_t max_age_ms);
void        dbglog_ack(bool sent);             /* free (or keep) what was taken */
/* What the last take handed out went in datagram `id` (transport_sent_id()):
 * held until dbglog_answered(id).  Freed at once for id 0, or when nothing is
 * held (APP_DATABUF_UNACKED_SLOTS = 0).  While a batch is held, dbglog_take()
 * returns 0.  An unanswered hold is dropped by dbglog_expire() after
 * APP_ACK_TIMEOUT_S, or by dbglog_settle() when the socket closes: the lines
 * are then pending again. */
void        dbglog_sent(uint32_t id);
void        dbglog_answered(uint32_t id);      /* the reply to `id` is in */
int         dbglog_unanswered(void);           /* 1 while a batch is held */
void        dbglog_expire(void);
void        dbglog_settle(void);
const char *dbglog_reset_cause(void);          /* "wdt", "sw+pin", ... or NULL */
#else
static inline size_t      dbglog_pending(void) { return 0; }
static inline int         dbglog_take(char *out, size_t max) { return 0; }
static inline int         dbglog_take_weak(char *out, size_t max, int64_t max_age_ms) { return 0; }
static inline size_t      dbglog_due_weak(int64_t max_age_ms) { return 0; }
static inline void        dbglog_ack(bool sent) { }
static inline void        dbglog_sent(uint32_t id) { }
static inline void        dbglog_answered(uint32_t id) { }
static inline int         dbglog_unanswered(void) { return 0; }
static inline void        dbglog_expire(void) { }
static inline void        dbglog_settle(void) { }
static inline const char *dbglog_reset_cause(void) { return NULL; }
#endif

void cmd_run(char *cmd);

/* Commands run since the last record that told the server, as the text of an
 * ak= field: names joined by '|', each once.  Returns its length (0 when
 * there are none); call cmd_ack_taken() once it is in a record. */
int  cmd_ack_text(char *buf, size_t size);
void cmd_ack_taken(void);

/* The next timed wake with a network searches for a fresh GNSS fix. */
void request_gps_fix(void);

/* -- over-the-air update (fota.c) ------------------------------------------ */
/* Whether the caller is holding GNSS up, which decides if fota_check() has to
 * put it back after a download that didn't end in a reboot. */
enum fota_ctx {
    FOTA_CTX_AWAKE,    /* GNSS running — restart it if no update is applied */
    FOTA_CTX_ASLEEP,   /* GNSS already stopped — leave it that way */
};

const char *fota_version(void);        /* APP_VERSION_STRING, e.g. "0.4.0" */
const char *fota_board_id(void);       /* board + fitted ifaces, e.g. "v3.0+kline" */
void        fota_request_check(void);  /* force a check now (bare `fota` cmd) */
void        fota_notify_available(const char *ver);  /* fota=<ver> from the
                                          server response: check only if newer */
bool        fota_check_requested(void);
void        fota_confirm_image(void);  /* stop MCUboot reverting this image */
bool        fota_image_on_probation(void); /* swapped in, not yet confirmed */
void        fota_verdict_on_boot(void); /* did the staged update take? */
void        fota_report_flush(void);   /* send that verdict once linked */
bool        fota_report_pending(void); /* that verdict has not gone yet */
/* 0 = no update, 1 = updating (reboots, does not return), <0 = check failed */
int         fota_check(enum fota_ctx ctx);
void        fota_key_note(bool on);    /* ignition level, for the driver cancel gesture */
bool        fota_keyoff_service(void); /* key-off: settle, check; true = key back on */
#if IS_ENABLED(CONFIG_APP_INSTALL_MODE)
/* For installation mode (install.c), which updates to another board's image and
 * may touch no board GPIO doing it.  See fota.c. */
struct install_rec;
uint32_t    fota_version_code(void);   /* the running version, packed */
int         fota_install_look(const struct install_rec *rec, const char *named,
                              uint32_t *available, char *ver, size_t ver_len);
int         fota_install_download(uint32_t available);
void        fota_report_failed(uint32_t staged);
#endif

void alert_enqueue(const char *msg, int priority);
extern bool disable_requested;       /* a reply said du=1 (data.c) */
int  alert_send(void);
int  alert_send_standalone(void);
extern int  alert_count;             /* waiting for a send */
/* Alerts are held until the reply to the datagram that carried them comes in,
 * like records (see alert.c).  databuf_ack() passes every reply on, and
 * databuf_settle() waits for these too before the socket goes. */
void alert_ack(uint32_t id);
int  alert_unanswered(void);         /* sent, reply not yet in */
void alert_expire(void);             /* unanswered past APP_ACK_TIMEOUT_S: queue again */
void alert_settle(void);             /* all unanswered: queue again */

void led_on(void);
void led_off(void);
void led_toggle(void);
void led_boot_animation(void);
void led_gps_searching(void);
void led_gps_fixed(void);
void led_sending(void);
void led_sent(void);
void led_idle(void);
void led_sleep_enter(void);
void led_all_off(void);
/* The global LED switch: off drives every LED low and keeps them there,
 * whatever pattern asks.  Starts as CONFIG_APP_LEDS; the server's le= sets it. */
void led_enable(bool on);
bool led_enabled(void);
/* Direct steady-state control: stop every pattern timer and drive LED1-3
 * from the mask.  On single-LED builds the LED1 bit drives led0. */
#define LED_MASK_1  0x01
#define LED_MASK_2  0x02
#define LED_MASK_3  0x04
void led_mask(uint8_t mask);
/* Accelerometer wake indication — no-ops unless CONFIG_APP_LED_ACCEL_WAKE.
 * Both return at once; the pattern plays out on a timer in the background. */
void led_accel_movement(void);
void led_accel_impact(void);

void watchdog_init(void);
void watchdog_kick(void);
/* Min unused bytes of the log thread stack; one WRN if under 25 % (watchdog.c) */
void log_stack_check(void);
/* "stall:<addr>/..." once after a watchdog reset, else NULL (watchdog.c) */
const char *watchdog_last_stall(void);
/* "fz:<pc>/<lr>[/i<irq>]" once after a watchdog reset that caught a frozen
 * kernel, with the detail on the log, else NULL (watchdog.c, freeze_note.h) */
const char *watchdog_last_freeze(void);
/* "isr:<bytes>" once: how deep the interrupt stack got before the last reset,
 * after one nothing planned (unplanned) and after any when it was half full or
 * more, with a log line for those; else NULL (isr_mark.c, isr_mark.h) */
const char *isr_mark_last(bool unplanned);
/* "mc:<name>" once: the modem library call the firmware was in when the last
 * reset came, when unplanned (a watchdog reset, a lock-up or a crash) and a
 * call was still entered; else NULL, with a log line per such call (modem_call_mark.c,
 * modem_call_mark.h) */
const char *modem_call_mark_last(bool unplanned);

void reboot_now(void);
/* The console UART off for a sleep and back (main.c); both safe to repeat. */
void console_suspend(void);
void console_resume(void);
/* Builds that run a bench harness in place of the tracker.  They wait in loops
 * that never feed the watchdog, and a missed feed resets the SoC (watchdog.c),
 * so main() arms it for the tracker only; installation mode is the tracker's
 * too. */
#define APP_HARNESS_BUILD                         \
    (IS_ENABLED(CONFIG_APP_PROVISION_MODE)   ||   \
     IS_ENABLED(CONFIG_APP_BOARD_TEST)       ||   \
     IS_ENABLED(CONFIG_APP_KLINE_DISCOVER)   ||   \
     IS_ENABLED(CONFIG_APP_KLINE_TEST)       ||   \
     IS_ENABLED(CONFIG_APP_CAN_TEST)         ||   \
     IS_ENABLED(CONFIG_APP_CAN_BENCH)        ||   \
     IS_ENABLED(CONFIG_APP_ACCEL_TEST)       ||   \
     IS_ENABLED(CONFIG_APP_VOLTAGE_TEST)     ||   \
     IS_ENABLED(CONFIG_APP_L_SENSE_TEST)     ||   \
     IS_ENABLED(CONFIG_APP_IGN_TEST)         ||   \
     IS_ENABLED(CONFIG_APP_LTE_POWER_TEST))
void status_delay(long ms);   /* watchdog-aware sleep */
const char *fatal_last_crash(void); /* "fatal:<reason>@<pc>" once, else NULL */
/* Records the threads' stacks for the next boot's overflow check; a no-op
 * unless CONFIG_APP_STACK_NOTE (fatal.c, stack_note.h) */
#if IS_ENABLED(CONFIG_APP_STACK_NOTE)
void fatal_stack_register(void);
#else
static inline void fatal_stack_register(void) {}
#endif

/* Hardware modules */
int  hw_gpio_init(void);
int  hw_selftest(void);
int  hw_power_init(void);
bool hw_power_available(void);
/* "INA228" or "INA238" once init has read its DEVICE_ID, else "none". */
const char *hw_power_part(void);
void hw_power_shutdown(void);
void hw_power_wake(void);
void hw_aux_power_on(void);
void hw_aux_power_off(void);
int  hw_accel_init(void);
bool accel_available(void);
/* The IMU by its WHO_AM_I: "ASM330LHHX" (0x6B), "IMU<hex>" for another, or
 * "none" if it never answered. */
const char *accel_part(void);
int  kline_init(void);
int  kline_self_test(void);
int  kline_test(void);
/* Open a KWP2000 (ISO 14230) session with the vehicle over K — 5-baud init,
 * optionally the fast init and address sweeps — and report how.  Sends
 * nothing beyond the init itself.  See KWIRE.md. */
struct kline_session {
	const char *how;        /* which init worked */
	const char *protocol;   /* decoded from the key bytes */
	uint8_t ecu;            /* responding ECU address */
	uint8_t kb1, kb2;
	int rx_edges;           /* K edges seen in the listen window, -1 if not run */
	uint32_t baud;          /* ECU bit rate measured from its sync byte */
	bool use_l;             /* the init that worked needed the L line */
	uint8_t addrs[8];       /* every address that completed a 5-baud handshake */
	int n_addrs;
};
int  kline_vehicle_init(void);
int  kline_vehicle_init_ex(struct kline_session *out);

/* -- discovery: a one-shot investigation of an unknown vehicle --------------
 * Hunts for the protocol, data rate and ECU addresses, asks each responder
 * what it supports, and prints a summary ending in a suggested local.conf.
 * Separate from the runtime path below, which does no probing at all. */
struct kline_ecu {
	uint8_t addr;
	bool responds;          /* answered at least one request */
	bool session;           /* accepted StartDiagnosticSession */
	bool obd;               /* answered OBD mode 01 */
	bool ident;             /* answered ReadEcuIdentification (0x1A) */
	bool vin;               /* answered OBD mode 09 */
	bool mode03, mode07, mode0a;
	uint8_t pids[4];        /* mode 01 PID 00 support bitmap */
	bool pids_valid;
};

struct kline_discovery {
	bool ok;
	const char *how;        /* which init worked */
	const char *protocol;   /* decoded from the key bytes */
	uint32_t baud;
	bool use_l;
	struct kline_ecu ecu[8];
	int n_ecu;
	int engine;             /* index into ecu[], or -1 if none found */
};

int  kline_discover(struct kline_discovery *out);

/* -- runtime session: what polling uses ------------------------------------
 * No probing, no sweeps, no address hunting.  Opens at the address and rate
 * discovery settled on (APP_KLINE_ECU_ADDR, APP_KLINE_BAUD), exchanges OBD
 * mode 01 requests, closes.  Any request resets the 5 s P3 timer, so polling
 * at 1 Hz keeps the session alive without a separate TesterPresent. */
int  kline_session_open(void);
void kline_session_close(void);
void kline_session_abort(void);   /* no StopCommunication: ECU already gone */
int  kline_obd_pid(uint8_t pid, uint8_t *buf, int max);
int  kline_obd_dtcs(uint8_t mode, uint16_t *codes, int max);
void kline_dtc_string(uint16_t v, char *out);   /* 6 bytes: "P0133" + NUL */

/* -- OBD-II telemetry and fault codes (src/kline_obd.c) --------------------
 * The application layer over the runtime session.  Every field is an integer
 * with a fixed scale so the telemetry packet needs no float formatting;
 * OBD_NOT_AVAILABLE marks a PID this ECU does not support or did not answer.
 * The server unscales them (OBD_FIELDS in main.py). */
/* struct obd_snapshot, OBD_NOT_AVAILABLE and the PID catalogue: obd_pids.h. */
#include "obd_pids.h"

/* The poll: RPM, speed, throttle and load every call, plus one of the
 * slow-moving PIDs in rotation — four or five exchanges (~0.5 s) rather than
 * thirteen — merged into a live snapshot.  obd_poll_fast() always goes to
 * the bus; obd_snapshot_take() copies the
 * snapshot and polls first only if it is more than a second old (normal
 * records, which the fix-wait tick has usually just refreshed). */
int  obd_poll_fast(struct obd_snapshot *s);
int  obd_snapshot_take(struct obd_snapshot *s);
/* The record fields: the selected PIDs (tunable xop) that were read, and the
 * scan answer osp= once after a scan.  Returns the bytes written. */
int  obd_append(char *buf, int max, const struct obd_snapshot *s);
/* The os=<0|1> reply token (cmd_run): takes it out of the reply and starts a
 * scan of the ECU's supported PIDs if it is a new request.  The scan runs at
 * the next poll with the engine running (RPM > 0). */
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
void obd_scan_take_token(char *cmd);
#else
static inline void obd_scan_take_token(char *cmd) { (void)obd_os_take(cmd); }
#endif
int  obd_dtc_report(char *buf, int max);
void obd_close(void);

/* Runs the poll ~1 Hz from the GNSS fix wait (see gnss_set_tick), so the
 * record built after the fix costs no bus time and engine RPM has useful
 * resolution instead of one sample per record.  Never opens a session. */
void obd_sample_tick(void);
/* The same poll without the tick's minimum gap, for a loop that samples once
 * a cycle at its own cadence (the drive stream, after each send): the record
 * built next finds the snapshot a fraction of a second old and needs no bus
 * time.  While obd_stream_mode() is on it is the stream's poll: under a limit
 * it fills the time before the next fix and gives way to it, so it never makes
 * a record late; with none it is RPM, speed and one more, and costs the
 * stream the bus time it takes. */
void obd_sample_now(void);
/* The drive stream is running (true) or not, and whether a limit paces it
 * (true) or it goes as fast as it can.  Records then take the snapshot as it
 * is, up to a few seconds old, and do not poll for a newer one. */
void obd_stream_mode(bool on, bool paced);

/* Bridge the gaps where nothing else is talking to the ECU (the send and the
 * idle between cycles), so the session is not dropped and re-initialised on
 * every cycle.  Cheap and self-throttling: a no-op unless the line has been
 * idle for 3 s. */
void obd_keepalive(void);

/* Engine RPM and vehicle speed as the ECU reports them, for the tracker's own
 * decisions rather than for the record.  Negative when the ECU is not
 * answering or the last reading has gone stale, so callers fall back to the
 * GNSS and battery-voltage proxies.  Speed is km/h: SAE J1979 defines PID
 * 0x0D that way regardless of what the dashboard displays. */
int  obd_rpm(void);
int  obd_speed_kmh(void);

/* -- threshold alerts on the snapshot (src/obd_alert.c) --------------------
 * CONFIG_APP_OBD_ALERTS rules ("coolant>=90,rpm>6500"), judged on the live
 * snapshot after every poll.  No-ops on a build without APP_KLINE_TELEMETRY
 * or with no rules. */
#if IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY)
void obd_alert_init(void);                          /* parse the rules; logs each */
void obd_alert_eval(const struct obd_snapshot *s);  /* queue alerts and clears */
void obd_alert_reset(void);                         /* re-arm: session closed */
uint32_t obd_alert_pid_mask(void);                  /* bit n: a rule reads PID n */
#else
static inline void obd_alert_init(void) { }
static inline void obd_alert_eval(const struct obd_snapshot *s) { }
static inline void obd_alert_reset(void) { }
static inline uint32_t obd_alert_pid_mask(void) { return 0; }
#endif

/* The stored-code count rides in mode 01 PID 01, which every poll already
 * reads, so a code appearing or clearing mid-drive is visible for free.  That
 * is what triggers a mode 03 read; there is no periodic re-read. */
bool obd_dtc_pending(void);
int  obd_watch_dtc_count(void);   /* light PID 01 read, when telemetry is off */
int  proge_mode_on(void);
void proge_mode_off(void);
uint8_t kline_tx_rx_byte(uint8_t tx);

/* K-wire L line.  kline_l_send() is the only sanctioned way to drive the
 * pulldown FET: it returns -EPERM on the boards where doing so can destroy
 * the FET (and the nRF) if the wire is shorted to battery — see
 * APP_L_SEND_ENABLED.  The sense side (v3.3+) reads the wire back through
 * the SAADC; kline_l_line_probe() pulses the pulldown and reports whether
 * the line actually followed, which is how a short to battery is caught
 * before a 5-baud init runs into it. */
int  kline_l_send(bool on);
int  kline_l_sense_init(void);
bool kline_l_sense_available(void);
int  kline_l_sense_mv(void);            /* millivolts, or a negative errno */
int  kline_l_line_probe(int *idle_mv, int *pulled_mv);
void kline_l_sense_test(void);           /* CONFIG_APP_L_SENSE_TEST; never returns */

int  hw_can_init(void);
bool hw_can_available(void);
int  hw_can_power_on(void);
void hw_can_power_off(void);
int  hw_can_test(void);
int  hw_can_selftest(void);
void can_bench_run(void);      /* CONFIG_APP_CAN_BENCH: host-driven test agent */

/* Interactive board bring-up rig (board_test.c, CONFIG_APP_BOARD_TEST). */
void board_test_run(void);

/* LTE TX power / brown-out rig (lte_power_test.c, CONFIG_APP_LTE_POWER_TEST). */
void lte_power_test_run(void);

int   accel_read(int *ax, int *ay, int *az);
int   accel_read_gyro(int *gx, int *gy, int *gz);
int   accel_gyro_autozero(void);
int   accel_read_temp(float *temp_c);
int   modem_read_temp(float *temp_c);
int   modem_read_vbat(int *mv);        /* nRF9151 VDD (= VSYS), millivolts */
int   ignition_read(void);
/* Pulsed ignition pull-up: hold it on for an interrupt wait (no-op unless
 * APP_IGN_PULSED_PULLUP). */
void  ignition_sense_hold(bool on);
#if IS_ENABLED(CONFIG_APP_DEBUG_NBIOT_TEST)
/* Bench: the ignition reads on from this uptime (0 = never). */
extern int64_t g_debug_key_on_ms;
#endif
int64_t ignition_last_on_ms(void);      /* uptime of the last read that found it on, -1 if none */
float battery_read_voltage(void);
float battery_poll_voltage(void);       /* one conversion from a shut-down INA, left shut down */
/* v5.0p2's BACKUP_PWR signal: 1 high (the backup boost is enabled), 0 low, -1
 * on a board that does not have it or with the pin not read. */
int   backup_pwr_read(void);
bool  battery_on_backup(float v);       /* supply is the inline backup module, not the car */
extern bool backup_woke;                /* this wake found the module taking over: alert without the settle wait */

int  accel_crash_low_power(void);
int  accel_crash_int_enable(int threshold_mg);
int  accel_crash_int_disable(void);
int  accel_read_wake_src(uint8_t *src);
int  accel_read_d6d_src(uint8_t *src);
int  accel_d6d_tamper(uint8_t *src);
int  accel_snapshot_tilt_ref(void);
int  accel_tilt_from_ref_tenths(void);
int  accel_tilt_ref(int mg[3]);         /* the reference; <0 with none */

/* impact forensics from the IMU FIFO ring buffer */
struct accel_impact {
    int peak_mg;          /* peak |a| vector magnitude (mg) */
    int peak_delta_mg;    /* peak | |a| - 1g | — the impact metric */
    int pax, pay, paz;    /* per-axis mg at the peak sample */
    int peak_gyro_dps10;  /* peak |ω| (degrees/sec × 10) */
    int samples;          /* accel samples drained from the ring */
    int over_ms;          /* time with | |a| - 1g | > 250 mg */
    int swing_mg;         /* largest per-axis max - min across the ring */
};
int  accel_fifo_enable(void);
int  accel_fifo_disable(void);
int  accel_fifo_drain_impact(struct accel_impact *out);

#define ACCEL_FIFO_SAMPLE_MS 38
/* Drain the FIFO for the dead reckoning alone (every drain feeds it): a
 * no-op unless the awake configuration is batching the gyro.  Returns the
 * gyro samples read.  Not while an impact is waiting for crash_check(),
 * whose profile is in the FIFO — dr_fifo_service() in main.c minds that. */
int  accel_fifo_service(void);

/* -- dead reckoning across GNSS gaps (src/motion.c) -------------------------
 * The record that ends a gap between fixes carries the motion through it,
 * mv=<gap>:<v0>:<steps>:<end>, and the server fits the path between the
 * two fixes.  See motion.c for the field and why. */
#if IS_ENABLED(CONFIG_APP_DEAD_RECKONING)
void motion_reset(void);
/* A FIFO drain's words, raw: accel at the awake full-scale, gyro at
 * +/-250 dps less `bias`.  `lost` when the FIFO overran since the last. */
void motion_feed(const int16_t (*xl)[3], int nxl,
		 const int16_t (*gy)[3], int ngy,
		 const int bias[3], int64_t now_ms, bool lost);
void motion_note_speed(int kmh);          /* every ECU speed reading */
/* ",mv=..." for the gap from_ms..to_ms (fix epochs, uptime) into out, at
 * most max bytes and not NUL-terminated; 0 when there is no gap worth it,
 * nothing measured across it, it does not fit, or nothing moved (`moving`
 * says the fixes at either end did). */
int  motion_field(char *out, int max, int64_t from_ms, int64_t to_ms,
		  bool moving);
/* Remove every mv= field from the records in buf; returns the new length. */
int  motion_strip(char *buf, int len);
/* A fresh fix: the position past it is run forward from here. */
void motion_note_fix(const struct gnss_fix *fix);
/* Where the vehicle has got to since the fix at fix_ms (or a newer one),
 * by ECU speed and gyro heading; false with nothing to go on or no further
 * than DR_REPORT_MIN_M.  `final` once the key is off: no more ECU readings
 * are coming, so the run goes to now. */
bool motion_position(int64_t fix_ms, bool final, double *lat, double *lon,
		     float *dist_m);
/* main.c: accel_fifo_service() unless an impact is pending or the key is
 * off.  The fix wait ticks it, and collect_data() runs it before a field. */
void dr_fifo_service(void);
#else
static inline void motion_reset(void) { }
static inline void motion_feed(const int16_t (*xl)[3], int nxl,
			       const int16_t (*gy)[3], int ngy,
			       const int bias[3], int64_t now_ms, bool lost) { }
static inline void motion_note_speed(int kmh) { }
static inline int  motion_field(char *out, int max, int64_t from_ms,
				int64_t to_ms, bool moving) { return 0; }
static inline int  motion_strip(char *buf, int len) { return len; }
static inline void motion_note_fix(const struct gnss_fix *fix) { }
static inline bool motion_position(int64_t fix_ms, bool final, double *lat,
				   double *lon, float *dist_m) { return false; }
static inline void dr_fifo_service(void) { }
#endif
/* Bytes of mv= fields in data_current, which the batch's flush threshold
 * leaves out: the motion must never make a batch go early. */
int  data_motion_bytes(void);
/* The drive's run of live fixes is over (sleep): the next fix
 * starts a new one rather than ending a gap from before. */
void data_gap_reset(void);

int  accel_read_baseline(void);
int  accel_confirm_movement(bool (*stop)(void));
int  accel_confirm_peak_mg(void);
void accel_get_movement_info(int *tilt_tenths, int *delta_mg);
int  accel_enable_wake_int(void);
int  accel_disable_wake_int(void);
int  accel_wake_absolute(const int8_t ofs[3], int ths);
int  accel_power_down(void);
void movement_reset(void);

#endif /* APP_H_ */

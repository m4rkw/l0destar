-- l0destar tracking server schema (MySQL / MariaDB).
--
--   mysql -u root -p -e "CREATE DATABASE tracker CHARACTER SET utf8mb4"
--   mysql -u root -p tracker < schema.sql
--
-- Storage note: `log` is the only table that grows without bound.  A device
-- reporting once a minute writes about half a million rows a year, so the
-- indexes below are the ones the read paths actually use and nothing else —
-- every extra index is paid for on every insert, and inserts happen while a
-- device is holding its radio open waiting for the response.

SET NAMES utf8mb4;


-- One row per tracker.
CREATE TABLE `device` (
  `id`            INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `imei`          VARCHAR(16)  NOT NULL,
  `name`          VARCHAR(64)  NOT NULL DEFAULT '',
  `registration`  VARCHAR(32)  DEFAULT NULL COMMENT 'vehicle plate, shown in the UI',

  -- Pre-shared key for the UDP transport: 32 bytes as 64 hex characters.
  -- NULL disables the UDP transport for this device.
  `psk`           CHAR(64)     DEFAULT NULL,
  -- No longer used: replay protection is device_nonce.  Kept so an existing
  -- database needs no destructive migration.
  `last_nonce`    VARBINARY(12) DEFAULT NULL,

  -- Settings the device syncs and applies.
  `int`           INT UNSIGNED NOT NULL DEFAULT 0  COMMENT 'reporting interval, seconds',
  `backup_int`    INT UNSIGNED NOT NULL DEFAULT 0  COMMENT 'reporting interval while the backup module carries the supply, seconds; 0 = the same as int; sent as backup=<n> on every response',
  `movement_alarm` TINYINT(1)  NOT NULL DEFAULT 1  COMMENT 'wake and report on accelerometer trigger',
  -- track_mode is unused: track mode was removed, nothing reads or writes the
  -- column.  It stays so old databases and old tooling keep working.
  `track_mode`    TINYINT(1)   NOT NULL DEFAULT 0  COMMENT 'unused (track mode was removed)',

  -- Update state.  An image that boots but never confirms itself is reverted
  -- by MCUboot; without somewhere to remember that, the server would go on
  -- advertising it and the device would go on downloading it.
  `fw_staged`     VARCHAR(16)  DEFAULT NULL COMMENT 'version the device reported staging, cleared once it is seen running',
  `fw_staged_at`  DATETIME     DEFAULT NULL COMMENT 'when that stage was reported; a different version running after the grace period is a revert',
  `fw_blocked`    VARCHAR(16)  DEFAULT NULL COMMENT 'version withheld from this device after it failed to boot here',
  `fw_fail_count` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'consecutive failed attempts at fw_blocked',

  -- What the device is running, from its newest live record: the version and
  -- the board that build is for.  Every `log` row carries the same two
  -- figures; here they are one lookup away.  Written when either changes,
  -- not on every record (telemetry._note_versions).
  `fw`            VARCHAR(16)  DEFAULT NULL COMMENT 'firmware version the newest live record reported',
  `board`         VARCHAR(32)  DEFAULT NULL COMMENT 'board that build is for (bd=); empty when not known',
  `hw`            VARCHAR(128) DEFAULT NULL COMMENT 'fitted parts the unit last reported (hw=), role:value joined by /; never blanked',

  -- What the unit says it is running (ap=) and the last command(s) it ran
  -- (ak=), with the time; see migrations/2026-11-04_device_applied.sql.
  `ap_int`        INT          DEFAULT NULL,
  `ap_ma`         TINYINT      DEFAULT NULL,
  `ap_backup`     INT          DEFAULT NULL,
  `ap_track`      TINYINT      DEFAULT NULL,  -- unused since track mode was removed
  `ap_at`         DATETIME     DEFAULT NULL,
  `ack_cmd`       VARCHAR(48)  DEFAULT NULL,
  `ack_at`        DATETIME     DEFAULT NULL,

  -- Whether the GNSS receiver's backup supply (V_BCKP) is meant to be on
  -- (1) or dropped (0); NULL until known.  Follows the unit's bk= reports
  -- and the API's switch, whichever is newer (gnss_backup_at), and is sent
  -- back in every reply as gb=.
  `gnss_backup`   TINYINT      DEFAULT NULL,
  `gnss_backup_at` DATETIME    DEFAULT NULL,

  -- The last network scan the unit reported (the netscan command): the raw
  -- cell list, "<mcc>-<mnc>:<tac>:<cell>:<earfcn>:<rsrp dBm>:<rsrq dB x10>"
  -- joined by |, strongest first, and when it arrived.
  `net_scan`      VARCHAR(600) DEFAULT NULL,
  `net_scan_at`   DATETIME     DEFAULT NULL,

  -- A wake figure (wt=) that arrived before the record it belongs to, which
  -- happens whenever the wake's own send failed: that record goes to the
  -- device's backlog and is flushed behind the record describing it.  Held
  -- here until it lands, then written to that row's log.wake_ms.  At most one
  -- per device is ever outstanding -- the device clears its own pending
  -- figure as it emits it.
  `wake_pending_rec_id` INT UNSIGNED DEFAULT NULL COMMENT 'log.rec_id the held figure belongs to',
  `wake_pending_ms`     INT UNSIGNED DEFAULT NULL COMMENT 'that figure, applied when the record arrives',
  `wake_pending_attach_ms` INT UNSIGNED DEFAULT NULL COMMENT 'attach part of the held figure, applied with it',

  -- Settings the server acts on; these never reach the device.
  `alarm`         TINYINT(1)   NOT NULL DEFAULT 0  COMMENT 'notify on ignition on',
  `garage`        TINYINT(1)   NOT NULL DEFAULT 0  COMMENT 'expected to be moved; downgrades alert priority',
  `overnight_alarm` TINYINT(1) NOT NULL DEFAULT 0,
  `overnight_alarm_hour_from` TINYINT UNSIGNED DEFAULT 23,
  `overnight_alarm_hour_to`   TINYINT UNSIGNED DEFAULT 6,

  -- A daily window (whole hours, server local time, may wrap midnight) in
  -- which the unit is told to drop the GNSS backup supply.  Off when
  -- gnss_off_window = 0 or from = to.  Sent in every reply as gw=<from>-<to>
  -- in UTC hours, or gw=off.
  `gnss_off_window`    TINYINT(1)       NOT NULL DEFAULT 0,
  `gnss_off_hour_from` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `gnss_off_hour_to`   TINYINT UNSIGNED NOT NULL DEFAULT 7,

  -- The same for when the unit runs on the backup module.  gnss_bk_window:
  -- 0 = keep the supply on (the default), 1 = drop it in its own window
  -- (gnss_bk_hour_from/to, server local hours, from = to means none), 2 =
  -- follow the regular window above.  Sent in every reply as gx=off,
  -- gx=<from>-<to> (UTC hours) or gx=def.
  `gnss_bk_window`    TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `gnss_bk_hour_from` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `gnss_bk_hour_to`   TINYINT UNSIGNED NOT NULL DEFAULT 7,

  -- Whether the unit's status LEDs may light: 1 = on (the default), 0 = all
  -- dark.  Sent in every reply as le=<0|1>, straight after gw=.
  `leds`               TINYINT(1)       NOT NULL DEFAULT 1,

  -- Shut the unit down until it is reset.  While set, replies carry du=1; the
  -- unit answers F,off, which clears it (one shot).
  `disable_unit`       TINYINT(1)       NOT NULL DEFAULT 0,

  -- Alerts the server raises from the records it stores (never sent to the
  -- unit).  alert_dropout_s: seconds without a record in a drive (ignition on
  -- before and after) that raises a dropout alert, 0 = off, else 5-3600.
  -- alert_reset: alert when a record reports a watchdog or CPU-lockup reset.
  -- The priorities are Pushover's, -2 to 2.
  `alert_dropout_s`        SMALLINT UNSIGNED NOT NULL DEFAULT 30,
  `alert_dropout_priority` TINYINT          NOT NULL DEFAULT 0,
  `alert_reset`            TINYINT(1)       NOT NULL DEFAULT 1,
  `alert_reset_priority`   TINYINT          NOT NULL DEFAULT 0,

  -- The engine-off reporting schedule: JSON list of up to 8 rules {"days":
  -- [0-6, Monday is 0], "from": "HH:MM", "to": "HH:MM", "int": seconds}, server
  -- local time, first match wins (int 0 = no timed reports, else 10-86400).
  -- The interval in every reply is the first rule in force now, else `int`.
  -- NULL = no schedule.  GET /config shows it as isch.
  `interval_schedule`  TEXT             DEFAULT NULL,

  -- Runtime tunables: optional overrides of the values the firmware is built
  -- with (Kconfig).  NULL = no override, the unit keeps its built value.  The
  -- non-NULL ones are sent in every reply as tu=<code>:<value>[;...] (tu=-
  -- when all are NULL), straight after le=.
  -- xtt: APP_TOW_TILT_DEG, degrees, 0-30
  `tow_tilt_deg`          TINYINT DEFAULT NULL,
  -- xpi: APP_PARKED_IMPACT_MG, milli-g, 300-2500
  `parked_impact_mg`      SMALLINT DEFAULT NULL,
  -- xii: APP_IMPACT_IMMEDIATE_MG, milli-g, 0-1200 (0 = never)
  `impact_immediate_mg`   SMALLINT DEFAULT NULL,
  -- xap: APP_ACCEL_ALERT_PRIORITY, -2 to 2
  `accel_alert_priority`  TINYINT DEFAULT NULL,
  -- xab: APP_ACCEL_ALERT_BACKOFF_S, seconds, 0-86400
  `accel_alert_backoff_s` INT DEFAULT NULL,
  -- xoa: APP_OBD_ALERTS, rule list, max 120 chars
  `obd_alerts`            VARCHAR(120) DEFAULT NULL,
  -- xis: APP_IGNITION_ON_SLEEP_INTERVAL, seconds, 10-600
  `ignition_on_sleep_s`   SMALLINT DEFAULT NULL,
  -- xbw: APP_BATTERY_WARNING_MV, mV, 11000-12500
  `battery_warning_mv`    SMALLINT DEFAULT NULL,
  -- xbp: APP_BATTERY_POWEROFF_MV, mV, 10500-12200, below the warning
  `battery_poweroff_mv`   SMALLINT DEFAULT NULL,
  -- xds: APP_DRIVE_STREAM, 0 or 1
  `drive_stream`          TINYINT DEFAULT NULL,
  -- xdi: APP_DRIVE_STREAM_INTERVAL_S, seconds, 0-900 (0 = as fast as possible)
  `drive_stream_interval_s` SMALLINT UNSIGNED DEFAULT NULL,
  -- xim: APP_DRIVE_STREAM_IMU_MS, ms, 0-5000: longest gap between accel/gyro
  -- readings in streamed records (0 = every record)
  `drive_stream_accel_ms` SMALLINT DEFAULT NULL,
  -- xia: APP_DRIVE_STREAM_ACCEL, 0 or 1: accel/gyro in the drive stream at all
  `drive_stream_accel`    TINYINT DEFAULT NULL,
  -- xic: APP_DRIVE_STREAM_IMPACT, 0 or 1: impact capture while xia is 0
  `drive_stream_impact`   TINYINT DEFAULT NULL,
  -- xtp: track_period_ms is unused: track mode was removed.  The column stays
  -- (nothing reads or writes it) so no database needs a destructive migration.
  `track_period_ms`       SMALLINT DEFAULT NULL,
  -- xdd: APP_DATABUF_DRAIN_S, seconds, 1-600
  `databuf_drain_s`       SMALLINT DEFAULT NULL,
  -- xns: APP_NETWORK_SEARCH_TIMEOUT, seconds, 60-86400
  `network_search_s`      INT DEFAULT NULL,
  -- xrp: APP_RESP_POLL_S, seconds, 5-600
  `resp_poll_s`           SMALLINT DEFAULT NULL,
  -- xlw: APP_LED_ACCEL_WAKE, 0 or 1
  `led_accel_wake`        TINYINT DEFAULT NULL,
  -- xwr: APP_WEAK_HOLD_RSRP_DBM, dBm, -140..-100, or 0 for off: hold ordinary
  -- sends while the serving cell's RSRP is at or below this (SNR too, xws)
  `weak_hold_rsrp_dbm`    SMALLINT DEFAULT NULL,
  -- xws: APP_WEAK_HOLD_SNR_DB, dB, -20..5: ... or its SNR is at or below this
  `weak_hold_snr_db`      TINYINT DEFAULT NULL,
  -- xwm: APP_WEAK_HOLD_MAX_S, seconds, 5-600: longest a send is held
  `weak_hold_max_s`       SMALLINT DEFAULT NULL,
  -- xsp: APP_SMART_POWER, 0 or 1: put off costly parked reports
  `smart_power`           TINYINT DEFAULT NULL,
  -- xsr: APP_SMART_POWER_RSRP_DBM, dBm, -140..-90: weak at or below this
  `smart_power_rsrp_dbm`  SMALLINT DEFAULT NULL,
  -- xsb: APP_SMART_POWER_BATTERY_MV, mV, 11000-13000: low at or below this
  `smart_power_battery_mv` SMALLINT DEFAULT NULL,
  -- xsd: APP_SMART_POWER_BATTERY_DROP_MV, mV, 0-1000 (0 = off): report once
  -- the battery has dropped this far since the last report
  `smart_power_battery_drop_mv` SMALLINT DEFAULT NULL,
  -- xsm: APP_SMART_POWER_MAX_DEFER_S, seconds, 0-86400: longest between
  -- parked reports
  `smart_power_max_defer_s` INT DEFAULT NULL,
  -- xlh: APP_LOG_HOLD_RSRP_DBM, dBm, -140..-90, or 0 for off: hold captured
  -- warnings while the RSRP is at or below this
  `log_hold_rsrp_dbm`     SMALLINT DEFAULT NULL,
  -- xe1, xe2: the low-side outputs EXTIO1 and EXTIO2 of a v5.0p2 board, 0 or
  -- 1 (on).  NULL = off
  `extio1`                TINYINT DEFAULT NULL,
  `extio2`                TINYINT DEFAULT NULL,
  -- The values the unit says it is built with (tb=), raw: <code>:<value>[;...]
  -- in the tu= grammar, xoa's commas as '|'.  NULL until it has reported.
  -- GET /config and /devices show them as tunables_built, and the value in
  -- use (override, else built) as tunables.
  `tunables_built`        VARCHAR(400) DEFAULT NULL,

  -- Installation mode (changing the carrier board).  board_config is the
  -- board configured for the unit, set from the API; `board` above is the one
  -- it reports.  While install_mode is set, replies carry
  -- im=<install_seq>:<board_config>; install_status is what the unit last said
  -- of that request (F,im), or 'done', 'cancelling' or 'cancelled', and
  -- install_ack_at when it was last heard from in the mode (NULL once it has
  -- left).  fota_inhibit is fi= from the unit: 1 = its build takes no updates,
  -- NULL = it has not said.
  `board_config`      VARCHAR(32)  DEFAULT NULL,
  `install_mode`      TINYINT(1)   NOT NULL DEFAULT 0,
  `install_seq`       INT UNSIGNED DEFAULT NULL,
  `install_status`    VARCHAR(12)  DEFAULT NULL,
  `install_status_at` DATETIME     DEFAULT NULL,
  `install_ack_at`    DATETIME     DEFAULT NULL,
  `fota_inhibit`      TINYINT(1)   DEFAULT NULL,

  -- Wear of the external flash log (fc=), as last reported.
  `flash_cycles`  INT UNSIGNED  DEFAULT NULL COMMENT 'fc=: erase cycles of the flash log''s most used sector, as last reported',
  `flash_cycles_at` DATETIME   DEFAULT NULL COMMENT 'when flash_cycles was last changed',
  `flash_erases`  INT UNSIGNED  DEFAULT NULL COMMENT 'fe=: sectors of the flash log erased since the chip was new (2016 sectors = one lap = one cycle), as last reported',

  -- OBD PID selection (xop, in tu= like the other tunables): the PIDs the
  -- unit captures, concatenated 2-digit hex in order ('0C050B'); NULL = the
  -- firmware default (0C05: engine speed and coolant temperature).  Up to 12.
  `obd_pids`      VARCHAR(24)  DEFAULT NULL COMMENT 'xop: PIDs captured, concatenated hex in order; NULL = firmware default',
  -- What the car supports, from the unit's scan (osp=): the support bitmaps
  -- as uppercase hex, 8 digits per 32 PIDs from PID 00; NULL = never scanned.
  `obd_supported`    VARCHAR(64) DEFAULT NULL COMMENT 'osp=: supported-PID bitmaps, 8 hex digits per word from PID 00',
  `obd_supported_at` DATETIME    DEFAULT NULL COMMENT 'when obd_supported was last reported',
  -- A scan is wanted (os=1 on every reply): the app asked for one, or the unit
  -- sent OBD values and never a scan.  Cleared when osp= arrives.
  `obd_scan`      TINYINT(1)   NOT NULL DEFAULT 0 COMMENT 'os=: a supported-PID scan is wanted',

  `created_at`    DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (`id`),
  UNIQUE KEY `imei` (`imei`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- Telemetry.  One row per record the device sent.
CREATE TABLE `log` (
  `id`            BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  `device_id`     INT UNSIGNED NOT NULL,
  `ip`            VARCHAR(45)  DEFAULT NULL,

  -- `timestamp` is server arrival time; `gsm_timestamp` is the modem's own
  -- clock with its UTC offset in a separate column.  Both are kept because
  -- they disagree in the cases that matter: a device buffering records while
  -- out of coverage, and a cold boot before the network has supplied a time.
  `timestamp`     DATETIME(6)  NOT NULL,
  `gsm_timestamp` DATETIME(6)  DEFAULT NULL,
  `gsm_timestamp_offset` SMALLINT DEFAULT NULL COMMENT 'quarter-hours east of UTC',

  `latitude`      DECIMAL(10,7) DEFAULT NULL,
  `longitude`     DECIMAL(10,7) DEFAULT NULL,
  `altitude`      DECIMAL(8,2)  DEFAULT NULL COMMENT 'metres',
  `speed`         DECIMAL(6,2)  DEFAULT NULL COMMENT 'mph',
  `heading`       DECIMAL(6,2)  DEFAULT NULL COMMENT 'degrees true',
  `hdop`          DECIMAL(5,2)  DEFAULT NULL,
  `satellites`    TINYINT UNSIGNED DEFAULT NULL,

  `ignition_state` TINYINT(1)  NOT NULL DEFAULT 0,
  `powered_on`    TINYINT(1)   NOT NULL DEFAULT 0 COMMENT 'this row is the ignition-on transition',
  `battery_level` DECIMAL(5,2) DEFAULT NULL COMMENT 'vehicle battery, volts',
  `vsys`          DECIMAL(4,2) DEFAULT NULL COMMENT 'SiP supply rail, volts',

  -- Serving cell.  Sent only when it changes or on the first record after a
  -- wake; the server carries the last known value forward onto every row.
  `mcc`           VARCHAR(4)   DEFAULT NULL,
  `mnc`           VARCHAR(4)   DEFAULT NULL,
  `lac`           VARCHAR(8)   DEFAULT NULL,
  `cid`           VARCHAR(12)  DEFAULT NULL,
  `rat`           VARCHAR(8)   DEFAULT NULL COMMENT 'CATM1 | NBIOT',
  `cell_location` TINYINT(1)   DEFAULT 0 COMMENT 'position is cell-derived, not GNSS',

  -- IMU, raw LSB as the sensor reports them.  Stored unscaled so a change of
  -- full-scale range in firmware does not silently reinterpret old rows.
  `accel_x`       SMALLINT     DEFAULT NULL,
  `accel_y`       SMALLINT     DEFAULT NULL,
  `accel_z`       SMALLINT     DEFAULT NULL,
  `gyro_x`        SMALLINT     DEFAULT NULL,
  `gyro_y`        SMALLINT     DEFAULT NULL,
  `gyro_z`        SMALLINT     DEFAULT NULL,
  `imu_temp`      DECIMAL(5,2) DEFAULT NULL COMMENT 'degrees C',
  `mcu_temp`      DECIMAL(5,2) DEFAULT NULL COMMENT 'degrees C',

  `waketime`      INT UNSIGNED DEFAULT NULL COMMENT 'seconds awake for this send',
  `uptime`        INT UNSIGNED DEFAULT NULL COMMENT 'seconds since boot',
  -- The device's own id for this record (rid= on the wire): consecutive
  -- within a boot, seeded at random at each one, so a gap is a record that
  -- never arrived and no two boots reuse the same ids.
  `rec_id`        INT UNSIGNED DEFAULT NULL COMMENT 'the device''s own id for this record (rid=)',

  -- What the wake that produced this row cost, start to finish: modem
  -- bring-up, registration, fix, send, and -- on a wake that never
  -- registered -- the whole search window before it gave up.  Reported on a
  -- LATER record as wt=<rec_id>:<ms>, because a wake cannot measure itself,
  -- and written back here against the rec_id it names.  It names the record
  -- rather than meaning "the one before" because arrival order does not
  -- identify it: a wake whose own send failed leaves its record in the
  -- device's backlog, flushed behind the record describing it.  NULL where
  -- none was reported -- every ignition-on record, the first after a boot,
  -- and any row whose figure was lost.  Despite the name, `waketime` above
  -- is seconds of uptime and is unrelated.
  `wake_ms`       INT UNSIGNED DEFAULT NULL COMMENT 'ms awake to complete this send, reported on a later record',

  -- How much of wake_ms went on the LTE attach.  A wake is dominated by it:
  -- measured across six wakes on 2026-09-23 the send was uniformly 0.5-0.7 s
  -- from record build to server store, while the wakes ran 3.9-44.6 s on the
  -- same cell with no GPS involved.  Timed on the device from CFUN=1 to the
  -- registration event, not from the 1 Hz poll, which rounds every attach up
  -- to a whole second.  0 = the modem was already registered and the wake
  -- paid no attach; NULL = none was measured.
  `attach_ms`     INT UNSIGNED DEFAULT NULL COMMENT 'ms of wake_ms spent on the LTE attach; 0 = already registered',

  -- Serving-cell signal quality at the time (AT%XMONITOR).  LTE-M raises its
  -- repetition count as coverage worsens, so the same procedure on the same
  -- cell takes several times longer at a lower RSRP -- these are what make
  -- that testable rather than assumed.  Deliberately NOT carried forward
  -- between rows, unlike the cell identity above: signal moves continuously,
  -- so a copied value would read as a measurement that was never taken.
  -- NULL means "not measured on this record".
  `rsrp`          SMALLINT     DEFAULT NULL COMMENT 'serving cell RSRP in dBm, -140..-44',
  `snr`           SMALLINT     DEFAULT NULL COMMENT 'serving cell SNR in dB, -24..+24',
  `band`          TINYINT UNSIGNED DEFAULT NULL COMMENT 'LTE band in use',

  -- One connection evaluation's worth, alongside the reading above.  RSRP
  -- says how strong the signal arrived; `pathloss` says how much was lost
  -- getting here, normalised against what the cell says it transmits -- so
  -- unlike RSRP it compares across cells and distances, and excess
  -- attenuation in the antenna path shows up in it directly.  `ce_level`
  -- above 0 means LTE-M is using repetitions, which is what makes the same
  -- attach take 40 s on a cell that answers in 2 s at good signal.
  -- Absent whenever the modem refuses an evaluation -- "radio busy" is what
  -- a drive with GNSS running usually answers -- so these are sparser than
  -- rsrp/snr/band, and NULL means only that none ran.
  `pathloss`      SMALLINT     DEFAULT NULL COMMENT 'downlink path loss in dB',
  `rsrq`          DECIMAL(4,1) DEFAULT NULL COMMENT 'reference signal received quality, dB',
  `ce_level`      TINYINT      DEFAULT NULL COMMENT 'LTE-M coverage enhancement level; >0 means repetitions',
  `tx_rep`        SMALLINT     DEFAULT NULL COMMENT 'estimated transmit repetitions',
  `dead_reckoning` TINYINT(1)  DEFAULT NULL,
  -- The motion through the gap since the device's previous record (mv=): the
  -- ECU's speed and the gyro's heading change for each second GNSS could not
  -- see.  Stored as sent and turned into a path only when a journey is drawn
  -- (tracker/deadreckon.py), so a better fit applies to every journey.
  `motion`        VARCHAR(255) DEFAULT NULL COMMENT 'mv=: <gap ds>:<v0 km/h>:<steps>:<end>, see deadreckon.py',
  -- 1 where the record waited in the unit's external flash (fl=1) before it
  -- was sent; NULL for every other record.
  `flash`         TINYINT(1)   DEFAULT NULL COMMENT 'fl=1: the record was buffered in the external flash',

  `fw`            VARCHAR(16)  DEFAULT NULL COMMENT 'running firmware version, carried forward',
  `board`         VARCHAR(32)  DEFAULT NULL COMMENT 'board the running build is for (bd=), carried forward while fw is the same',
  `dbg`          VARCHAR(255) DEFAULT NULL COMMENT 'debug counters, only after a fault',
  -- Every sticky RESETREAS bit the firmware saw, joined with '+', not a
  -- single cause: "pin+sw+dbg+lockup" is one value.  The firmware formats
  -- it into a 40-byte buffer, so 39 chars is the ceiling; do not narrow.
  `rst`           VARCHAR(64)  DEFAULT NULL COMMENT 'reset cause(s), + joined, only after a reset',

  -- OBD-II over the K wire.  Only on vehicles with a K interface and only
  -- for the PIDs the ECU supports, so every column is independently NULL and
  -- nothing is carried forward.  Scaled on receipt; see OBD_FIELDS.
  `obd_rpm`         SMALLINT UNSIGNED DEFAULT NULL,
  `obd_rpm_min`     SMALLINT UNSIGNED DEFAULT NULL COMMENT 'over the reporting cycle',
  `obd_rpm_max`     SMALLINT UNSIGNED DEFAULT NULL,
  `obd_rpm_avg`     SMALLINT UNSIGNED DEFAULT NULL,
  `obd_speed`       DECIMAL(6,2) DEFAULT NULL COMMENT 'mph, from the ECU',
  `obd_coolant`     SMALLINT     DEFAULT NULL COMMENT 'degrees C',
  `obd_intake`      SMALLINT     DEFAULT NULL COMMENT 'degrees C',
  `obd_load`        DECIMAL(5,1) DEFAULT NULL COMMENT 'percent',
  `obd_throttle`    DECIMAL(5,1) DEFAULT NULL COMMENT 'percent',
  `obd_maf`         DECIMAL(7,2) DEFAULT NULL COMMENT 'g/s',
  `obd_timing`      DECIMAL(5,1) DEFAULT NULL COMMENT 'degrees advance',
  `obd_stft`        DECIMAL(5,1) DEFAULT NULL COMMENT 'short-term fuel trim, percent',
  `obd_ltft`        DECIMAL(5,1) DEFAULT NULL COMMENT 'long-term fuel trim, percent',
  `obd_fuel_status` SMALLINT UNSIGNED DEFAULT NULL COMMENT 'raw PID 03 bitmap',
  `obd_mil`         TINYINT(1)   DEFAULT NULL,
  `obd_dtc_count`   TINYINT UNSIGNED DEFAULT NULL COMMENT 'stored codes',
  -- The other PIDs the unit was asked to capture (o<2hex>=), by catalogue
  -- unit, JSON {"0B": 95.0}; NULL when the record has none.
  `obd_extra`       TEXT         DEFAULT NULL COMMENT 'JSON of PID -> value for PIDs without a column of their own',

  -- What the interface shows: the ECU's road speed when reported, else GNSS.
  `combined_speed`  DECIMAL(6,2) DEFAULT NULL COMMENT 'mph',

  -- Track mode was removed from the firmware and server, but a unit still on
  -- an old image sends tm=1 and acc=<burst> in records built in it; both are
  -- still stored so history and old units keep working.
  `track_mode`      TINYINT(1)   DEFAULT NULL COMMENT 'old units: 1 when built in the removed track mode (tm=1)',
  `imu_burst`       TEXT         DEFAULT NULL COMMENT 'acc=: ax/ay/az/gx/gy/gz per sample at 26 Hz, samples joined by :',

  PRIMARY KEY (`id`),
  -- The read paths are "rows after an id for a device" and "rows between two
  -- ids for a device", served by the first index, and "the device's newest
  -- row by its own clock" (tracker/web/devices.py latest_log), served by the
  -- second — without it that is a sort of the device's whole history on
  -- every map load.
  KEY `device_id` (`device_id`, `id`),
  KEY `device_time` (`device_id`, `gsm_timestamp`),
  -- Writing a wake figure back to the record it names is a lookup on this,
  -- not a scan of the device's history on every wake.
  KEY `device_rec` (`device_id`, `rec_id`),
  CONSTRAINT `log_device` FOREIGN KEY (`device_id`) REFERENCES `device` (`id`)
    ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- Stored fault codes as the ECU reports them over the K wire.  Rows are never
-- deleted: a code that goes away is marked inactive with the time it cleared,
-- so the table is a history of when each fault appeared and disappeared.
CREATE TABLE `dtc` (
  `id`            BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  `device_id`     INT UNSIGNED NOT NULL,
  `code`          CHAR(5)      NOT NULL COMMENT 'P0133 etc.',
  `raised_at`     DATETIME(6)  NOT NULL,
  `cleared_at`    DATETIME(6)  DEFAULT NULL,
  `active`        TINYINT(1)   NOT NULL DEFAULT 1,
  PRIMARY KEY (`id`),
  KEY `device_active` (`device_id`, `active`),
  CONSTRAINT `dtc_device` FOREIGN KEY (`device_id`) REFERENCES `device` (`id`)
    ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- Ignition-on to ignition-off, with the log id range it covers.
CREATE TABLE `journey` (
  `id`            BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  `device_id`     INT UNSIGNED NOT NULL,
  `start_time`    DATETIME(6)  NOT NULL,
  `end_time`      DATETIME(6)  DEFAULT NULL COMMENT 'NULL while the journey is in progress',
  `start_log_id`  BIGINT UNSIGNED DEFAULT NULL,
  `end_log_id`    BIGINT UNSIGNED DEFAULT NULL,
  `from_latitude`  DECIMAL(10,7) DEFAULT NULL,
  `from_longitude` DECIMAL(10,7) DEFAULT NULL,
  `to_latitude`    DECIMAL(10,7) DEFAULT NULL,
  `to_longitude`   DECIMAL(10,7) DEFAULT NULL,
  `miles`         DECIMAL(8,2) DEFAULT NULL,
  -- Optional human place names.  Nothing in this repository fills them in;
  -- they are here for a deployment that wants to run its own geocoder.
  `from_place`    VARCHAR(128) DEFAULT NULL,
  `to_place`      VARCHAR(128) DEFAULT NULL,
  PRIMARY KEY (`id`),
  KEY `device_start` (`device_id`, `start_time`),
  CONSTRAINT `journey_device` FOREIGN KEY (`device_id`) REFERENCES `device` (`id`)
    ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- Every nonce each device has used in the last 30 days.  The primary key turns a
-- second use into a failed insert, so a replayed datagram is refused even after
-- a restart.  The UDP listener deletes rows older than that.
CREATE TABLE `device_nonce` (
  `device_id`     INT UNSIGNED NOT NULL,
  `nonce`         BINARY(12)   NOT NULL,
  `seen_at`       INT UNSIGNED NOT NULL COMMENT 'unix time',
  PRIMARY KEY (`device_id`, `nonce`),
  KEY `seen_at` (`seen_at`),
  CONSTRAINT `device_nonce_device` FOREIGN KEY (`device_id`) REFERENCES `device` (`id`)
    ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- AssistNow orbit assistance for devices with an external GNSS receiver: the
-- receiver's registration with u-blox's service and the last download of orbits,
-- served to the device over the TLS listener.  See tracker/assistnow.py.
CREATE TABLE `device_assist` (
  `device_id`     INT UNSIGNED NOT NULL,
  `uniqid`        CHAR(12)     DEFAULT NULL COMMENT 'the receiver chip id (6 bytes, hex) this registered with',
  `chipcode`      VARCHAR(255) DEFAULT NULL COMMENT 'u-blox credential for that receiver; a secret',
  `service_url`   VARCHAR(255) DEFAULT NULL COMMENT 'where u-blox said to fetch orbits from',
  `registered_at` DATETIME     DEFAULT NULL,
  `fetched_at`    DATETIME     DEFAULT NULL COMMENT 'when `blob` was downloaded',
  `blob_until`    DATE         DEFAULT NULL COMMENT 'last day the orbits in `blob` are stamped for',
  `blob_days`     TINYINT UNSIGNED DEFAULT NULL COMMENT 'days of orbits asked for',
  `next_try_at`   DATETIME     DEFAULT NULL COMMENT 'no download attempts before this (back-off, usage limit)',
  `last_error`    VARCHAR(255) DEFAULT NULL,
  `blob`          MEDIUMBLOB   DEFAULT NULL COMMENT 'the service response as received: UBX-MGA messages',
  PRIMARY KEY (`device_id`),
  CONSTRAINT `device_assist_device` FOREIGN KEY (`device_id`) REFERENCES `device` (`id`)
    ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- Commands waiting for a device to check in.  Rows are deleted as they are
-- handed over, so delivery is at-most-once: a command lost to a dropped reply
-- is re-queued by whoever issued it, which is safer than replaying a
-- `poweroff` after the operator has changed their mind.
CREATE TABLE `command` (
  `id`            BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  `device_id`     INT UNSIGNED NOT NULL,
  `timestamp`     DATETIME(6)  NOT NULL,
  `command`       VARCHAR(255) NOT NULL,
  PRIMARY KEY (`id`),
  KEY `device_id` (`device_id`),
  CONSTRAINT `command_device` FOREIGN KEY (`device_id`) REFERENCES `device` (`id`)
    ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- MCC/MNC to carrier name, for showing which network a device was on.
-- Optional: an empty table just means no operator name in the UI.
CREATE TABLE `plmn` (
  `mcc`           VARCHAR(4)   NOT NULL,
  `mnc`           VARCHAR(4)   NOT NULL,
  `operator`      VARCHAR(64)  NOT NULL,
  `country`       VARCHAR(64)  DEFAULT NULL,
  PRIMARY KEY (`mcc`, `mnc`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- -- accounts ---------------------------------------------------------------
-- Passkeys only; there is no password column anywhere by design.

CREATE TABLE `user` (
  `id`            INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `username`      VARCHAR(64)  NOT NULL,
  `user_id`       VARCHAR(255) NOT NULL COMMENT 'WebAuthn credential id',
  `credential`    TEXT         NOT NULL COMMENT 'JSON: credential_id, public_key, sign_count',
  `failed_login_count` INT UNSIGNED NOT NULL DEFAULT 0,
  `locked`        TINYINT(1)   NOT NULL DEFAULT 0,
  `created_at`    DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (`id`),
  UNIQUE KEY `username` (`username`),
  KEY `user_id` (`user_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- Single-use enrolment invitations minted by tools/regtoken.py.
CREATE TABLE `registration` (
  `id`            INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `username`      VARCHAR(64)  NOT NULL,
  `token`         CHAR(64)     NOT NULL,
  `timestamp`     INT UNSIGNED NOT NULL,
  PRIMARY KEY (`id`),
  KEY `username_token` (`username`, `token`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- In-flight WebAuthn challenges.  Both tables are scratch space; nothing is
-- lost by truncating them.
CREATE TABLE `regoptions` (
  `session_id`    CHAR(36)     NOT NULL,
  `regoptions`    TEXT         NOT NULL,
  `timestamp`     INT UNSIGNED NOT NULL,
  PRIMARY KEY (`session_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE `authoptions` (
  `id`            INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `user_id`       VARCHAR(255) NOT NULL,
  `session_id`    CHAR(36)     NOT NULL,
  `authoptions`   TEXT         NOT NULL COMMENT 'base64 challenge',
  `timestamp`     INT UNSIGNED NOT NULL,
  -- The challenge is bound to the user agent and IP that requested it, so one
  -- intercepted in flight cannot be completed from somewhere else.
  `useragent`     VARCHAR(255) NOT NULL DEFAULT '',
  `ipaddr`        VARCHAR(45)  NOT NULL DEFAULT '',
  PRIMARY KEY (`id`),
  UNIQUE KEY `session_id` (`session_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE `authoptions_ip` (
  `ip`            VARCHAR(45)  NOT NULL,
  `count`         INT UNSIGNED NOT NULL DEFAULT 0,
  `last_request_timestamp` INT UNSIGNED NOT NULL,
  PRIMARY KEY (`ip`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;


-- Bearer tokens for the automation API.  Opaque and unscoped: anything
-- holding one can queue a command, so treat one as console-equivalent.
CREATE TABLE `api_token` (
  `id`            INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `name`          VARCHAR(64)  NOT NULL,
  `token`         VARCHAR(128) NOT NULL,
  `created_at`    INT UNSIGNED NOT NULL,
  PRIMARY KEY (`id`),
  UNIQUE KEY `token` (`token`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- The newest answer to each reporting command (selftest, status, gnssstat,
-- backlog, logdump), one row per device and name: the text the unit sent in
-- its "F,rep,<name>,<text>" line and when it arrived.
CREATE TABLE IF NOT EXISTS `device_report` (
  `device_id` INT          NOT NULL,
  `name`      VARCHAR(16)  NOT NULL,
  `text`      VARCHAR(600) NOT NULL,
  `at`        DATETIME     NOT NULL,
  PRIMARY KEY (`device_id`, `name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- The device event log, read back by GET /api/1.0/devices/events: a line for
-- each thing that happened to a unit (ignition, firmware, commands, reboots,
-- settings, results).  `ref` keys an event derived from a stored record, so it
-- is recorded once however often the record is looked at.
CREATE TABLE IF NOT EXISTS `device_event` (
  `id`        INT          NOT NULL AUTO_INCREMENT,
  `device_id` INT          NOT NULL,
  `at`        DATETIME     NOT NULL,
  `type`      VARCHAR(16)  NOT NULL,
  `text`      VARCHAR(200) NOT NULL,
  `ref`       VARCHAR(96)  DEFAULT NULL,
  PRIMARY KEY (`id`),
  UNIQUE KEY `device_ref` (`device_id`, `ref`),
  KEY `device_at` (`device_id`, `at`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

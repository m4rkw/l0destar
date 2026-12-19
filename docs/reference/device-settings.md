# Device settings and commands

The tracker takes its settings from the server on every reply it reads, runs the commands queued for it, and reports some of its state back. This page is the reference for that runtime interface. Build-time options are in [Firmware build options](firmware.md), and the battery cost of the engine-off interval is covered in [Deployment configuration](../deployment/configuration.md).

## How a reply reaches the device

The server answers every datagram it accepts with a single line:

```text
1,<int>,<ma>[,<commands>][,backup=<seconds>][,fota=<version>]
```

| Part | Meaning |
|---|---|
| `1` | Acknowledgement |
| `<int>` | The device's engine-off interval, from the server |
| `<ma>` | The device's movement alarm flag, from the server |
| `<commands>` | Every command queued for the device, comma-separated; they leave the queue as they are sent |
| `backup=<seconds>` | The device's backup interval, on every reply: the timed-report interval while the inline battery backup module is carrying the tracker, `0` for "the same as `<int>`" |
| `fota=<version>` | The newest build published for this device, when there is one that has not been withheld after a failed update |

When the tracker reads a reply it:

1. applies `<int>` and `<ma>` - unless it has changed them itself since its last record, in which case it sends its own values (`int=<n>;ma=<n>`) with its next record and the server adopts them;
2. applies `backup=` as it reads it, and takes it out of what follows: it is a setting, not a command, and unlike `<int>` the tracker never reports it back, because nothing on the tracker changes it;
3. acts on everything else after `<ma>`: the queued commands, and the update advert (`fota=`).

It reads at most 127 characters after `<ma>`, so do not queue more than a few commands at once.

Settings live in the tracker's RAM. After a restart, until the first reply arrives, it uses:

- an engine-off interval of 900 seconds, so that one lost reply cannot leave a parked unit silent;
- no backup interval (`CONFIG_APP_BACKUP_LOOP_INTERVAL`, 0 by default), so the engine-off interval applies on backup power too;
- the movement alarm flag from `CONFIG_APP_MOVEMENT_ALARM` (off by default);

## Settings

| Setting | Reply field | Server column | New device | Meaning |
|---|---|---|---|---|
| Engine-off interval | `<int>` | `device.int` | `0` | Seconds between timed reports while parked; `0` means none |
| Reporting schedule | `<int>` | `device.interval_schedule` | none | Optional JSON rules that make the engine-off interval depend on the time of day and the day of the week; no schedule means `device.int` always applies. Set with `isch` in `POST /api/1.0/config` or `interval_schedule=<json>`; see [Reporting schedule](#reporting-schedule) |
| Backup interval | `backup=` | `device.backup_int` | `0` | Seconds between timed reports while the backup supply (the inline module, or the one on a v5.0p2 board) is carrying the tracker; `0` means the engine-off interval applies then too. Set with `backup_interval=<seconds>` or `backup` in `POST /api/1.0/config`; see [Reporting interval on backup power](../deployment/configuration.md#reporting-interval-on-backup-power) |
| Movement alarm | `<ma>` | `device.movement_alarm` | `1` | Stored, synced and reported, but not acted on by firmware 0.4.x |
| Device LEDs | `le=` | `device.leds` | `1` | `1` lets the status LEDs light, `0` keeps them all dark. Sent on every reply straight after `gw=`; set with `leds=<0\|1>` or `le` in `POST /api/1.0/config` |
| Disable unit | `du=1` | `device.disable_unit` | `0` | Shuts the unit down (everything off, nRF System OFF, no wake source) until a reset; it confirms with `F,off`, which clears the flag. Set with `disable_unit=1` or `du` in `POST /api/1.0/config` |
| Dropout alert | none (server only) | `device.alert_dropout_s`, `alert_dropout_priority` | `30`, `0` | A Pushover alert when a record in a drive (ignition on in it and in the one before) comes more than this many seconds after the previous one: `<name> dropout: <N> s without data (HH:MM:SS-HH:MM:SS)`. `0` turns it off, otherwise 5-3600. At most one alert per device per 10 minutes, but every dropout is in the event log. Priority is Pushover's, -2 to 2. Set with `alert_dropout_s=<s>` / `alert_dropout_priority=<n>` (`default` restores) or the same names in `POST /api/1.0/config` |
| Watchdog reset alert | none (server only) | `device.alert_reset`, `alert_reset_priority` | `1`, `0` | A Pushover alert when a record reports a watchdog or CPU-lockup reset (`rst=` containing `wdt` or `lockup`, not plain `sw` or `pin`): `<name> reset: watchdog`, with `, <N> s without data` when the previous record was in the same drive. A reset record raises this alert only, never a dropout alert too. Set with `alert_reset=<0\|1>` / `alert_reset_priority=<n>` or the same names in `POST /api/1.0/config` |
| Runtime tunables | `tu=` | 30 nullable `device` columns, [below](#runtime-tunables) | NULL | Optional overrides of values the firmware is built with. NULL means no override: the unit keeps the value it was built with. Sent on every reply straight after `le=` as `tu=<code>:<value>[;...]` (`tu=-` when none is set) |
| Update advert | `fota=` | per-device manifest | - | See [OTA updates](../board-setup/ota-updates.md) |

- A timed report while parked sends the last known position. GNSS is only started for it when movement has been detected since the previous one, or when the tracker has had no fix since it started. Ignition, movement, impact and tilt wake the tracker whatever the interval is.
- Movement, impact and tilt alerts are raised whatever the movement alarm flag says. Use the priority settings in [Configure alerts](../deployment/alerts.md) to quieten them.

### Reporting schedule

The tracker sleeps for the interval it was last told, so the server can vary the engine-off interval through the day: every reply carries the interval that applies at that moment, and `device.int` is used only where no rule matches. For example, an hour overnight and 15 minutes at other times on weekdays, and every two hours at weekends:

```json
{"imei": "355025936386877", "isch": [
  {"days": [0, 1, 2, 3, 4], "from": "22:00", "to": "06:00", "int": 3600},
  {"days": [5, 6], "from": "00:00", "to": "00:00", "int": 7200}
]}
```

with `int` set to 900 for the rest. Post it to `POST /api/1.0/config`; `{"isch": null}` or `[]` clears it, and `GET /api/1.0/config` returns it as `isch` together with `interval_now`, the interval the server would send at that moment.

- A schedule has up to 8 rules and at most 600 characters of JSON. Each rule has `days` (a non-empty list of unique weekday numbers, Monday 0 to Sunday 6), `from` and `to` (`HH:MM`, server local time, Europe/London) and `int` (seconds: `0` for no timed reports, or 10 to 86400; 1 to 9 is refused, as for `int=`). A bad schedule is refused with a 400 and a message saying which rule.
- `to` is exclusive. A rule whose `from` is later than `to` runs across midnight and belongs to the day it starts: `[4]`, 22:00 to 06:00 covers Friday night until Saturday 06:00. `from` equal to `to` is the whole day.
- The first matching rule wins; a time that matches none gets `device.int`.
- A long sleep never carries across into a shorter interval: if the next period has a shorter interval (not 0) and starts sooner than the current interval would end, the reply carries the time left to that boundary (at least 10 seconds, plus 5 seconds so the wake lands inside the new period). A period of `0` counts as unbounded, so a unit in a no-reports period is woken at the start of the next one that has timed reports.
- It replaces only the engine-off interval. The backup interval (`backup=`) is untouched. While a schedule is set, the interval a unit reports back (`int=` in its records) is not copied to `device.int`, and the `applied` interval shown for the unit is the one it was last sent, which can differ from `int`. Compare it with `interval_now`.
- The same value is accepted by `command.py <imei> 'interval_schedule=<json>'` and `POST /api/1.0/command`, with `|` in place of each comma (a comma ends a command); `interval_schedule=default` clears it. The device's event log shows `Report schedule set (N rules)` and `Report schedule cleared`.

## When the device reads a reply

A queued command waits until the tracker next reads a reply.

| Tracker state | Reads a reply | A command waits up to |
|---|---|---|
| Driving | At ignition changes, while the vehicle is reported stationary, and at least every `APP_RESP_POLL_S` (30 seconds) | about 30 seconds |
| Ignition on, engine off | Every `APP_IGNITION_ON_SLEEP_INTERVAL` (60 seconds) | about 60 seconds |
| Parked, interval above 0 | On every timed report | the interval |
| Parked, interval 0 | Not until the ignition comes on, or a timed report scheduled after movement | the next drive |

After a movement alert on a unit whose interval is 0 or longer than four hours, the tracker schedules a single timed report four hours later, with GNSS; the reply to that report puts the server's interval back. On backup power the interval that counts is the backup interval, when there is one: if it is longer than four hours the countdown is cut to four hours, once, and the setting is left alone.

While the backup module is carrying the tracker, "the interval" in the table above is the backup interval when one is set, and a parked unit with an engine-off interval of 0 still reads a reply at each of those timed reports.

## Commands

Queue commands from the server with `tools/command.py`, or with `POST /api/1.0/command` and a bearer token (see [Web interface and API](../board-setup/web-interface.md)). Several commands in one call are joined with commas and delivered in the same reply.

```sh
# on the server
sudo docker exec l0destar python tools/command.py 350000000000000 locate
```

```sh
curl -X POST https://tracker.example.com/api/1.0/command \
  -H 'Authorization: Bearer <token>' \
  -H 'Content-Type: application/json' \
  -d '{"imei": "350000000000000", "command": "locate"}'
```

A request to queue a command must name the device, with `imei`, `device_id` or an `X-Imei` header.

### Commands the tracker runs

| Command | What the tracker does | Alert it sends back |
|---|---|---|
| `int=<seconds>` | Sets the engine-off interval. `0` stops timed reports; 1 to 9 become 10. Reported back with the next record. | `engine-off interval changed; <old> -> <new>` |
| `movealarm=0`, `movealarm=1` | Sets the movement alarm flag, which firmware 0.4.x does not act on. Reported back with the next record. | `movement alarm OFF`, `movement alarm ON` |
| `movereset` | Resets the movement alert back-off, and restores the engine-off interval the tracker had when it last went to sleep; the next reply from the server replaces it with the server's value. | `movement alarm reset` |
| `locate` | Reports the last known position; no new fix is taken. | `google: <lat>,<lon>` |
| `locatenow` | Builds and sends a record first, then reports the position. While driving that is a fresh fix; on a parked unit's timed report it is the last known position. | `google: <lat>,<lon>` |
| `tomtom`, `tomtomnow` | As `locate` and `locatenow`, with a TomTom link. | `tomtom: <lat>,<lon>` |
| `config` | Reports its firmware version and board, settings, battery, ignition and uptime. | `fw=<version> board=<id> int=<n> ma=<n> tm=<n> backup=<n> bat=<volts>V ign=<on or off> up=<seconds>s` |
| `fota` | Checks for an update at once, or once the engine stops if it is running, ignoring the retry holdoff and clearing any version it had given up on. | `fota: check queued`, or `fota: updates inhibited` on a unit built with `CONFIG_APP_FOTA_INHIBIT` |
| `reboot` | Restarts the next time its main loop runs: straight away while driving, at engine start or key-off when the ignition is on with the engine off, and at the next ignition-on for a parked unit. | `rebooting` |
| `fota=<version>` | Sent by the server on every reply while a build is published for the device and not withheld. The tracker compares it with its own version and downloads only a newer one. | None; see the `fota:` alerts |

- The tracker finds each command by its name anywhere in the reply, so the order does not matter and a command runs at most once per reply.
- Positions in `google:` and `tomtom:` replies arrive as tappable links in Pushover.
- There is no `poweroff` command in firmware 0.4.x.

### Delivery

- Delivery is at most once. Commands leave the queue when they are put into a reply, so if the tracker misses that reply the command is lost. Look for the alert it sends back, and queue the command again if none arrives.
- Queuing a command removes queued commands with the same name; `locate` and `locatenow` replace each other, as do `tomtom` and `tomtomnow`. Commands queued in one call are stored together, and removed together when a later command replaces any one of them.

### Settings the server keeps

These are accepted by `command.py` and `POST /api/1.0/command` in the same way as commands, but they are written to the device's row straight away and never sent to the tracker.

| Setting | Column | New device | Effect |
|---|---|---|---|
| `alarm=0`, `alarm=1` | `alarm` | 0 | Notify when the ignition comes on |
| `garage=0`, `garage=1` | `garage` | 0 | Demote priority 2 alerts to 0, and leave the device out of home check notifications |
| `overnightalarm=0`, `overnightalarm=1` | `overnight_alarm` | 0 | Notify when the ignition comes on inside the overnight window |
| `overnight_alarm_hour_from=<hour>` | `overnight_alarm_hour_from` | 23 | First hour of the window (0-23), in the server's local time |
| `overnight_alarm_hour_to=<hour>` | `overnight_alarm_hour_to` | 6 | Hour the window ends (0-23); the window runs up to the start of this hour |

Values must be whole numbers. The alerts themselves are described in [Configure alerts](../deployment/alerts.md).

`board_config=<id>` and `install_mode=0|1` are server settings too; see [Installation mode](#installation-mode).

### fota-retry

`command.py <imei> fota-retry` is handled by the tool rather than the tracker. It clears the version the server is withholding from that device after a failed update, then queues `fota` so the tracker checks again.

## The config endpoint

`GET /api/1.0/config` and `POST /api/1.0/config` read and write the same settings directly, with a bearer token. The fields use short names:

| Field | Column |
|---|---|
| `int` | `int` |
| `backup` | `backup_int` |
| `ma` | `movement_alarm` |
| `al` | `alarm` |
| `ga` | `garage` |
| `oa` | `overnight_alarm` |
| `oaf` | `overnight_alarm_hour_from` |
| `oat` | `overnight_alarm_hour_to` |
| `gw` | `gnss_off_window` |
| `gwf` | `gnss_off_hour_from` |
| `gwt` | `gnss_off_hour_to` |
| `gwb` | `gnss_bk_window` (0 keep the GNSS backup supply on while on backup power, 1 own window, 2 follow the regular window) |
| `gwbf` | `gnss_bk_hour_from` |
| `gwbt` | `gnss_bk_hour_to` |
| `le` | `leds` |
| `du` | `disable_unit` |
| `isch` | `interval_schedule` (a list of rules or `null`, not a number; see [Reporting schedule](#reporting-schedule)) |
| `xtt` | `tow_tilt_deg` |
| `xpi` | `parked_impact_mg` |
| `xii` | `impact_immediate_mg` |
| `xap` | `accel_alert_priority` |
| `xab` | `accel_alert_backoff_s` |
| `xoa` | `obd_alerts` |
| `xop` | `obd_pids` (also accepted as `obd_pids`, a list or comma-separated string; see [OBD PIDs](#obd-pids)) |
| `xis` | `ignition_on_sleep_s` |
| `xbw` | `battery_warning_mv` |
| `xbp` | `battery_poweroff_mv` |
| `xds` | `drive_stream` |
| `xdi` | `drive_stream_interval_s` |
| `xim` | `drive_stream_accel_ms` |
| `xia` | `drive_stream_accel` |
| `xic` | `drive_stream_impact` |
| `xdd` | `databuf_drain_s` |
| `xns` | `network_search_s` |
| `xrp` | `resp_poll_s` |
| `xlw` | `led_accel_wake` |
| `xwr` | `weak_hold_rsrp_dbm` |
| `xws` | `weak_hold_snr_db` |
| `xwm` | `weak_hold_max_s` |
| `xsp` | `smart_power` |
| `xsr` | `smart_power_rsrp_dbm` |
| `xsb` | `smart_power_battery_mv` |
| `xsd` | `smart_power_battery_drop_mv` |
| `xsm` | `smart_power_max_defer_s` |
| `xlh` | `log_hold_rsrp_dbm` |
| `xe1` | `extio1` |
| `xe2` | `extio2` |
| `board_config` | `board_config` (text or `null`; see [Installation mode](#installation-mode)) |
| `install_mode` | `install_mode` (`true` or `false`) |

A `POST` must name the device, and every value must be an integer (the runtime tunables below can also be `null`, `xoa` is text, and the last two are as noted):

```sh
curl -X POST https://tracker.example.com/api/1.0/config \
  -H 'Authorization: Bearer <token>' \
  -H 'Content-Type: application/json' \
  -d '{"imei": "350000000000000", "int": 3600}'
```

Unlike the `int=` command, writing `int` here changes the server's value directly. The tracker adopts it from its next reply without sending an alert, and values from 1 to 9 are not raised to 10.

## Installation mode

For changing a unit's carrier board. The server keeps two board ids for each device: `board`, the one the unit reports, and `board_config`, the one configured for it. Ids look like `v5.0p2+can+kline`.

| Field in `/config` and `/devices` | Written by | Meaning |
|---|---|---|
| `board` | the unit | The board its running firmware is built for (read only) |
| `board_config` | `/config`, or the `board_config=<id>` command (`default` clears it) | The board configured for the unit, whose firmware an installation fetches. A change turns installation mode on, unless it is a change to the reported board or the unit takes no updates. It cannot be cleared while the mode is on |
| `install_mode` | `/config`, or `install_mode=0` / `1`; cleared by the server when the installation completes or the hour runs out | Whether the mode is on. Turning it on needs `board_config` in the same request (the current board if it stays), or the request is refused |
| `install_image` | the server (read only) | The version published to this device for `board_config`, or `null` if there is none it can be given |
| `install_status`, `install_status_at` | the server, from what the unit reports | `pending`, `wait`, `update`, `noimage`, `blocked`, `failed`, `inhibit`, `error`, `done`, `expired`, `cancelling`, `cancelled` |
| `fota_inhibit` | the unit (`fi=`) | `true` for a build with `CONFIG_APP_FOTA_INHIBIT` (or without FOTA); `null` from firmware that does not say |

A procedure:

1. Publish firmware for the new board (see [OTA updates](../board-setup/ota-updates.md#changing-a-units-carrier-board)).
2. Set `board_config`, which turns the mode on. For a power cycle with the same board, send `install_mode: true` with `board_config` set to the current board. The answer carries a `warning` if the board differs and nothing installable is published for it.
3. Wait for `install_status` `wait`: the unit has switched everything off and gone to sleep. It sleeps for one hour.
4. Within that hour, remove all power from the module (12 V, backup cell and USB), change the board and restore power. It can stay off for as long as the work takes.
5. The unit connects, downloads the image, restarts on it and reports the new board, which ends the mode (`done`). No ignition is needed.

If nobody removes the power, the unit returns to normal operation after the hour (`expired`). It ignores the ignition and movement, and reports nothing, until then.

After the power cycle the unit looks for the image every minute for as long as it takes. If there is none, or the download fails, it sends one alert and carries on looking, so publishing late is fine. A failed download is retried after 1, 2, 4, 8, 16 and then every 30 minutes, to spare the SIM's data; a newly published version is tried at the next look. Cancelling then (`install_mode: false`) restarts it into normal operation on the firmware it has: use that when the power was cycled but the board was not changed.

!!! warning
    - A unit asleep for the hour does not hear a cancellation. It shows `cancelling` until the hour runs out.
    - A brown-out looks like a power cycle. One during the hour has the unit fetch the configured board's firmware on the old board.
    - Cancel after the swap only with the old board fitted: a cancelled unit runs its old firmware on whatever board it is on.
    - A cancellation that arrives during a download is too late: the unit restarts into the new image.
    - After the power cycle the unit is awake with the modem registered and reads no battery voltage, so do not leave it that way on a battery for long.
    - Commands queued while the unit is in the mode wait, and expire after 6 hours as usual.

Commands and the config endpoint apply these at once. The protocol is in [PROTOCOL.md](../../server/docs/PROTOCOL.md#installation-mode).

## Runtime tunables

These are values the firmware is normally built with (Kconfig options). Each can be overridden per device from the server. The unit holds the overrides in RAM only, and the server sends the full set on every reply, so a rebooted unit gets them back with its first reply.

**NULL means no override: the unit keeps the value it was built with.** Every column starts NULL, so a device you have not touched behaves exactly as before, and the values in `remote.conf` stay meaningful. Setting a column to NULL again takes the override off and the unit goes back to its built value.

| Column | `/config` code | Range | Overrides | Notes |
|---|---|---|---|---|
| `tow_tilt_deg` | `xtt` | 0-30 deg | `APP_TOW_TILT_DEG` | - |
| `parked_impact_mg` | `xpi` | 300-2500 mg | `APP_PARKED_IMPACT_MG` | - |
| `impact_immediate_mg` | `xii` | 0-1200 mg | `APP_IMPACT_IMMEDIATE_MG` | 0 = never |
| `accel_alert_priority` | `xap` | -2 to 2 | `APP_ACCEL_ALERT_PRIORITY` | - |
| `accel_alert_backoff_s` | `xab` | 0-86400 s | `APP_ACCEL_ALERT_BACKOFF_S` | - |
| `obd_alerts` | `xoa` | rule list, up to 120 characters | `APP_OBD_ALERTS` | see below |
| `obd_pids` | `xop` | up to 12 PIDs as concatenated hex, `0C050B` | `APP_OBD_PIDS` | see [OBD PIDs](#obd-pids) |
| `ignition_on_sleep_s` | `xis` | 10-600 s | `APP_IGNITION_ON_SLEEP_INTERVAL` | - |
| `battery_warning_mv` | `xbw` | 11000-12500 mV | `APP_BATTERY_WARNING_MV` | - |
| `battery_poweroff_mv` | `xbp` | 10500-12200 mV | `APP_BATTERY_POWEROFF_MV` | must be below `battery_warning_mv` when both are set |
| `drive_stream` | `xds` | 0 or 1 | `APP_DRIVE_STREAM` | - |
| `drive_stream_interval_s` | `xdi` | 0-900 s | `APP_DRIVE_STREAM_INTERVAL_S` | 0 = as fast as possible, otherwise at most one record every N s |
| `drive_stream_accel_ms` | `xim` | 0-5000 ms | `APP_DRIVE_STREAM_IMU_MS` | longest gap between accelerometer/gyro readings in streamed records; 0 = every record (the built default) |
| `drive_stream_accel` | `xia` | 0 or 1 | `APP_DRIVE_STREAM_ACCEL` | accelerometer/gyro in the drive stream at all; 0 leaves `ax` to `gz` out of streamed records and the sensor unread for them |
| `drive_stream_impact` | `xic` | 0 or 1 | `APP_DRIVE_STREAM_IMPACT` | impact capture while `drive_stream_accel` is 0: the record after a detected impact, and its alert, carry the accelerometer/gyro readings. No effect while it is 1 |
| `databuf_drain_s` | `xdd` | 1-600 s | `APP_DATABUF_DRAIN_S` | - |
| `network_search_s` | `xns` | 60-86400 s | `APP_NETWORK_SEARCH_TIMEOUT` | - |
| `resp_poll_s` | `xrp` | 5-600 s | `APP_RESP_POLL_S` | - |
| `led_accel_wake` | `xlw` | 0 or 1 | `APP_LED_ACCEL_WAKE` | - |
| `weak_hold_rsrp_dbm` | `xwr` | -140 to -100 dBm, or 0 | `APP_WEAK_HOLD_RSRP_DBM` (on only with `APP_WEAK_HOLD`) | weak-signal send hold: while the serving cell's RSRP is at or below this, ordinary sends wait in the backlog; 0 = hold off (the built default); a value from -99 to -1 is accepted and also means off. See below |
| `weak_hold_snr_db` | `xws` | -20 to 5 dB | `APP_WEAK_HOLD_SNR_DB` | the hold also applies when the SNR is at or below this (the hold applies on RSRP **or** SNR; only while `xwr` is on); an SNR of 0 is never counted, it is also what the modem reports when it gives none |
| `weak_hold_max_s` | `xwm` | 5-600 s | `APP_WEAK_HOLD_MAX_S` | longest a send is held; then one goes out anyway, and the hold can start again 5 s later |
| `smart_power` | `xsp` | 0 or 1 | `APP_SMART_POWER` | intelligent power saving: a parked unit puts off costly timed reports |
| `smart_power_rsrp_dbm` | `xsr` | -140 to -90 dBm | `APP_SMART_POWER_RSRP_DBM` (-116) | signal is weak at or below this |
| `smart_power_battery_mv` | `xsb` | 11000-13000 mV | `APP_SMART_POWER_BATTERY_MV` (12400) | battery is low at or below this |
| `smart_power_battery_drop_mv` | `xsd` | 0-1000 mV | `APP_SMART_POWER_BATTERY_DROP_MV` (40) | a report goes once the battery has dropped this far since the last one; 0 = off |
| `smart_power_max_defer_s` | `xsm` | 0-86400 s | `APP_SMART_POWER_MAX_DEFER_S` (86400) | longest between parked reports |
| `log_hold_rsrp_dbm` | `xlh` | -140 to -90 dBm, or 0 | `APP_LOG_HOLD_RSRP_DBM` (on only with `APP_LOG_HOLD`) | captured warnings wait while the RSRP is at or below this; 0 = hold off; -89 to -1 is accepted and also means off |
| `extio1` | `xe1` | 0 or 1 | - (v5.0p2 only; off) | low-side output EXTIO1, connector pin 1; see [Low-side outputs](#low-side-outputs-v50p2) |
| `extio2` | `xe2` | 0 or 1 | - (v5.0p2 only; off) | low-side output EXTIO2, connector pin 5 |

- **Weak-signal send hold** (`xwr`, `xws`, `xwm`): the car's firmware has frozen inside a socket send (watchdog reset `rst=wdt+mc:send`) with the serving cell at about -119 dBm RSRP / SNR -8 shortly before a cell change. With the hold on, the unit does not call the modem's send while the signal is that weak: the records wait in the backlog (RAM, and the flash on boards that have it) like those of an outage and go with the first send after the signal recovers, in order and with their ages. It applies to the drive stream and the ordinary sends of an awake vehicle, not to parked wakes, commands, FOTA, the record of an ignition change or any send that has an alert queued (alerts go out at once). The reading is the serving cell's own (`rsrp=`/`snr=` of the records); while the hold is on it is refreshed every 10 s, and one older than 20 s holds nothing. After `weak_hold_max_s` of holding, one send goes out whatever the signal, and the hold stays off for 5 s so it can be answered. Off by default: set `weak_hold_rsrp_dbm=-115` (and optionally `weak_hold_snr_db=-6`) to turn it on.
- `GET /api/1.0/config` shows each as its value or `null` (the override only); `GET /api/1.0/devices` lists them under their column names. Both also carry two objects keyed by code: `tunables_built` (the values the unit reported it was built with, `null` for any it has not reported) and `tunables` (the value in use: the override if set, else the built value, else `null`). Use `tunables` to show what a unit really runs; `xoa` is a string with real commas, `""` for no rules.
- The unit reports its built values itself, as `tb=` in the record that carries `fw=` and `bd=` (once per boot, the built `CONFIG_APP_*` values, not the current overrides). The server keeps the text in `device`.`tunables_built` (VARCHAR(400), NULL until reported) only when it parses; unknown codes and bad values are ignored. Built values are not held to the override ranges.
- `POST /api/1.0/config` takes them by code. A whole number outside the range, a non-integer, or text where a number is expected is refused with HTTP 400, as is a `battery_poweroff_mv` that is not below `battery_warning_mv` once the change is applied (the stored value of the other one counts when only one is posted). `null` clears one back to NULL; for `xoa`, `""` clears it too.
- The `command` endpoint and `tools/command.py` take them by column name, for example `tow_tilt_deg=8`. They are applied straight away and never queued. `<name>=default` (or `<name>=` with nothing after it) clears one to NULL. For `obd_alerts` write `|` for the comma between rules, since a comma separates commands: `obd_alerts=coolant>=95|rpm>6500`.
- `obd_alerts` is the rule list of `CONFIG_APP_OBD_ALERTS`: comma-separated rules `<field><op><value>[/<hysteresis>]`, such as `coolant>=95,rpm>6500,stft<-12.5/2`. The operators are `>` `>=` `<` `<=` `=`. It is at most 120 characters of printable ASCII with no `;` or `|`, and every rule must match that shape (the field names are the unit's business). An empty list is not a list: it means no override.
- The unit also clamps what it is sent to the same ranges, and keeps the power-off level at least 100 mV below the warning level.

## Low-side outputs (v5.0p2)

The v5.0p2 board has two switched outputs to ground, `EXTIO1` on connector pin 1 and `EXTIO2` on pin 5 (see [Hardware](hardware.md#v50p2-battery-backup-and-gpio-expander)). They are set like the other tunables, though they override nothing the firmware is built with: 1 is on; 0 and NULL are off.

```sh
# on the server
sudo docker exec l0destar python tools/command.py 350000000000000 extio1=1
sudo docker exec l0destar python tools/command.py 350000000000000 extio1=default
```

```sh
curl -X POST https://tracker.example.com/api/1.0/config \
  -H 'Authorization: Bearer <token>' \
  -H 'Content-Type: application/json' \
  -d '{"imei": "350000000000000", "xe1": 1, "xe2": 0}'
```

- The value is state, not a pulse: it rides in every reply, so a lost reply is made good by the next one.
- A change takes effect when the unit next reads a reply, which for a parked unit is its next timed report (see [When the device reads a reply](#when-the-device-reads-a-reply)). A unit parked with no timed reports takes it on the next drive.
- An output holds its state through sleep, including the low-voltage lockout.
- Any restart (a reboot, an update, a watchdog reset, loss of power) turns both off until the first reply after it, which can be a long way off without coverage. Do not hang anything on them that is unsafe when it lets go.
- There is no feedback: the server knows what it asked for, not what the output is doing. `tunables_built` shows `0` for `xe1` and `xe2` on a unit that has the outputs and `null` on one that does not, which ignores them.
- An output that is on adds about 33 µA at 3.3 V to the unit's draw (the MOSFET's gate resistor), asleep or awake.

## OBD PIDs

Which Mode 01 PIDs the unit captures from the car, and what the car supports. The unit reads only the selected PIDs, so a short selection is also a lighter bus and smaller records.

- **Selection** is the `obd_pids` column (tunable `xop`): up to 12 PIDs, in the order you give, sent in `tu=` as concatenated 2-digit hex (`xop:0C050B`, no separators). NULL means the firmware default `APP_OBD_PIDS`, `0C05`: engine speed (`0C`) and coolant temperature (`05`). `GET /api/1.0/obd/pids` lists the PIDs in the catalogue, with name, unit and scale, and `obd_selectable` in `/config` and `/devices` the ones that can be picked now; a PID outside it is refused with HTTP 400, as is a 13th PID. Duplicates are dropped.
- **Setting it.** `POST /api/1.0/config` with `"obd_pids": "0C,05,0B"` (or a JSON list, or `"xop": "0C050B"`); `"default"`, `null`, `""` or `[]` clear it. The `command` endpoint takes `obd_pids=0C|05|0B` (`|` for the comma) or `obd_pids=default`. Once the car's supported PIDs are known (below), a PID the car does not support is refused with HTTP 400 and a message naming it; before the first scan only engine speed (`0C`), coolant temperature (`05`) and vehicle speed (`0D`) are accepted; the message lists them.
- **Reading it.** `GET /api/1.0/config` and each `GET /api/1.0/devices` row carry `obd_pids` (the selection in use, a list of hex strings: the override, else the value the unit reported being built with, else `["0C","05"]`) and `obd_pids_default` (true when it is not an override). The raw value is `xop` (a string, `null` for none) in `/config` and under `tunables`.
- **Supported PIDs.** The unit scans the car's support bitmaps (PID `00`, `20`, ... chained while the last bit is set) and sends them once as `osp=`. The server keeps them on `device.obd_supported` (hex, 8 digits per 32 PIDs, VARCHAR(64)) with the time in `obd_supported_at`, and logs "OBD supported PIDs scanned: N PIDs". The API shows `obd_supported` (a list of hex PIDs, `null` if never scanned; the chain PIDs `20`, `40`, ... are left out), `obd_supported_at` and `obd_scan`. A car may report PIDs the catalogue lacks: they are listed but cannot be selected.
- **When it scans.** The unit scans with the engine running (RPM above 0), not merely with the ignition on, because some ECUs report fewer PIDs with the engine stopped; a wanted scan waits until it is. The first one happens by itself: the first record with OBD values from a device that never scanned sets `obd_scan`. To scan again (a different car, a changed ECU) `POST /api/1.0/config` `{"obd_scan": 1}` (or the command `obd_scan=1`); `obd_scan` reads true until the result arrives, and `0` withdraws the request.
- **Values.** A selected PID is sent as `o<2-hex>=<integer>` in the record's OBD extra. The sixteen older keys (`orpm`, `ocl`, ...) keep their columns and scales; their PIDs ride on those keys (`ormin`, `ormax`, `oravg` with `0C`, `omil` and `odtc` with `01`, `ofs` with `03`). Any other PID is stored in `log.obd_extra` (JSON, `{"0B": 95.0}`) in the catalogue's unit, and `carpos`, the live stream and the journey points carry it as `obd_extra`. The unit still polls what it needs for ignition logic and the `obd_alerts` rules but only sends what is selected.

## Examples

Set an hourly check-in and confirm the tracker has it. Both alerts arrive once it reads the reply:

```sh
sudo docker exec l0destar python tools/command.py 350000000000000 int=3600 config
```

Ask where the vehicle is:

```sh
sudo docker exec l0destar python tools/command.py 350000000000000 locate
```

Turn on ignition alarms between midnight and 5am:

```sh
sudo docker exec l0destar python tools/command.py 350000000000000 overnightalarm=1 overnight_alarm_hour_from=0 overnight_alarm_hour_to=5
```

Retry an update the server has stopped offering:

```sh
sudo docker exec l0destar python tools/command.py 350000000000000 fota-retry
```

#!/usr/bin/env python3
"""Queue a command for a device.

    tools/command.py <imei> <command> [command...]
    tools/command.py 350000000000000 int=3600
    tools/command.py 350000000000000 locate

Nothing is pushed.  The device is asleep almost all of the time, so the command
waits until it next reads a reply and rides back on it.  A parked unit reads one
on each timed engine-off wake, so with no engine-off interval set a command can
wait until the ignition next comes on.

Commands the firmware carries out
---------------------------------
    int=<seconds>          engine-off reporting interval; 0 = no timed wakes
    movealarm=0|1          set the movement alarm flag (stored and reported
                           back; firmware 0.4.x raises movement alerts either way)
    locate                 alert with the last known position
    locatenow              take and send a position, then alert with it
    tomtom / tomtomnow     as locate / locatenow, as a TomTom link
    config                 alert with firmware, settings, battery, ignition, uptime
    movereset              reset the movement alert cooldown
    reboot                 restart the device
    fota                   check for an update now, clearing the device's own
                           block and retry holdoff
    fota-retry             clear the version withheld on the server, then queue fota

Settings the server acts on, applied immediately and never sent to the device:

    alarm=0|1              notify when the ignition comes on
    garage=0|1             expected to be moved; urgent alerts are demoted
    overnightalarm=0|1     notify when the ignition comes on overnight
    overnight_alarm_hour_from=0-23
    overnight_alarm_hour_to=0-23
    gnss_off_window=0|1    GNSS backup off window on/off
    gnss_off_hour_from=0-23
    gnss_off_hour_to=0-23
    leds=0|1               device status LEDs on/off
    disable_unit=0|1       shut the unit down until it is reset (one shot)
    alert_dropout_s=<s>    alert when a drive's records stop for this long
                           (0 = off, else 5-3600, default 30)
    alert_dropout_priority=-2..2   Pushover priority of dropout alerts (0)
    alert_reset=0|1        alert on a watchdog / CPU-lockup reset (default 1)
    alert_reset_priority=-2..2     Pushover priority of reset alerts (0)

Runtime tunables, overrides of values the firmware is built with.  Unset (NULL)
means the unit keeps its built value: clear one with `<name>=default`.  Sent to
the unit in every reply as tu=.

    tow_tilt_deg=0-30              parked_impact_mg=300-2500
    impact_immediate_mg=0-1200     accel_alert_priority=-2..2
    accel_alert_backoff_s=0-86400  ignition_on_sleep_s=10-600
    battery_warning_mv=11000-12500 battery_poweroff_mv=10500-12200 (below warning)
    drive_stream=0|1               drive_stream_interval_s=0-900
    drive_stream_accel_ms=0-5000   drive_stream_accel=0|1
    drive_stream_impact=0|1        databuf_drain_s=1-600
    network_search_s=60-86400      resp_poll_s=5-600
    led_accel_wake=0|1
    weak_hold_rsrp_dbm=-140..-100 (0 = off)   weak_hold_snr_db=-20..5
    weak_hold_max_s=5-600
    smart_power=0|1                smart_power_rsrp_dbm=-140..-90
    smart_power_battery_mv=11000-13000   smart_power_battery_drop_mv=0-1000 (0 = off)
    smart_power_max_defer_s=0-86400
    log_hold_rsrp_dbm=-140..-90 (0 = off)
    extio1=0|1                     extio2=0|1   (v5.0p2 low-side outputs; unset
                                   = off)
    obd_alerts=<rule>[|<rule>...]  e.g. obd_alerts='coolant>=95|rpm>6500'
                                   (| for the comma, which separates commands)

Also applied immediately rather than queued, because every response carries it
to the device and a queued copy would be undone by the
next one:

    backup_interval=<seconds>
                           reporting interval while the inline backup module is
                           carrying the tracker; 0 = the engine-off interval
                           applies then too
    interval_schedule=<json>
                           engine-off reporting schedule: a JSON list of rules
                           {"days":[0-6, Monday 0],"from":"HH:MM","to":"HH:MM",
                           "int":seconds}, up to 8, with | for each comma (a
                           comma ends a command); "default" clears it.  The
                           interval sent follows it by the (server local) time
                           of day; see docs/reference/device-settings.md.

Installation mode, for changing a unit's carrier board; also applied at once:

    board_config=<id>      the board configured for the unit, such as
                           v5.0p2+can+kline; one that differs from the board in
                           force turns installation mode on (unless it is the
                           reported board, or the unit takes no updates).
                           "default" clears it.
    install_mode=0|1       cancel installation mode, or turn it on.  Turning
                           it on needs board_config=<id> in the same command
                           (the current board if that stays).  The unit sleeps
                           for an hour and a power cycle in that hour is the
                           swap.  A sleeping unit does not hear a cancellation.

fota-retry is both halves of a manual retry: it clears the version withheld
from this device after a failed update, then queues the bare `fota` command,
which is what tells the device to drop its own block and check immediately
rather than wait for the next advert.
"""

import sys

import requests

import _bootstrap  # noqa: F401

from tracker import config, db


def fota_retry(imei):
    """Clear a withheld firmware version so the device may try it again."""
    row = db.web.one('SELECT `fw_blocked`, `fw_fail_count` FROM `device` '
                     'WHERE `imei` = %s', (imei,))
    if row is None:
        print('no device with imei %s' % imei, file=sys.stderr)
        return False
    if row['fw_blocked']:
        print('%s: clearing block on %s (%d failed attempt(s))'
              % (imei, row['fw_blocked'], row['fw_fail_count']))
    else:
        print('%s: nothing withheld' % imei)
    db.web.query('UPDATE `device` SET `fw_blocked` = NULL, `fw_fail_count` = 0, '
                 '`fw_staged` = NULL, `fw_staged_at` = NULL WHERE `imei` = %s',
                 (imei,))
    return True


def main():
    if len(sys.argv) < 3:
        print((__doc__ or '').strip(), file=sys.stderr)
        return 1

    imei = sys.argv[1]

    if sys.argv[2] == 'fota-retry':
        if not fota_retry(imei):
            return 1
        command = 'fota'
    else:
        command = ','.join(sys.argv[2:])

    row = db.web.one('SELECT `token` FROM `api_token` ORDER BY `id` LIMIT 1')
    if not row:
        print('no token in api_token - run tools/gentoken.py first', file=sys.stderr)
        return 1

    base = config.get('api_base', 'http://127.0.0.1:5000')
    try:
        response = requests.post(
            base + '/api/1.0/command',
            json={'imei': imei, 'command': command},
            headers={'Authorization': 'Bearer %s' % row['token']},
            timeout=10,
        )
    except requests.RequestException as e:
        print('request failed: %s' % e, file=sys.stderr)
        return 1

    try:
        data = response.json()
    except ValueError:
        print('invalid response (HTTP %d): %s'
              % (response.status_code, response.text[:200]), file=sys.stderr)
        return 1

    if data.get('status') == 'ok':
        print('queued: %s' % command)
        if data.get('warning'):
            print('warning: %s' % data['warning'])
        return 0

    print('error: %s' % data.get('message', 'unknown'), file=sys.stderr)
    return 1


if __name__ == '__main__':
    sys.exit(main())

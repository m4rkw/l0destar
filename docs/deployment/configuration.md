# Deployment configuration

A deployed tracker gets its firmware configuration from its own section of `remote.conf`, published over the air with `push_fw.sh`, and its runtime settings from the server. This page covers what to set up for a vehicle, the K-wire discovery for a new vehicle, and what reporting while parked costs in battery.

## Firmware for the vehicle

`push_fw.sh` builds each device from the `[common]` section of `firmware/remote.conf` plus the section named after the device's IMEI. Your bench `local.conf` is not used at all, so everything the vehicle needs has to be in `remote.conf`. The file and the script are covered in [OTA updates](../board-setup/ota-updates.md); a typical vehicle looks like this:

```ini
[common]
CONFIG_APP_SERVER_HOST="tracker.example.com"
CONFIG_APP_APN="your.apn"
CONFIG_LTE_NETWORK_MODE_LTE_M_GPS=y

[350000000000000]
name    = Car
profile = makerdiary
CONFIG_APP_PSK_HEX="<64 hex characters>"
CONFIG_APP_BOARD_L0DESTAR_V3_4=y
CONFIG_APP_OBD_MODE=2
```

- `CONFIG_APP_APN` belongs here even if it is already in your `local.conf`. Without it the image falls back to the APN in `prj.conf`, which is not your SIM's.
- `CONFIG_APP_PSK_HEX` goes in each device's own section, because the server gives every device its own key.
- `CONFIG_APP_BOARD_L0DESTAR_V3_4=y` selects a v3.4 board (a v3.3 board uses `..._V3_3`); other revisions are listed in [Firmware build options](../reference/firmware.md#board-selection).
- `CONFIG_APP_OBD_MODE` must match the board's interface selection pads: `0` for none, `1` for CAN, `2` for K-wire (v4.0 has no pads, and `3` means both fitted).

Never put these in a deployed unit's configuration:

- `CONFIG_APP_FOTA_INHIBIT=y` - the unit would never take another update;
- `CONFIG_APP_KLINE_DISCOVER=y` - the board stops after the discovery run instead of tracking;
- the debug overrides `CONFIG_APP_DEBUG_IGNITION` and `CONFIG_APP_DEBUG_BATTERY_MV`, or the boot-time test harnesses `CONFIG_APP_CAN_TEST`, `CONFIG_APP_KLINE_TEST` and `CONFIG_APP_ACCEL_TEST`. `push_fw.sh` refuses to publish a build with any of these five away from its production value.

After changing a device's section, publish for that device:

```sh
# in firmware/
./push_fw.sh --device 350000000000000
```

The tracker downloads the update once a reply it reads advertises it, but not while the engine is running: it waits for the engine to stop, the ignition to go off or a timed wake. GNSS is stopped and no telemetry is sent while the image downloads, which typically takes a few minutes, and the tracker then restarts into the new image.

### Per-vehicle tuning

These are the settings most worth reviewing for a particular vehicle. Every symbol is described in [Firmware build options](../reference/firmware.md).

| Symbol | Default | Why you might change it |
|---|---|---|
| `CONFIG_APP_ACCEL_ALERT_PRIORITY` | 2 | Priority of movement, tilt and impact alerts; lower it for a vehicle that gets bumped a lot |
| `CONFIG_APP_ACCEL_ALERT_BACKOFF_S` | 300 | How long further accelerometer alerts are demoted after one |
| `CONFIG_APP_TOW_TILT_DEG` | 6 | Tilt that raises a tow or jack alert; raise it if the vehicle settles on its suspension, or 0 to disable |
| `CONFIG_APP_PARKED_IMPACT_MG` | 800 | Peak that turns a parked wake into an impact alert |
| `CONFIG_APP_IMPACT_IMMEDIATE_MG` | 700 | Short hits at least this hard are reported without waiting; 0 disables |
| `CONFIG_APP_CRASH_THRESHOLD_MG` | 4000 | Impact alert threshold while the tracker is awake |
| `CONFIG_APP_BATTERY_WARNING_MV` | 11900 | Low battery alert level |
| `CONFIG_APP_SLEEP_SAFETY_MV` | 12000 | Timed reports while parked are skipped below this |
| `CONFIG_APP_BATTERY_POWEROFF_MV` | 11800 | Below this, timed reports stop and the battery is only checked again a day later |
| `CONFIG_APP_FOTA_MIN_BATTERY_MV` | 12000 | Update downloads wait until the battery is above this |
| `CONFIG_APP_BACKUP_SUPPLY` | n | Set `y` on a tracker fed through the inline battery backup module, so its ~9V rail is treated as backup power rather than a flat battery |
| `CONFIG_APP_BATCH_SIZE` | 3 | Records per datagram while driving |

## K-wire vehicle discovery

A K-wire build needs to know which address the vehicle's engine control unit answers on, and at what data rate, before it can read engine data and fault codes. The firmware finds out with a discovery run, once per vehicle. The full reference is in [KWIRE_QUICKSTART.md](https://github.com/m4rkw/l0destar/blob/master/firmware/KWIRE_QUICKSTART.md) and [KWIRE.md](https://github.com/m4rkw/l0destar/blob/master/firmware/KWIRE.md).

!!! warning "Stationary vehicles only"
    Run discovery with the vehicle parked and the ignition on. On a vehicle that does not answer the standard address, it sweeps every address and can occupy the K line for up to 15 minutes, or about half an hour if nothing answers on K alone and it repeats the sweep with the L line.

You need a K-wire board (OBD mode 2, K pads bridged) wired to the vehicle's OBD pin 7 - and to pin 15 as well, if the socket has one, so discovery can try the L line when K alone gets no answer - and a laptop with the firmware toolchain connected to the tracker's USB-C port.

### 1. Build and flash a discovery image

Put this in `firmware/local.conf`, with the board selection for your board:

```text
CONFIG_APP_BOARD_L0DESTAR_V3_4=y
CONFIG_APP_OBD_MODE=2
CONFIG_APP_KLINE_DISCOVER=y
CONFIG_APP_KLINE_IDENT=y
CONFIG_APP_KLINE_DTC=y
```

The discovery image never starts the modem, so it needs no server, APN or key, and cannot take an update. With the ignition on, build and flash, then open the console as in [watch the console](../board-setup/initial-flashing.md#watch-the-console):

```sh
# in firmware/
./build.sh && ./flash.sh
```

### 2. Wait for the summary

On an unknown vehicle the run can take up to 15 minutes, or about half an hour if it has to try the L line. The board then stops instead of starting the tracker, so the output stays on the console. It ends with a summary and a suggested configuration block - on the reference vehicle, a 2006 Toyota Harrier:

```text
  Suggested local.conf:
    CONFIG_APP_KLINE_BAUD=9600
    CONFIG_APP_KLINE_ECU_ADDR=0x13
    CONFIG_APP_KLINE_INIT_ADDRS="13"
    CONFIG_APP_KLINE_INIT_FAST=n
    CONFIG_APP_KLINE_INIT_SWEEP=n
    CONFIG_APP_KLINE_DISCOVER=n
```

If nothing answers, the console says where the handshake stopped. The usual cause is the wiring or the interface pads rather than the protocol; see the troubleshooting section of KWIRE.md. If the vehicle answered only with the L line driven, the summary says `L wire needed` and the block also sets `CONFIG_APP_L_SEND_ENABLED=y` and `CONFIG_APP_KLINE_USE_L=y`; carry both into the device's section below.

### 3. Add the result to remote.conf

Add the address and data rate to the device's section, and turn on engine data and fault codes:

```ini
[350000000000000]
name    = Car
profile = makerdiary
CONFIG_APP_PSK_HEX="<64 hex characters>"
CONFIG_APP_BOARD_L0DESTAR_V3_4=y
CONFIG_APP_OBD_MODE=2
CONFIG_APP_KLINE_BAUD=9600
CONFIG_APP_KLINE_ECU_ADDR=0x13
CONFIG_APP_KLINE_TELEMETRY=y
CONFIG_APP_KLINE_DTC_REPORT=y
```

Only `CONFIG_APP_KLINE_BAUD`, `CONFIG_APP_KLINE_ECU_ADDR` and, when the summary suggests them, `CONFIG_APP_L_SEND_ENABLED` and `CONFIG_APP_KLINE_USE_L` are used at run time; the other suggested lines only affect discovery.

### 4. Put the tracker back on production firmware

The discovery image does not take updates, so it will not replace itself. Build and publish the production image, then flash that same image over USB:

```sh
# in firmware/
./push_fw.sh --device 350000000000000
pyocd load -t nrf91 --no-reset build_remote_350000000000000/merged.hex
pyocd reset -t nrf91 -m hw -O auto_unlock=false
```

The tracker is then running the version the server advertises, so it does not download it again. Take the discovery lines back out of your `local.conf`.

## Settings on the server

The server holds a few settings per device. Change them with `tools/command.py` or the config endpoint, both described in [Device settings and commands](../reference/device-settings.md).

| Setting | New device | Set with | Effect |
|---|---|---|---|
| Engine-off interval | 0 | `int=<seconds>` | Timed reports while parked - see below |
| Backup interval | 0 | `backup_interval=<seconds>` | Timed reports while the inline backup module is carrying the tracker; 0 keeps the engine-off interval - see [Battery backup](#battery-backup) |
| Movement alarm flag | 1 | `movealarm=0` or `movealarm=1` | Not acted on by firmware 0.4.x |
| Ignition alarm | off | `alarm=1` | Notify when the ignition comes on |
| Garage mode | off | `garage=1` | Demote urgent alerts while the vehicle is expected to be moved |
| Overnight alarm | off, 23 to 6 | `overnightalarm=1`, `overnight_alarm_hour_from=<hour>`, `overnight_alarm_hour_to=<hour>` | Notify when the ignition comes on overnight |

For example, an hourly check-in:

```sh
# on the server
sudo docker exec l0destar python tools/command.py 350000000000000 int=3600
```

The alarms are covered in [Configure alerts](alerts.md).

## Changing the carrier board

To move an installed unit to a different board, publish firmware for the new one and set the device's configured board on the server. The unit sleeps for up to an hour; change the board with the power off in that time, and it installs the firmware when powered again. See [Installation mode](../reference/device-settings.md#installation-mode) and [OTA updates](../board-setup/ota-updates.md#changing-a-units-carrier-board).

## Engine-off reporting and battery use

With the engine-off interval (`int`) above 0, a parked tracker wakes every `int` seconds, reads the battery, connects, sends one record, reads the server's reply - which is how settings, commands and update adverts reach a parked unit - and goes back to sleep. The record carries the last known position: GNSS is only started for a timed report when movement has been detected since the previous one, or when the tracker has had no fix since it started (see below).

Each wake costs battery. The author's bench figures at 12V are about 35.5µA asleep, roughly 0.85mAh a day, and about 10 seconds at 15mA on average for a timed report, roughly 0.04mAh each. From those:

| `int` | Reports a day | Added per day | Total per day | Over 30 days |
|---|---|---|---|---|
| 0 | 0 | 0 | about 0.85mAh | about 26mAh |
| 3600 (hourly) | 24 | about 1mAh | about 1.9mAh | about 56mAh |
| 900 (15 minutes) | 96 | about 4mAh | about 4.9mAh | about 146mAh |
| 300 (5 minutes) | 288 | about 12mAh | about 13mAh | about 386mAh |
| 60 (1 minute) | 1440 | about 60mAh | about 61mAh | about 1.8Ah |

Treat these as estimates. A report takes longer on a weak signal or when the modem has to search for the network, a cold battery delivers less of its capacity, and the vehicle's own standby drain is often much larger than the tracker's. If the vehicle is left for weeks at a time, measure its drain with the tracker fitted.

What the setting trades:

- With `int` 0 the server only hears from a parked tracker when something happens: the ignition, movement, an impact or a tilt. A tracker that has lost power or coverage looks exactly like a quiet one until the next drive. For a vehicle normally parked at home, the home check in [Configure alerts](alerts.md) helps with that.
- With `int` above 0 the reports are a heartbeat, and queued commands and updates reach the parked unit without waiting for the next drive. Hourly roughly doubles the parked consumption, and is a reasonable place to start.
- The `int=` command raises values from 1 to 9 to 10, but the config endpoint does not. Intervals close to the length of a report keep the tracker awake almost all the time.

Other behaviour worth knowing:

- After every restart, including one after an update, the tracker reports every 900 seconds until its first reply brings back the server's value, so one lost reply cannot leave a parked unit silent. Those reports need a position, though: a unit that restarts where GNSS cannot see the sky - an underground car park after a key-off update, say - sends nothing until it gets a fix, and looks for one on timed wakes after 15 and 30 minutes, 1, 2 and 4 hours, then every 4 hours.
- A confirmed movement on a unit whose interval is 0, or longer than four hours, schedules one report four hours later, with GNSS; the reply to that report restores the server's interval.
- Ignition, movement, impact and tilt wake the tracker whatever the interval. The tilt check wakes the processor every 30 seconds for a single accelerometer read, which costs very little.
- Battery gates apply to timed reports: below 12.0V (`CONFIG_APP_SLEEP_SAFETY_MV`) the report is skipped, and below 11.8V (`CONFIG_APP_BATTERY_POWEROFF_MV`) timed reports stop and the battery is checked again a day later. Update downloads wait for 12.0V.

## Low battery alerts

The tracker raises its `low battery` alert when it builds a record with the ignition off for at least a minute and the battery below `CONFIG_APP_BATTERY_WARNING_MV` (11.9V). While parked, the only records it builds are timed reports, and with the default thresholds a timed report is skipped below 12.0V before its record is built. In practice the alert rarely arrives from a parked vehicle, and effectively never with `int` 0.

If you want the warning while parked, set `CONFIG_APP_SLEEP_SAFETY_MV` below `CONFIG_APP_BATTERY_WARNING_MV` in the device's section - 11850, for example - and use an engine-off interval above 0. Timed reports between the two levels are then sent and raise the alert, at the cost of sending those reports on a low battery. Otherwise, keep an eye on the battery voltage the tracker reports on the map page.

## Battery backup

A tracker fed through the inline battery backup module sees about 9V from the module's cell whenever car power is cut, which is below both timed-report gates above: without help it would send nothing until the pack ran out. Set `CONFIG_APP_BACKUP_SUPPLY=y` in that device's section. A supply between `CONFIG_APP_BACKUP_MIN_MV` (8500) and `CONFIG_APP_BACKUP_MAX_MV` (9700) with the ignition off is then backup power: timed reports keep going, the `low battery` alert stays quiet, and a `backup power: 9.05V` alert goes out at priority 1 once the ignition has been off for a minute (the same guard that keeps a cranking sag out of the low battery alert). When the rail comes back above the band, `car power restored: 12.60V` follows at normal priority.

A cut does not wake a sleeping tracker by itself (its wake sources are the timer, the accelerometer and ignition-present), so the module pulses the ignition line for about 0.4 s as it takes over. The firmware treats an ignition wake that is over within 1.5 s, after which the rail falls into the backup band and stays there for 2 s, as that pulse: it reports the cut, `backup power` alert included, and goes back to sleep rather than starting a drive. The rail is watched rather than read at the pulse, because the pulse comes as the car side falls through about 10V, while the tracker's input capacitance is still holding its own rail above the band; with the unit awake it gets there within a second or two. A line still on after 1.5 s is a key, so with the option set a key-on from sleep takes that long to be recognised. The pulse is only the fast path: it has to lift whatever else is on the ignition wire, and on the first bench tests it never reached the tracker. So the sleeping tracker also reads the rail every 30 s (with the tilt poll, one converter reading, no extra wakes), and reports the cut once the rail has settled in the band - within about 40 s of a cut on the bench - and the return of car power the same way.

The v5.0p2 board carries the same boost on board, has the option on by default and sends no pulse: its `BACKUP_PWR` signal wakes the sleeping tracker instead, and the rail is read as above. See [Hardware](../reference/hardware.md#v50p2-battery-backup-and-gpio-expander).

A car battery only rests in that band when it is dead, which is why the option is off by default: on a tracker without the module a reading there is a flat battery and the gates should apply. The module's own undervoltage lockout drops the rail to nothing once the pack is spent, so a reading below the band is never mistaken for backup power.

The module carries a **non-rechargeable** lithium cell, so a `backup power` alert that runs for a long time means the cell needs replacing - it does not recover when car power returns. A brief disconnection (servicing, for example) costs almost nothing.

### Reporting interval on backup power

Every timed report is drawn from that cell, and the engine-off interval was chosen for a parked car on its own battery, so the server can hold a separate interval for the time the module is carrying the tracker. A longer one makes the cell last; a shorter one follows a car whose power has been cut more closely. Set it with `backup_interval=<seconds>` (or `backup` in `POST /api/1.0/config`):

```sh
# on the server: report every 15 minutes while on backup power
sudo docker exec l0destar python tools/command.py 350000000000000 backup_interval=900
```

- **0, the default, means no separate interval**: the engine-off interval applies on backup power too, as it did before the setting existed. Values from 1 to 9 are raised to 10 by the tracker.
- **It applies only while the module is carrying the tracker.** The report that announces the cut goes out as soon as the cut is seen, whatever the interval is, and the next is due one backup interval after it. When car power returns, `car power restored` goes out as soon as the tracker sees the rail back (within about 30 seconds) and the engine-off interval takes over again.
- **Every report after that one searches for a fresh fix.** With the supply cut there is no ignition or OBD signal to say whether the car is moving. The search lasts up to `CONFIG_APP_BACKUP_FIX_WAIT_S` (90 seconds); with no fix the report goes from the stored position. Indoors every report pays the whole search from the cell, so a short interval empties it much faster there.
- **It also works with `int` 0.** A vehicle that makes no timed reports on its own battery can still report on a schedule while the module carries it.
- **A confirmed movement on backup power** cuts the countdown to four hours if the backup interval is longer, so the next report is no more than four hours away. The setting itself is not lowered, so the interval after that is the backup interval again.
- **It reaches the tracker in every reply** and is never reported back. After a restart the tracker has no backup interval (`CONFIG_APP_BACKUP_LOOP_INTERVAL`, default 0) until the first reply brings it. A tracker whose firmware or server predates the setting ignores it and keeps the engine-off interval.
- **The usual limits apply.** A tracker with no network on a timed report backs off as usual, doubling the wait on backup power as on car power. Both are held to `CONFIG_APP_NO_SIGNAL_MAX_INTERVAL`, a day by default, so a longer backup interval, like a longer `int`, is a day.

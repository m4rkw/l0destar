# Changelog

## 0.4.155

- Every timed report on backup power now searches for a fresh fix. With the car's supply cut there is no ignition or OBD signal, so a moved car could go on reporting its stored position.
  - `APP_BACKUP_FIX_WAIT_S` (default 90) limits the search; with no fix the report goes from the stored position.
  - The report that announces the cut still goes at once. Out of coverage, boards with their own GNSS receiver search and keep the fix in the backlog.
  - Status: run on a v5.0 board on its backup cell, two timed reports, a fresh fix in each. The no-fix fallback and the out-of-coverage case are not yet run on hardware.

## 0.4.154

- A pending update no longer starts, or reboots, while the car may be about to move. Host-tested / build-checked; not yet seen in the field.
  - `APP_FOTA_KEYOFF_SETTLE_S` (default 300, 0 = start at key-off as before): the key (ignition line and engine running) must stay off this long first; the unit waits awake with the radio up, and drives on at once if the key returns. The manual `fota` command ignores it.
  - A key-on during the download cancels it without a failure, back-off or alert; the update waits for the next key-off.
  - A staged image is not rebooted into with the key on; the reboot waits for a settled key-off.
  - Cancel from the driver's seat: turning the key on and off again within `APP_FOTA_CANCEL_CYCLE_S` (default 10, 0 = off), or on and leaving it, cancels a pending update. After a quick cycle nothing restarts it, whatever the server advertises, until a key-on longer than that has ended; a staged image stays staged and unrebooted. The manual `fota` command ignores it. Host-tested / build-checked only.

## 0.4.151

- `hw=` now reports a backlog flash or I2C expander the board profile lacks as `fl:-` / `io:-`, so the server drops a part it kept from an earlier profile (a v5.0p3 bench unit still showed v5.0p2's expander). Host tests pass.

## 0.4.150

- A parked unit whose last delivery went unanswered with the modem still registered (a weak cell) now keeps the radio up and retries the backlog from the sleep loop, so the ignition-off record no longer waits for the next timed report. Builds and host tests pass; not run on hardware.
  - `APP_PARKED_DELIVERY_RETRY_S` (default 300, 0 = off) is the window; `APP_PARKED_DELIVERY_RETRY_SPACING_S` (default 60) the spacing. Then the modem goes down as before.
  - If the window ends with records still unanswered, the backlog is tried again, modem up for one registration try and down again, at 15, 30 and 45 minutes after key-off (`APP_PARKED_DELIVERY_BACKOFF_MIN`, default `10,15,15` gaps after the window; empty = none). The timed report stays on its own key-off countdown, an attempt within a minute of it is skipped, and the schedule ends when the backlog is empty or at key-on. One warning if the last attempt fails.
- Disable unit: a `du=1` reply makes the unit confirm (`F,off`), switch everything off and enter System OFF until it is reset. Needs the server's `disable_unit` setting. Builds and host tests pass; not run on hardware.

## 0.4.149

### v5.0p3 board support
A profile for the v5.0p3 carrier board, which drops the I2C expander.
- `CONFIG_APP_BOARD_L0DESTAR_V5_0P3` (board id `v5.0p3`): v5.0p2's options (receiver, backup supply, flash, `BACKUP_PWR`, low-side outputs, OBD mode 3) on the pin map read from the v5.0p3 KiCad PCB; in `board_test.sh`.
- The GNSS rail and the receiver's backup supply are read from pins (`APP_PIN_GPS_RAIL_ST` 20, new `APP_PIN_BCKP_RAIL_ST` 15); the CAN and K rails have no sense on this board. `BACKUP_PWR` moves to pin 8.
- `APP_BOARD_IGN_EXT_PULLUP` now defaults to n on v5.0p2 and v5.0p3 (no S4R3 on either board; the ignition sense uses the pulsed internal pull-up).
- Status: builds on v5.0p3 and v5.0p2; host tests pass; not run on hardware.

## 0.4.147

### A restart is never silent
A boot, and a key-on that cannot get a fix, now report without one. A unit that restarted with the key on and no sky view used to send nothing until a fix or a reset.
- `APP_BOOT_CHECKIN` (default y): one record straight after the network is up, before the receiver starts, as a stale (`cl=1`) record from the last position, carrying `fw=`/`bd=`/`hw=`/`rst=`. Queued if there is no network yet.
- `APP_KEYON_NOFIX_SEND_S` (default 300, 0 = off): key on and no fix for that long sends a record from the last position and carries on (engine off goes to ignition sleep, which also reports without a position).
- `APP_LAST_POSITION` (default y): the last good position is kept in RAM across software, watchdog and fatal-error resets (including update installs), not power loss. Never treated as a fix. With none stored a record carries 0,0, never empty fields.
- Status: builds for v5.0p2, v4.0p2 and v3.4; host-tested decision logic; not run on hardware.

### No low-battery lockout on the crank
A key wake that read the rail mid-crank (8-10 V) locked out, dropping the modem and the GNSS backup supply as the drive started. A low reading on a key wake now locks out only if the rail stays under the power-off level for 3 s.
- Status: built; not run on hardware.

### INA238 as well as INA228
The battery monitor is identified at boot by its DEVICE_ID, so a board can carry either chip.
- INA238 VBUS read as 16 bits at 3.125 mV; INA228 unchanged (20 bits, 195.3125 uV).
- Boot line names the chip found; any other die ID fails init as before. Messages before identification, and the not-responding alert, say INA2x8.
- Status: builds; not run on an INA238.

### The board's chips in the telemetry
The unit reports the parts it carries as `hw=` beside `fw=`/`bd=`, e.g. `hw=pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4`.
- Tokens `pm` battery monitor, `imu`, `fl` flash JEDEC ID, `gn` GNSS (`int` for the SiP's), `io` expander, `mfw` modem firmware; each is what the driver already read at boot, no new bus traffic except one `AT%SHORTSWVER` after modem init.
- A part the board lacks has no token; one that did not answer is `none`. A part not yet heard from (receiver version, flash behind a down CAN rail) is left out and the string is sent again on the record after it changes.
- Sent with `fw=` on the first record after boot and on a settings sync; `config` replies with `hw=` as a second message; Traccar units send `hardware`.
- Status: builds on v3.3, v4.0p2 and v5.0p2; host-tested; not run on hardware.

## 0.4.144

### Parked wakes: less left running
Small savings on every timed report; drives and key-on wakes are unchanged.
- INA228 runs only for its reads (~25 ms each) instead of the whole report (~0.6 mA).
- Console UART is TX-only (`console_tx_only.overlay`, applied by `build.sh` except for board test, `PROV=1` and `LTE_TEST=1`): no receiver running while awake.
- Console suspended before the ~0.5 s accelerometer re-arm, not after it.
- Gyro auto-zero skipped while the gyro is powered down; it was learning a bias from a stale sample.
- Status: builds and host tests pass; not run on hardware, savings not measured.

## 0.4.143

### Installation mode replaced: changing a unit's carrier board
The old mode (`im=0|1`, `instreport`, `instenable`, `ir=`, `ie=`, `APP_INSTALL_MODE_DEFAULT`) is removed.
- `CONFIG_APP_INSTALL_MODE` (default y; needs `APP_FOTA`, not Traccar). Reply `im=<seq>:<board>[:<version>]` / `im=0`; the unit reports `F,im,<seq>,<status>`.
- On entry: all board hardware and the modem off, one hour's sleep with no wake source, then back to normal (`expired`). Other resets restart the hour.
- A power-on reset in the mode is taken to be the swap: no board GPIO is touched, and the unit stays attached, looking every minute for the configured board's image. One alert if it cannot install.
- Cancel: heard after the power cycle; the unit restarts on the image it has. Not heard during the hour.
- Kept in TF-M internal trusted storage. A reverted image returns to the mode. No battery gate on this download.
- A brown-out during the hour reads as the power cycle.
- A failed image download is retried after 1, 2, 4, 8, 16, then every 30 min; another version or request starts afresh. The look stays every minute.
- Server: `board_config`; a change turns the mode on unless `fi=1`; turning it on needs `board_config` in the same request; a board with nothing published gets a `warning`. `install_image` in the API. New record field `fi=`. Migration `2026-11-29_board_config_install.sql`.
- Status: host tests and build only; not run on hardware.

## 0.4.142

Intelligent power saving is now on by default.

- `CONFIG_APP_SMART_POWER` defaults to y; `xsp:0` still turns it off per device.

### v5.0p2 board support
A profile for the v5.0p2 carrier board and its new hardware.
- `CONFIG_APP_BOARD_L0DESTAR_V5_0P2` (board id `v5.0p2`): `APP_BACKUP_SUPPLY` and the SPI flash on by default; in `board_test.sh`.
- Rail senses read from the TCA6408A expander (`APP_BOARD_HAS_IO_EXPANDER`), including the new GNSS backup supply sense; alert `RAIL:PP3V3_GNSS_BCKP fail`, and a hardware-fault alert if the expander does not answer. `APP_PIN_EXP_INT` (19) is released before and during sleep.
- A change on `BACKUP_PWR` (`APP_PIN_BACKUP_PWR`, 23) wakes a parked unit to report a power cut or its return; a key-on is no longer held 1.5 s there.
- Two low-side outputs (`APP_PIN_EXTIO1` 10, `APP_PIN_EXTIO2` 24), off by default, set by the server with `extio1` / `extio2` (`xe1`, `xe2`); needs migration `2026-11-28_extio.sql`.
- Board test: backup supply sense, backup switchover and output tests.
- Status: host tests and build only; not run on hardware.

## 0.4.140

### Shorter PSM active time
The modem now asks for 2 s of PSM active time instead of 10 s, so it sleeps sooner after each send.
- `CONFIG_APP_PSM_ACTIVE_S` default 10 → 2 (with `APP_PSM_SLEEP`).
- Bench, parked report: ~60 → ~55 mC, 14 → 5.6 s awake; O2 granted 2 s.

### Captured warnings wait out a weak signal
At weak signal a record now goes without the captured warnings, which are sent later; every byte costs much more radio energy there.
- `CONFIG_APP_LOG_HOLD` (default y), `_RSRP_DBM` (-116, tunable `xlh`, 0 = off), `_MAX_S` (86400).
- Errors are never held. Everything goes once the log rings are 75 % full or the oldest line is `_MAX_S` old.
- No signal reading, no hold; an unmoved parked unit whose wake has none goes by its last report's reading.
- Held lines no longer count as waiting for `APP_SMART_POWER`. The pre-restart flush and `logdump` are not held.
- The server does not yet send or store `xlh`.
- Status: host-tested; not bench-verified.

### Accelerometer slower in the key-on, engine-off sleep
It samples at 12.5 Hz there (was 52), expected to save about 20 uA.
- `CONFIG_APP_IGN_SLEEP_IMU_HZ` (default 12 = 12.5 Hz; 26 or 52); still +-8 g with the impact interrupt and FIFO.
- A short hit is sampled every 80 ms (was 19), so a brief one is likelier to be missed or to read low.
- Status: host-tested; not bench-verified.

### Intelligent power saving
A parked unit can put a timed report off when it would be costly (weak signal) and the car battery is low.
- `CONFIG_APP_SMART_POWER` (default n), `_RSRP_DBM` (-116), `_BATTERY_MV` (12400), `_MAX_DEFER_S` (86400, the most allowed); tunables `xsp`, `xsr`, `xsb`, `xsm`.
- Only while unmoved since the last report sent, with nothing else waiting (alerts, backlog, captured warnings, boot fields, acks, commands, updates); the first report of each parked stay always goes.
- Judged on the stored signal, from the last report sent or measured since; a modem in PSM gives no ordinary reading.
- `CONFIG_APP_SMART_POWER_NCELL` (default y, needs `APP_SMART_POWER`): before putting a report off, one neighbour-cell measurement (about 1 s and 2.6 mC on the bench) sends it if the signal has improved; with no result in 5 s the stored reading stands. Units turned on only by `xsp` do not measure.
- A report still goes once the battery is `CONFIG_APP_SMART_POWER_BATTERY_DROP_MV` (40, tunable `xsd`, 0 = off) below its reading at the last report sent.
- The next record carries `pd=<wakes deferred>`; the server does not yet store it or send the tunables.
- Status: host-tested and builds; not yet bench-verified.

### External GNSS: longer bring-up search
The receiver is now given 15 s to answer after its rail comes up (was 6 s), so an engine start shortly after an ignition-sleep wake no longer raises "receiver not answering".
- `FIND_MS` in gnss_ext.c; a rail off for about 30 s left the MAX-M10S silent for ~12 s.
- Status: bench-tested on v4.0p2 at engine start after a 30 s rail-off.

### Pulsed ignition pull-up (boards without S4R3)
With S4R3 removed, the nRF pull-up is held only while parked and pulsed for each read otherwise, so a key left on costs nanoamps, not 59 uA (or 250 uA held).
- `CONFIG_APP_BOARD_IGN_EXT_PULLUP` now settable: n for a board with S4R3 removed; `CONFIG_APP_IGN_PULSED_PULLUP` (default y) then applies.
- In an ignition sleep the key-off is found by the 5 s rail poll instead of an interrupt.
- Status: builds; not run on hardware. Boards with S4R3 fitted are unchanged.

### Accelerometer sleep rate setting
- The accelerometer now samples at 12.5 Hz while asleep (was 52), about 20 uA less parked; `CONFIG_APP_ACC_SLEEP_ODR_HZ` takes 52, 26 or 12 (12.5 Hz).
- Status: knock wakes bench-tested at 26 and 12.5 Hz.

### A parked unit no longer wakes every 30 s
It sleeps until an interrupt, a report or the hourly pass.
- `CONFIG_APP_TOW_IMU_WAKE` (default y): the accelerometer watches for the slow tilt around the sleep-entry reference. `CONFIG_APP_TOW_POLL_S` polling runs only off centre, with a tow alert latched, or for `CONFIG_APP_TOW_TILT_DEG` under about 6.
- The 30 s backup rail poll is gone; the module's ignition pulse reports a cut. The rail is still read on every pass, so the return of car power can take up to an hour to be reported.
- The low-battery lockout check likewise runs on whatever pass comes next.
- Status: builds and host-tested; not run on hardware.

## 0.4.137

### Key on with the engine off no longer streams
A noisy GNSS speed (3 km/h or more) counted as the engine running, even with the key off, and the verdict survived sleep, so a key-on at 12 V could stream at full rate.
- Movement now only keeps a running verdict; it takes rpm or the rail at `APP_ENGINE_RUNNING_MV` to start one. The verdict cannot start with the key off and is cleared on sleep entry.
- A drive that begins with the alternator cut and no rpm reports at the key-on interval until the rail reaches the threshold.
- `CONFIG_APP_IGNITION_ON_SLEEP_INTERVAL` default 30 -> 60 (a server `ignition_on_sleep_s` still overrides it).
- Without rpm, a rail under `APP_ENGINE_RUNNING_MV` ends the verdict after 120 s of fresh fixes showing standstill (was 300 s); 300 s stays where the speed is unknown. A fresh rpm still decides on its own.
- Status: engine verdict host-tested; the 60 s interval seen on the bench.

### Key on with the engine off sleeps between reports
It drew about 33 mA all the time; now the receiver and the other rails go down between reports.
- The GNSS backup supply stays on while the key is on, whatever the server setting or off window.
- It sleeps 15 s after the key-on record instead of after a full batch (`APP_BATCH_SIZE`) of intervals; engine-off records no longer wait for a batch.
- Each report takes a fresh fix, up to 15 s; after a failed search it tries less often, down to every 16th report, and reports the last position between.
- The rail is read every 5 s for engine start. Key off and an impact wake it at once; a key-off has to hold 5 s, so the starter's dropout is not one.
- OBD: the session closes between reports, so RPM and fault codes are only checked with each report.
- The modem stays registered and uses PSM where granted. Intervals under 30 s stay awake as before.
- Status: run on the bench, two 60 s cycles: 0.15 mA at the 4.2 V rail asleep, about 1.1 mA over a cycle with a short wake and 12 mA over one with about 16 s of GNSS.

## 0.4.135

### A thread stack overflow now leaves a `fatal:` note
The hardware stack guard's fault escalates to a HardFault that TF-M takes and halts on, so `fatal.c` never ran and the next boot said plain `rst=wdt`. After a watchdog reset with no other note, the first init (before any thread refills its stack) now reads the INIT_STACKS pattern left in each thread's stack; one with under 96 bytes left gives `rst=wdt+fatal:2@sysworkq` (or `@main`, `@log`, `@t<stack size>`) and the usual ERR line, marked as read from the stack fill.
- `CONFIG_APP_STACK_NOTE` (default y, needs `INIT_STACKS`; selects `THREAD_MONITOR`): about 480 bytes of RAM on the car build (146384 of 154264 used). Nothing is logged while it works.
- A frame bigger than what is left is stopped before it writes, so that overflow leaves margin and is not caught.
- Note: `CONFIG_INIT_STACKS=y` switched `APP_ISR_STACK_MARK` off (it depends on `!INIT_STACKS`).
- Status: arm-compiled (car fragment) and host-tested; not run on hardware.

### Kernel heap halved
- `CONFIG_HEAP_MEM_POOL_SIZE=8192` in `prj.conf` (was 16384), for every board: 8 KB of RAM freed on the car build. The only users are lte_lc and getaddrinfo, about 2.5 KB worst case (estimated, not measured).
- Status: arm-compiled only; not run on hardware.

## 0.4.134

### Log thread stack margin is reported
A log thread stack that runs thin used to show only as a silent freeze. Its unused stack is now read once a few minutes after boot and once on sleep entry; under 25 % unused (512 of 2048 bytes) gives one `log thread stack low: N of M bytes unused` warning.
- `CONFIG_INIT_STACKS=y` in `prj.conf` (the unused count needs the stack fill); no extra RAM. Nothing is logged while the margin is healthy.
- Status: arm-compiled only (v4.0p2 car fragment); not run on hardware.

## 0.4.133

### Log thread stack 768 -> 2048 bytes
The log thread's 768-byte default is too small for the capture backend's repeat flush: a bench stress run (30 identical warnings with negative numbers, then a different long line) peaked at 776 bytes, and a 768-byte image HardFaulted on the ordinary sleep-entry log burst. That fault comes from TF-M, so no crash note is kept and the unit resets as a plain `rst=wdt`, the same signature as the car's unexplained freezes.
- `CONFIG_LOG_PROCESS_THREAD_STACK_SIZE=2048` in `prj.conf`, for every board. The system workqueue was already 2048.
- Costs 1280 bytes of RAM.
- Status: bench-measured (2048 passed the same run); not yet run on the car.

### A failed reconnect reports the real error
`transport_open` and the send retry read `errno` after closing the socket, so a failed connect or retry could return the close's error, or 0, and look like success. They now keep the error from the failing call.

## 0.4.132

### Weak-signal send hold
The car's firmware has frozen inside a socket send (`rst=wdt+mc:send`) with the serving cell at -119 dBm / SNR -8 just before a cell change. While the signal is that weak an ordinary send is not made: its records wait in the backlog, as an outage's do, and go when the signal recovers.
- `xwr` (`APP_WEAK_HOLD_RSRP_DBM`, -140..-100 dBm, **0 = off**), `xws` (`APP_WEAK_HOLD_SNR_DB`, -20..5 dB) and `xwm` (`APP_WEAK_HOLD_MAX_S`, 5..600 s, default 60). Held when the RSRP **or** the SNR is at or below its threshold.
- `APP_WEAK_HOLD` (default n) is only the built default: the hold is off until `xwr` is set.
- The drive stream and an awake vehicle's sends. Not parked wakes, FOTA, commands, ignition-change records, or any send with an alert queued.
- After `xwm` of holding one send goes out anyway; the hold stays off for 5 s, then can start again.
- The signal is read every 10 s while it is on; a reading older than 20 s holds nothing. Nothing is logged.
- Status: host tests (`tests/test_weak_hold.py`); server columns `weak_hold_rsrp_dbm`, `weak_hold_snr_db`, `weak_hold_max_s` (migration `2026-11-21_weak_signal_hold.sql`); not run on hardware.

### A watchdog reset names the modem call it froze in
A freeze in registration loss or a weak cell that ends in a plain `rst=wdt` (no stall note, no freeze note) left nothing to go on: the CPU was stuck where the watchdog's early warning cannot run, probably in the modem library. Every call into it now leaves a mark in retained RAM and clears it on return; after a watchdog reset, a lock-up or a crash that left one set, `rst=` carries `mc:<name>`.
- `APP_MODEM_CALL_MARK` (default y): marks the socket calls, `nrf_modem_at_*` (named by the command's first four letters), `lte_lc_*`, modem library init and shutdown, `nrf_modem_gnss_*` and the lte event handler (by event type). 64 bytes of RAM, a few stores per call, nothing logged while it works.
- Tokens: `mc:send`, `recv`, `conn`, `sock`, `close`, `opt`, `dns`, `poll`; `mc:at-cfun` and so on; `mc:lte-normal`, `lte-offline`, `lte-func`, ...; `mc:lib-init`, `lib-shut`; `mc:gnss-start`, ...; `mc:hnd-reg`, `hnd-psm`, `hnd-cell`, ...
- Nothing is added when no call was set, or after a power cut or pin reset. With several set it names the newest, and the boot log lists it as an ERR line.
- The server reads it: `Rebooted (watchdog, stuck in modem send)`.
- Status: host tests (`tests/test_modem_call_mark.py`, `tests/test_dbglog.py`); built for v4.0p2, v3.3 and v3.4; not run on hardware.

## 0.4.130

### A flat car battery puts the unit into a lockout

A parked unit whose car battery reads under the power-off level (`xbp`, 11.8 V) at a timed wake used to skip the send and carry on with the accelerometer, tilt and timer wakes armed. It now goes dark until the key is on and the rail is back.
- Never on the backup module: a rail in the backup band skips it as before.
- Modem powered down, every rail and the GNSS backup supply off, accelerometer and gyro in power-down, INA228 shut down.
- The ignition is the only interrupt left armed: no movement or tilt wake. The rail is read every 40 s, and a rail back at `xbp` ends the lockout without the key.
- On a key wake it does nothing but read the rail every 2 s while the line is on (and 5 s after it drops, for the starter). At or above `xbp` it carries on as a key-on; line off with the rail still low, it goes back to sleep.
- Checked on every sleep pass (the 30 s tilt poll) and on every key wake, as well as at a timed wake.
- Status: builds for v3.3; not run on hardware.

### Track mode is gone; the drive stream's accelerometer is tunable
Track mode (`APP_TRACK_*`, the server's `track=`, `tm=`/`acc=` records, `TRACK_MODE.md`) is removed; the drive stream does what it did. Units on an old image may still send `tm=`/`acc=` records and a server may still send `track=`: both are ignored.

- `xim` (`APP_DRIVE_STREAM_IMU_MS`, 0..5000, **default 0**): longest gap between accel/gyro readings (`ax`..`gz`) in streamed records; 0 = every record. Was 900.
- `xia` (`APP_DRIVE_STREAM_ACCEL`, default y): accel/gyro in the stream at all; 0 leaves them out and does not read the sensor for them.
- `xic` (`APP_DRIVE_STREAM_IMPACT`, default y): with `xia` 0, the next streamed record after a detected impact carries `ax`..`gz`; the impact alert is unchanged (peaks, gyro, duration).
- `tu=`/`tb=` order: `... xds xdi xim xia xic xdd xns xrp xlw`; `xtp` is gone.
- The `ap=` settings field keeps its fourth (track) value, always 0.
- Status: host tests (`tests/test_imu_gate.py`, `tests/test_tunables.py`); built for v4.0p2 and v3.3; not run on hardware.

## 0.4.129

### The drive stream uses about half the data
In November the car's SIM counted 128 MB in 16 days, about 500 bytes for each of 233,000 streamed records: one datagram a record, a full envelope and headers on the way up, and the server's whole settings (80 bytes) in every reply. Four changes, for the stream that runs as fast as it can; at an interval of a second or more it still sends one whole record a datagram.

- Up to four records in a datagram (`APP_DRIVE_STREAM_BATCH`), sent early enough that the gap between datagrams stays under 900 ms (`APP_DRIVE_STREAM_BATCH_GAP_MS`): four at 6 records a second, two or three at the car's usual 4, one below 2. The live view moves at least 1.1 times a second (1.5 on the bench at 3.8).
- Each record after the first is a delta against the one before it in the same datagram (`APP_DRIVE_STREAM_DELTA`): what has not changed is left out and the server puts it back (`rst=`, the cell group, `rid` and the rest go as usual). Nothing is carried between datagrams.
- The server answers with just `1,<interval>,<movement_alarm>[,commands]` unless the settings changed, the unit has just booted, or a minute has passed (server/tracker/reply_policy.py).
- The accelerometer and gyro are in a record about once a second (`APP_DRIVE_STREAM_IMU_MS`); the other records have no `ax`..`gz`.
- Needs the server's `deltarec.py` and `reply_policy.py` (both deployed to t first). Together an estimated 55 % off the bytes per record at 3.9 records a second (from the car's own records, not measured on the air); the rest is the stream's rate (`xdi`).
- Status: host tests (`tests/test_stream_batch.py`, `tests/test_record_delta.py`, which also holds the C encoder to the server's reference byte for byte; mutation-checked) and the server's; built for v4.0p2, v3.3 and the Traccar transport; bench-run on v4.0p2 for 3.4 minutes at 9.5 records a second and 3 minutes at 3.8, with a made-up position and network and every record read back through the server's decoder (1,800 and 300: no differences); not run on the car, nor on its K wire.

## 0.4.128

### Whether the interrupt stack ran out before a reset
If the 2 KB interrupt stack overflows, the secure side takes the fault and halts the CPU, and the hardware watchdog resets the chip up to 12 s later: the next boot says plain `rst=wdt` with no note, which is also what a stopped kernel timer looks like. The stack is now filled with a pattern at every boot and read back after the next reset, so the two can be told apart.

- `rst=` ends with `isr:<bytes>`, the deepest the handlers went, after a reset nothing planned (watchdog, lock-up, or a crash, stall or freeze note) and after any reset when the peak was half the stack or more. Those also log `previous boot: interrupt stack peak <n> of 2048 bytes`, marked `(full)` within 128 bytes of the limit. A reboot with a low peak says nothing.
- `APP_ISR_STACK_MARK` (default y, not with `INIT_STACKS`): a 2 KB fill at boot and about 40 bytes of RAM. A power cut, a pin reset or a new image leaves nothing to read, so the first boot after an update is silent.
- Status: 29 host tests for the pattern and the wording and 18 for the `rst=` composition (mutation-checked); built for v4.0p2, v3.3 and Traccar; bench-run on v4.0p2 with a 1304-byte excursion in a handler (read back as 1304), a stalled thread (672 after a minute of modem activity) and a deliberate overflow (2048, full). Not run on the car.

### A stalled modem no longer stops the stream recording
A send the modem would not take blocked the loop that builds the records for up to 10 s, 15 with the reconnect, leaving a hole in the track that neither the backlog nor the flash could fill.

- While the drive stream runs, a send not taken within `APP_DRIVE_STREAM_SEND_TIMEOUT_MS` (2000; 0 keeps 10 s) is given up: its records wait in the backlog, nothing counts as a failed send, and the next send tries again. The third timeout in a row replaces the socket, as the 10 s one did on its first. Track mode and sends outside the stream keep 10 s.
- Status: host tests (`tests/test_send_policy.py`, mutation-checked); built for v4.0p2, v3.3 and the Traccar transport; not run on hardware. The 2 s is a guess from the slow sends seen (2 to 9 s succeeded, four stalled to the 10 s limit).

## 0.4.127

### Where the CPU was when the watchdog catches a frozen kernel
A watchdog reset that no thread's missed kick explains (the car's three on 2026-11-16: plain `rst=wdt`, 12 to 13 s after the last datagram) means the kernel's timer stopped. The hardware watchdog's early warning, about 60 µs before the reset, now records where the CPU was.

- Next boot: `rst=wdt+fz:<pc>/<lr>[/i<irq>]` and five `previous boot froze:` log lines: the interrupted code's registers, the active and pending interrupts, the system timer's registers and the stack above the frame. Look the addresses up in the map file of the image that was running. `APP_WDT_FREEZE_CAPTURE` (default y) leaves the driver's own watchdog interrupt out (`WDT_NRFX_NO_IRQ`) and takes the early warning at the highest priority; nothing runs while the unit does.
- Reach, measured on the bench: a handler stuck at the system timer's level or below, or a thread under BASEPRI 0x40 or more, leaves a note. A handler at the modem IPC's level (hardware level 1), `irq_lock()`, PRIMASK and a lock-up leave none, so no note after a watchdog reset rules the first group out. A thread that stops kicking still gets the 32 s callback and its `stall:` note, unchanged.
- Status: 33 host tests (`tests/test_freeze_note.py`, mutation-checked); built for v4.0p2 and v3.3; bench-run on v4.0p2 with eight deliberate freezes, one per boot, and five minutes of normal running with no stray reset. Not run on the car.

### OBD PID selection and supported-PID scan
The unit sends only the OBD PIDs it is told to, and reports which PIDs the car supports.

- Default is engine speed and coolant temperature (`APP_OBD_PIDS`, `"0C05"`): `orpm`, `ormin`, `ormax`, `oravg`, `ocl`. The server overrides it with tunable `xop` (up to 12 PIDs as concatenated 2-digit hex in the order wanted, e.g. `0C050B`; also in `tb=`). Bad or unknown PIDs are ignored; an empty result falls back to the default.
- The 16 existing keys keep their names and scales and are sent only when their PID is selected (`ormin`/`ormax`/`oravg` with `0C`, `omil`/`odtc` with `01`, `ofs` with `03`). Other PIDs from the catalogue (`obd_pids.h`, 55 PIDs) go as `o<hex>=<int>`, e.g. `o0B=95`.
- Engine speed, vehicle speed, the status word and the fields an `APP_OBD_ALERTS` rule names are still read, but sent only when selected. Only supported PIDs are asked for; the support chain (PID 00, 20 ... C0) is read at session open.
- `os=<0|1>` rides every reply. A change to `os=1` asks for one scan: once the engine is running (RPM > 0) the support words are read afresh and sent once as `osp=<hex>` (8 digits per 32 PIDs, trailing zero words trimmed). Nothing is sent if PID 00 gets no answer (retried every 30 s). One scan per request; a request still repeated 30 min after its answer is made again. Kept in memory only.
- The K-wire is the only OBD path; the CAN transceiver has no OBD request code.
- Status: 161 host tests (`tests/test_obd_pids.py`, `tests/test_tunables.py`); built for v4.0p2 and v3.3; not run on hardware.

### Pending server commands no longer fill up with repeats
A waiting copy of a setting that rides every reply (`gw=`, `le=`, `os=`, and any added later) was kept beside the newest one, so a burst of replies filled the 128-byte buffer and each further reply logged `server command dropped, no room`, with a real command able to be the one dropped.

- A waiting `key=value` item is dropped when the newest reply carries the same key; a bare command is kept once. `fota=`, `track=`, `gb=`, `im=` and `gx=` still go whatever the newest reply says. The warning stays for commands that really do not fit.
- Status: host tests (`tests/test_cmd_merge.py`, mutation-checked); built for the car's configuration; not run on hardware.

## 0.4.125

### GNSS backup supply: a separate rule on the backup module
The receiver's backup supply can follow its own off rule while the unit runs on the battery backup module; regular power is unchanged.

- `gx=<def|off|from-to>` rides every reply (UTC hours 0-23, may wrap midnight, from != to). `def`: on backup power the `gw=` window and fixed hour apply as on regular power. `off`: on backup power the supply is never dropped by window or fixed hour. `from-to`: on backup power only this window applies, not `gw=` and not the fixed hour.
- Default until a reply says otherwise (and for a server that never sends it): keep on, as `gx=off`. Kept in memory only. Applied silently. `gb=0` holds the supply off in every mode.
- On backup power a dropped GNSS backup supply is not raised again until a fix needs it (a server `gb=1` waits for the receiver's rail).
- Status: host tests in `tests/test_backup_cutoff.py`; built for v3.3 and v4.0p2; not run on hardware.

### Installation mode
A unit being fitted (no 12 V, no antenna yet) can be put in installation mode from the app: it holds a connection, raises no alerts, and answers `instreport` and `instenable`.

- `im=<0|1>` rides every reply; the unit converges on it, at runtime, without a reboot. Kept across soft resets in a checksummed `__noinit` note; power loss falls back to `APP_INSTALL_MODE_DEFAULT` (n) until a reply says otherwise. `APP_INSTALL_MODE=n` leaves the code out.
- In the mode: no sleep or PSM, the modem is retried forever, a status record goes every 10 s (`im=1`) and its reply is read; every alert is dropped at `alert_enqueue()` except the install check's. A part that fails to come up (modem, TLS, GNSS) is noted and retried every 30 s, never fatal.
- `instreport`: quick self-test sent as `ir=<name>:<1|0|->;...` (v12 ign gps3v3 can3v3 k3v3 k12v can imu ina modem gnss flash backup; rails only tested with 12 V present) and one alert "Install check: N ok, M failed: ...". Repeatable.
- `instenable`: up to 120 s for a GNSS fix while still polling; `ie=1` and back to the tracker, or `ie=0:nofix` / `ie=0:gnssfail` and stay.
- No FOTA check runs in the mode.
- Status: 22 host tests (`tests/test_install.py`); built for the v3.3 bench profile with the mode on and off; not run on hardware.

### Records buffered in the flash are marked
A record that waited in the external flash backlog is sent with `fl=1`, and the server stores it as `log.flash`, so the use of the tier can be counted over time.

- Server: nullable `log.flash` column (migration `2026-11-12_log_flash.sql`); the tag is left off rather than failing a datagram that has no room for it.
- The unit also sends `fc=<n>`, the erase cycles of the flash log's most used sector (rated 100,000), whenever it changes and once the log has been opened, which now happens at boot (reading the sector headers, writing nothing; about 0.4 to 0.8 s estimated, not measured) rather than at the first spill; a failed open is left for the first spill to retry; the server keeps it on the device row (`flash_cycles`, `flash_cycles_at`, migration `2026-11-12_device_flash_cycles.sql`) and in `/devices`.
- The unit also sends `fe=<n>`, the sectors erased since the chip was new (2016 per lap, so `fc` is `fe` / 2016), because `fc` stays 0 for the whole first lap; server column `device.flash_erases` (migration `2026-11-16_device_flash_erases.sql`) and `flash_erases` in `/devices`.
- Status: host-built only; not run on hardware.

### Flash chip put to sleep on every board that has it
The external flash is put into deep power-down at boot whenever the board has it (`APP_BOARD_HAS_EXT_FLASH`), not only when the backlog is built. Before, a unit with the chip fitted and `APP_FLASH_BACKLOG` off never parked it, and it sat in standby (5 to 24 uA) for as long as the unit was up.

- The driver is built for the board's chip; its reads, programs, erases and probe stay behind `APP_FLASH_BACKLOG`. With the backlog on, nothing changes: a session still ends with the power-down command. Boards without the chip are unchanged (the car's image has the same section sizes as 0.4.120's).
- A chip stuck busy still refuses the power-down; not handled.
- Status: host tests (the driver against the chip model, and a build without the backlog; mutation-checked); built for the bench, for the v4.0p2 config with the backlog off, and for the car. Bench-run on v4.0p2 with the backlog on: the chip is in deep power-down after boot, after the modem's first attach and send, and in the sleep loop. The backlog-off build is not run on hardware.

## 0.4.120

### System workqueue stack 1152 -> 2048 bytes
The system workqueue overflowed (`rst=sw+fatal:2`) when the modem registered on a network that grants PSM in the attach (O2): lte_lc then dispatches the PSM update inline on that thread, and the app's `PSM: granted` WRN goes through the log core and the capture backend on the same stack, about 1.1 KB deep with `LOG_MODE_IMMEDIATE`.

- `CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048` in prj.conf (+896 bytes of RAM; the car's build has 8.6 KB free). Production logs deferred, so it never formatted on that stack; the bump covers any build that does.
- Status: built for the bench and for the car's config; bench-run through three O2 attaches with the PSM grant, no fault.

### Fatal report names the thread
For a stack overflow the registers are junk (the hardware cannot push a frame onto a stack that has run out), so `fatal:2@<pc>` placed nothing. The note now also keeps the faulting thread and its stack size, and the next boot's ERR line prints them (`... thread 0x20020238 (sysworkq), stack 2048 B (overflow: pc/lr invalid)`). `rst=` is unchanged.

- The note's layout changed, so its magic did: a note left by an older image is ignored.
- Status: 51 host tests (`tests/test_fatal.py`) pass; built; not seen on hardware, nothing has crashed since.

### v4.0p2 board profile
`CONFIG_APP_BOARD_L0DESTAR_V4_0P2` (board id `v4.0p2`) for `hardware/l0destar_v4.0p2`: its own pin map, the SPI flash on by default, no L wire; the options are v4.0's.

- A unit with no CAN parts sets `APP_PIN_CAN_SCK`, `_SDI` and `_SDO` to -1, so the flash's bus is its own.
- Status: built; bench-run on one unit (I2C, GNSS and the K rails answer; the flash chip's ID is read at every boot); the backlog has not spilled to the flash yet.

### Flash chip checked at startup
The flash chip's ID is read once at boot and the console says so (`flash backlog: chip ready, ID C2 28 17 (MX25R6435F)`). A chip that does not answer is logged and queued as an alert at `APP_HW_FAULT_PRIORITY` (default 1), like any fitted part that did not answer at boot, instead of being found at the first outage that needs it.

- Said once per boot from the main thread's startup, next to the INA228 and accelerometer checks, and it counts as the boot's one flash alert, so the first spill does not repeat it. The tier is left as it was: that spill asks the chip again.
- On a bus shared with the CAN controller the ID is read when the CAN rail first comes up; if it never does, nothing is said, as before. Builds without the flash tier are unchanged.
- Status: 21 new host tests (the driver against the chip model, the tier's alerts), mutation-checked; bench-run on v4.0p2, after a pin reset and after a cold start, both read `C2 28 17`; the failure path is host-tested only.

## 0.4.118

### Settings changeable from the app
Fifteen build-time settings can now be overridden per unit from the app; the Kconfig value is the start value.

- Sent on every reply as `tu=<code>:<value>;...` (`tu=-` for none) and held in RAM: the unit's overrides always equal the pairs listed, so a key left out goes back to its built value, and a value out of range or an unknown code is ignored.
- `xtt` tow tilt 0..30 deg, `xpi` parked impact 300..2500 mg, `xii` immediate impact 0..1200 mg, `xap` accel alert priority -2..2, `xab` alert backoff 0..86400 s.
- `xoa` OBD alert rules (up to 120 chars, taken up at the next key-off), `xis` ignition-on sleep 10..600 s, `xbw` battery warning 11000..12500 mV, `xbp` power-off 10500..12200 mV (kept at least 100 mV under the warning level).
- `xds` drive stream off (cannot switch on a build without it), `xdi` stream interval 0..900 s, 0 = as fast as possible (read when a stream starts; from 30 s the link is released between sends and PSM is allowed; replaces `xdh`/`APP_DRIVE_STREAM_HZ`), `xtp` track period 200..5000 ms, `xdd` backlog drain 1..600 s, `xns` network search 60..86400 s, `xrp` reply poll 5..600 s, `xlw` LED on accel wake.
- NULL on the server = the built value. One log line per change ("tu: xtt 6 -> 8"). Reply buffers grew to 512 bytes so the token is not cut.
- The unit also reports its built values once per boot as `tb=` (with `fw=`/`bd=`, same grammar, `xoa` commas as `|`) so the app shows the real value instead of "default".
- Status: host tests pass; built; not run on hardware.

### No false "Command acknowledged: gnssbk"
The off window's own switch-off came back as `gb=0` and was acked as if the user had sent it. The first `gb=` after a boot (the unit catching up with the server's mirror of its own cut-off) was acked too, which showed after every update. Only a real user change is acked now; status: built, not run on hardware.

### Hold breaker removed
The hold breaker (`AT+CFUN=20/21` cycling to break an LTE RRC hold) is gone; it was never any use.

- `APP_HOLD_BREAK` and its `_PROBE_S`, `_WINDOW_S`, `_REG_S`, `_MIN_KMH` and `_STICKY` options are removed, with `holdbreak.c`, `crumb.c` (the breaker's reset note) and their host tests. A `remote.conf` that still sets them fails the build.
- The car was built without it, so the image does the same as before.

## 0.4.116

### Status LEDs can be switched off
One global switch for all the status LEDs, settable from the app.

- `APP_LEDS` (default `y`) is the value a unit starts with; the server sends `le=<0|1>` on every reply and replaces it. Off drives every LED pin low and stops the pattern timers.
- `remote.conf` sets it off for the car; its server setting must be off as well, or the first reply turns the LEDs back on.
- Status: built; not run on hardware.

## 0.4.115

### GNSS backup off window
The server can set a daily window (for example 00:00 to 07:00) in which the receiver's backup supply stays off, even when the car is driven.

- The window is sent on every reply as `gw=<from>-<to>` (UTC hours, may wrap midnight) or `gw=off`, and is not kept across a reset. A parked unit drops the supply before the sleep that would reach the start, and a key-on inside the window does not bring it back; the next key-on after the window does.
- With no clock the supply is held, as with `APP_GNSS_BACKUP_OFF_UTC_HOUR`, which still applies on top.
- An explicit `gnssbk=1` inside the window lasts only until the unit next sleeps.
- Status: host tests pass; built; not run on hardware.

### No alert when the unit drops the GNSS backup supply itself
The "gnss backup supply OFF" alert is now sent only when a server command switched off a supply that was up, not when the cut-off hour or the off window did it and the server's mirror of that came back.

## 0.4.113

### Backlog drains have a time budget
A wake sends the backlog for a set time instead of a fixed number of rounds, and a planned restart sends it first.

- **Parked wakes** (after key-off, timed wake) send round after round for up to `APP_DATABUF_DRAIN_S` (60) seconds, about 800 to 1,500 records. A drain also ends when the backlog is empty or the link stops answering. A timed wake also stops at an ignition or movement; after key-off only the ignition stops it, so movement is noticed when the drain ends.
- **Planned restarts** (the reboot command, a firmware update) send the backlog first, for up to `APP_DATABUF_REBOOT_DRAIN_S` (20) seconds, while the modem is still on. A watchdog or fault reset does not: the RAM is gone.
- Status: host tests pass; built; not run on hardware. What a drain costs the battery is an estimate (under 1 mAh per 60 s), not a measurement.

### Log lines are kept until the server has them
Captured warnings and errors (`L,` lines) are no longer lost with a datagram, and survive a warm reset.

- **Held until answered.** A sent line stays in its ring until the server's reply, as a record does; with no reply in `APP_ACK_TIMEOUT_S`, or when the socket closes, it is pending again. One batch is out at a time. A late reply can leave a line twice in `device.log`.
- **Kept over a reset.** The rings sit in no-init RAM under a checksum, so a watchdog reset, a fault or a reboot keeps what had not gone out. It is sent after the restart with an uptime of 0 (`up=0.000` in `device.log`). A power cut or a pin reset (the debugger's `reset.sh`) still loses it, and a block that is not plainly intact starts empty.
- **Planned restarts** send the pending lines first (up to 4 datagrams), then the backlog.
- Status: host tests pass; built. On the bench a software reset kept the lines and they arrived as `up=0.000`; a pin reset wiped RAM and the block started empty, as designed. The planned-restart send was not run on hardware.

### Flash backlog
For boards with the chip; off in every conf.

- Every flash session after the first reads the chip's ID first. A chip that is not the one expected, has stopped answering, or has stopped writing after repeated failures raises one alert a boot (priority 0, "flash backlog: ..., RAM backlog only") and the unit carries on with the RAM backlog. A bus that is not free (CAN rail down), the wear limits and unreadable records raise none.
- The backlog gets the first 2016 sectors (`APP_FLASH_BACKLOG_SECTORS` 2016, was 2048); the last 32 (128 KiB) are set aside for log lines, which do not use them yet.
- `selftest` reports the flash as n.a. when the bus is not free, not as a failure.
- `gnss_module_version()` is declared on every board; the v3.x builds called it undeclared.
- Status: host tests pass; built, and built with the tier on; not run on hardware (no chip yet).

## 0.4.112

### Network scan command

- `netscan` makes the unit sweep every band (GCI extended-complete search) and send one `F,scan,` line: operator, TAC, cell, EARFCN, RSRP and RSRQ of every cell heard, other operators included, cells it heard but could not identify (weak ones, e.g. O2 B20 at home) are listed as `?:0:<PCI>:<earfcn>:...`, strongest first. `APP_NETSCAN` (default y), `APP_NETSCAN_TIMEOUT_S` (180).
- Server: kept on the device row (`net_scan`, `net_scan_at`; migration `2026-11-04_device_net_scan.sql`) and returned by `GET /api/1.0/devices` as `net_scan`.
- A sweep holds the radio for tens of seconds to minutes and can drop the connection.
- Status: built, not run on hardware.

### Report commands

- `selftest`, `status`, `gnssstat`, `backlog` (`backlog=flush` also sends the stored records) and `logdump` each answer with one `F,rep,<name>,<text>` line; `sleep=<s>` (10-86400) sets the next timed wait once.
- `selftest` is light: battery, accelerometer, modem, GNSS receiver (no fix awaited), backlog flash where fitted. Each switched rail (aux, obd, can, k) that is off is turned on, checked and turned off again; one in use is only checked. A failure raises an alert.
- Server: newest answer per device and name in `device_report` (migration `2026-11-04_device_report.sql`), returned as `reports` by `GET /api/1.0/devices`.
- Status: built, not run on hardware.

### GNSS backup supply held by the server
The supply no longer survives a reboot from RAM (which moved with every image,
so an update brought it back on).  The server keeps the state and sends it.

- **Wire.**  `gb=<0|1>` on every reply once known.  The first after a boot is
  applied silently; a later change alerts, reports `ak=gnssbk`, and turning it
  on makes the next wake search for a fresh fix.  Off is held until the
  ignition comes on.  The API's `gnssbk=<0|1>` only sets the server's value.
- **Server.**  `device.gnss_backup` / `gnss_backup_at` replace the `gnss_backup`
  history table (`migrations/2026-11-04_device_gnss_backup.sql`, which drops it).
  `GET /api/1.0/devices` gains `gnss_backup`.
- A gb= that matches what the unit already does (the supply the ignition turned on) is not announced.
- Boot is no longer reported as a change: 0.4.102's came-up-on note overrode the
  server's "off".
- **`gpsfix` command.**  The next wake with a network searches for a fresh fix,
  without touching the backup supply (`ak=gpsfix`).  The answer is an alert "apple: <lat>,<lon>" with an Apple Maps link once the search is done, "gps fix: none found" otherwise.
- Status: built, not run on hardware.

### Applied settings and command acks
The unit now says what it is running and which commands it has run, so the app
can show a change as landed.

- **Wire.**  `ap=<int>:<ma>:<backup>:<track>` on the first record after a boot
  and whenever one changes; `ak=<name>|...` for the commands run since the last
  record (`int`, `movealarm`, `track`, `movereset`, `locate[now]`,
  `tomtom[now]`, `fota`, `config`).  No new Pushover alerts.
- **Server.**  Both sit on the `device` row (`ap_*`, `ack_cmd`, `ack_at`;
  `migrations/2026-11-04_device_applied.sql`).  A restart with `rst=sw` and the
  same `fw=` is filed as a `reboot` ack.  `GET /api/1.0/devices` gains
  `applied`, `last_ack`, `pending` and `uptime`.
- `POST /config` refuses unknown keys and `int` / `backup` of 1 to 9 (0 or 10+);
  so does an `int=` command.  Commands queued for more than 6 hours are dropped.
- Host tests pass; the firmware builds and has not been run on hardware.

## 0.4.100

### GNSS backup supply changes reported
The receiver's backup supply (V_BCKP) is switched by the unit, at boot, by the
overnight cut-off and with the receiver's rail.  Each change now reaches the
server, so how long it was held can be read back.

- **Wire.**  `bk=<state>:<age_s>|...` on the next record, oldest first: the age
  is how long before the record was built the change happened, so a midnight
  cut-off told by a morning key-on is still dated midnight.  The first record
  after a boot reports the state it came up in.  Boards with no switched
  supply send nothing.
- **Server.**  New table `gnss_backup` (`device_id`, `at`, `on`), created by
  `migrations/2026-11-03_gnss_backup.sql`; apply it before the server that
  writes it starts.
- Up to six changes wait for a record; a full list loses its oldest.
- **Reboots keep it.**  A supply that was dropped when a warm reset hit (an
  update's reboot, a watchdog reset) stays down: the startup fix raises it with
  the receiver's rail and it is dropped again once the rail lets go, and
  after every later fix, until the ignition comes on.  A power loss comes up on.
- Host tests pass (`tests/test_backup_log.py`, `test_parsing.py`); the database
  tests were not run, and the firmware has not been run on hardware.

### The version on the device row
The server keeps each device's firmware and board on its `device` row (`fw`,
`board`), written when either changes, so they no longer need a look through
`log`.

- **Server.**  `migrations/2026-11-01_device_fw_board.sql` adds the columns and
  `tools/backfill_device_versions.py` fills devices that have not reported
  since (only empty values, shows its plan unless told `--apply`).  The device
  list, the API's device list and status, and `tools/device.py` read them from
  the row.
- A build that names no board leaves the row's board as it was.
- Server only, no firmware change.  The server tests pass, and the migration
  and backfill ran on a copy of the live schema.

### Flash backlog
A long outage thins the 32-slot RAM backlog to a coarse track.  With an
MX25R6435F fitted, the overflow goes to the flash instead and is sent first when
the link is back: five to eight hours at a record a second.

- **Options.**  `APP_BOARD_HAS_EXT_FLASH` and `APP_PIN_FLASH_SCK/SDI/SDO/CS` say
  the part is there (no board profile does: the v4.1.x designs are not in the
  repository).  `APP_FLASH_BACKLOG` (`y` once it is), `_SECTORS` 2048, `_GAP_S` 1,
  `_MAX_CYCLES` 100000, `_MAX_OPENS_PER_HOUR` 2400.
- **Wear.**  The chip is rated for 100,000 erases a sector.  The log only
  appends, erases a sector only to write it again, goes round in order and
  carries on where it was after a reset, so wear is level: 56 years of a record
  a second round the clock, centuries at the car's real driving.  Nothing is
  rewritten in place (no pointer, no sent flag).  A cycle limit and an hourly
  limit stop a fault going further, and three failures in a row stop writes.
- **Chip.**  Deep power-down at boot and between uses.  Sends only read, page
  program, sector erase, write enable, status reads, ID and power-down; refuses a
  protected chip or another part.
- **Limits.**  The queue lasts one boot.  A flash on the CAN controller's bus
  pins (v4.1.2) is only touched while the CAN rail is up, which nothing raises
  after boot, so there it only parks the chip.  `databuf_count()` includes the
  flash; the hold breaker's "backlog nearly full" test uses the RAM part.
- Host-tested (the log, the driver against a model of the chip, the backlog) and
  built with and without it.  Not run on hardware.

## 0.4.98

### The board in the telemetry
The first record after every boot carries `bd=<board id>` (`v4.0p1+kline`) beside
`fw=`, as does a settings-sync record, and the reply to `config` says
`board=`.  The server stores it as `log.board` on every row, carried forward
while `fw` is the same.

- **Server.**  `migrations/2026-11-01_log_board.sql` adds the column.  For
  firmware that does not send `bd=` the server reads the board from the image it
  published at that version, and `tools/backfill_board.py` does the same for
  rows from before (only empty boards, shows its plan unless told `--apply`).
  The API's device list and status, and `tools/device.py`, show it.
- Traccar units send it as `board`.
- Built for the car and a Traccar unit; the server tests pass, and the
  migration and backfill ran on a copy of the live run structure.  Not run on
  hardware.

## 0.4.97

### v4.0p1: a board profile for the first v4.0 prototype
`APP_BOARD_L0DESTAR_V4_0P1` (`board=v4.0p1`) is the first v4.0 prototype
(`hardware/l0destar_v4.0_prototype1`): v4.0's pin map and options under a board
id of its own, so a FOTA image is only taken by the revision it was built for.
Boards fabricated before `GNSS_BCKP_EN` and `L_SENSE` moved keep their overrides
(`APP_PIN_GNSS_BCKP_EN=13`, `APP_PIN_L_SENSE=5`, `APP_BOARD_HAS_L_SENSE=n`) in
their conf.

- **v4.0 is unchanged.**  The two share a hidden `APP_BOARD_V4_0_FAMILY`, and
  the board test offers both.
- **Moving a unit from v4.0 over the air.**  A unit refuses a manifest that names
  another board, and the board it checks is its running image's, so
  `./push_fw.sh --device <imei> --as-board v4.0+kline` publishes the first v4.0p1
  release under the old id, once.  Nothing remembers the option: the release
  after it goes out as v4.0p1.  Without it a unit still on v4.0 refuses the
  manifest, and the script warns (FOTA.md, "Changing a unit's board id").
- Built for v4.0, v3.4, v4.0p1 and the car's conf: v4.0 and v3.4 resolve as
  before, and the car's v4.0p1 with its overrides differs from its v4.0 with
  them only in the board id.  `push_fw.sh` is tested against a stand-in server.
  The car moved to it over the air.

## 0.4.95

### The receiver is told the time and the last position at power-up
Each time its rail comes up, a receiver that has found nothing yet is given the
modem's clock and the position of the unit's last fix (UBX-MGA-INI) as soon as
it is configured, whether or not it goes on to ask for orbits, so it does not
start from its own clock, which drifts while the rail is off.

- The time is claimed good to `APP_ASSISTNOW_TIME_ACC_S`; the position, kept in
  RAM so a reset loses it, to 20 km.  Part of `APP_ASSISTNOW`.
- **A fix from the last power-up could be handed out at the next.**  One whose
  DOP had not arrived when the rail dropped went to the next `gnss_collect()`
  about 40 ms after the rail rose, with the old time and position.  Fixed.
- Run on the bench: the receiver took both messages at every power-up, and the
  stale fix, forced, no longer comes.  Whether the hints shorten a start is not
  measured.

### The GNSS backup supply can be dropped overnight
`APP_GNSS_BACKUP_OFF_UTC_HOUR` (default -1, never) drops the receiver's backup
supply at that hour of the day, UTC, while the unit is parked, or before the
sleep that would take it past the hour, since the unit is not woken for it.

- The supply comes back with the receiver's rail, the next time the unit is
  driven or boots, and stays until the hour comes round again.  A unit with no
  valid clock holds it.
- v4.0 boards fabricated with `GNSS_BCKP_EN` on P0.13 and `L_SENSE` on P0.5, the
  other way round from the design, set `APP_PIN_GNSS_BCKP_EN=13`,
  `APP_PIN_L_SENSE=5` and `APP_BOARD_HAS_L_SENSE=n`.
- Run on the bench: the supply dropped at the last wake before the hour and
  came back at a key-on.

## 0.4.94

### The board test shows the sky while it waits for a fix, and waits 10 minutes
Test 8 printed only "still searching".  Every 5 s it now prints the satellites
tracked and the strongest signal, as the running firmware logs them
(`N SVs tracked, best cn0 X dBHz`), once more when it ends, and the time to the
fix.  `gnss_sky()` gives both for either receiver.

- **The wait is 10 minutes, not 5** (`CONFIG_APP_GPS_COLD_FIX_TIMEOUT_MS` in
  `board_test.conf`): a cold start under a poor sky can take that long.

### A v4.0 can have CAN and K-wire both fitted: `APP_OBD_MODE=3`
`APP_OBD_MODE` named one interface, but v4.0 has connector pins for each and no
select pads, so a board can carry both circuits.

- **`APP_OBD_MODE=3`** (v4.0 only; any other board stops at configure) sets
  `APP_BOARD_HAS_CAN` and `APP_BOARD_HAS_KLINE`; the board id is
  `v4.0+can+kline`.
- **The board test** cycles the rails of each interface fitted, says which
  failed, and loops each back; a failed rail skips only its own loopback.
  `board_test.sh` offers "CAN + K-wire" on v4.0.  The boot self-test cycles
  both rails too.
- **A v4.0 build without K-wire telemetry did not link** (the drive stream's
  call into `kline_obd.c`): the board test images, and a CAN-only or no-OBD
  unit.  Fixed.
- Built for the board test with each of the four choices, and as the car's
  config with both fitted; not run on hardware.

### The stream goes as fast as it can; `APP_DRIVE_STREAM_HZ` is a limit
It was a target of 1 to 5 a second, default 1.  It is now the most records a
second, 0 to 10, default 0: no limit.

- **No limit:** the receiver is asked for 10 fixes a second so one is always
  waiting, and each pass takes the latest.  The bench built and sent 3.4 to 3.6
  a second without the K wire; polling it (about once a second: RPM, speed and
  one more PID, none skipped) takes a share.  About 1.4 MB an hour for each
  record a second.
- **A limit** is held by the receiver's rate as before, and the poll gives way
  to a waiting fix.  Falling short of it is not reported; the 30 s line now
  says only how many records came from the last position.
- Slow PIDs are kept 60 s in the stream, since one in three polls reads one.
- Compiled and linked with the stream and OBD on; not run on hardware.  Above
  1 Hz has only run in the bench's rate-test image, not in this loop.

### The stream stops sending when the link is not answering, and never sends a fix twice
On a weak cell the modem stopped delivering and `send()` blocked for ten
seconds, then reconnected and lost the replies.  At the stream's rate the six
unanswered-datagram slots overflowed, and some records repeated the previous fix.

- **Flow control** (`APP_DRIVE_STREAM_WINDOW_MS`, 250; 0 is off): no more
  datagrams than the slots can track.  With them all waiting, a record waits
  that long for a reply, then is held in the backlog.  A slot also frees when a
  later send's reply has overtaken it or its socket was closed; with nothing
  answered, one send in 3 s goes anyway.
- **Replies are recognised up to 16 sends back**, not 8 (`SENT_TRACK`).
- **A fix is handed to a record once** (`gnss_collect()`), **and a record is
  formatted from the fix it collected**: the receiver's thread rewrote `g_gnss`
  during the build, so one record in seven carried the next fix and the next
  record carried it again (`collect_data()`).
- Run on the host against a simulated link and compiled for the car's config;
  not run on hardware.

### The backlog spaces out a stream's records
At a record every few hundred ms the 32 backlog slots were full in 13 s and
thinned by half again and again.  While the stream runs, the backlog keeps a
record only if none held was built within `APP_DATABUF_STREAM_GAP_S` (3) of it,
by its `up=`; the gap doubles with each thinning.  32 slots then hold 96 s
untouched (the car's longest registration losses so far: 76 s and 93 s).

- The line for a streamed record the spacing left out, and the warning for a
  requeued one that was dropped the same way, are not logged.
- Dead reckoning is unchanged: the gyro and ECU speed logs are by time, not by
  record.  A thinned backlog still breaks the pair (consecutive `rec_id`s) the
  server needs to fill a gap, as before.
- A v3.x board has no stream and the backlog is unchanged there.
- Checked on the host around the real `databuf.c` (identical to before with the
  stream off; 96 s untouched, then thinned) and built for the car's config; not
  run on hardware.

### A stream session that dies is reopened
0.4.89 polled a K-wire session that died mid-drive to the end of it: only a
record's own poll reopens one, and in the stream its snapshot is always young.

- **Two polls in a row with no answer to RPM close the session**
  (`OBD_SILENT_POLLS`); the next record reopens it.
- **The reopen limit still holds in the stream**: three opens in a minute stand
  off for a minute.
- Compiled and linked with the stream and OBD on; not run on hardware.

## 0.4.89

### The v4.0 stream holds 1 Hz with the K wire polled
With OBD on, the car's stream ran at 0.5 Hz: records exactly 2 s apart, 96 of
122 intervals on one drive.  A cycle is build and send (about 0.3 s) plus a
five-exchange poll of half a second or more, over the one-second fix period
whenever the ECU is slow, and `gnss_resume()` after the send threw away the fix
that had come meanwhile, so the next record waited a whole period.  A record
built from a snapshot over a second old then polled the bus again in line,
which kept the cycle long.

- **A fix that arrives while a record is built and sent is used next**, not
  discarded (`gnss_fix_pending()`; no `gnss_resume()` while streaming).  A cycle
  a little over the period now costs a little lag.
- **The K wire is polled in the time before the next fix and gives way to it**
  (`obd_sample_now()`): RPM and speed every time, then the throttle, the load
  and the slow PID in turn, the first always and the rest while no fix is
  waiting.  A fix already waiting skips the poll if the snapshot is under 2 s
  old, and an ECU that does not answer RPM is not asked more.  The 900 ms guard
  counts from the start of a poll.
- **Records do not poll the bus while streaming** (`obd_stream_mode()`): a
  snapshot up to 3 s old is taken as it is.
- Compiled and linked with the stream and OBD on; not run on hardware.

## 0.4.88

### A radio the network holds no longer costs a restart or a reset
On EE's rural cells the network holds the radio (RRC connected) for up to 347 s
after a send and GNSS sees nothing.  That is the carrier's; what the firmware
did with a held radio was its own:

- **The A-GNSS name lookup has a deadline.**  `agnss_fetch()` does it first, in
  a thread of its own, waiting `AGNSS_DNS_WAIT_MS` (10 s); on a miss the attempt
  is dropped before the receiver is paused.  A stalled lookup used to run the
  loop past the watchdog.
- **The retry interval counts only time the radio was free:** the 15 s before a
  cold wait asks nRF Cloud restart while the modem is RRC connected.
- **A fix wait the network held is not restarted.**  If the radio was held for
  at least half the wait and still is, the receiver keeps running, up to
  `GNSS_KEEP_MAX` (3) times in a row.  It was restarted 64 times in one day.

### LTE can be taken away from a network that will not release the radio
`CONFIG_APP_HOLD_BREAK` (default n, not with Traccar) switches LTE off with
`AT+CFUN=20` on a moving vehicle that is getting no fixes, and back on with
`CFUN=21`.  The receiver keeps running (`CFUN=4` would stop it).  On the bench
a cycle left it blind for 3.3 to 6.5 s, against 14 to 20 s per send.

- **Cut:** no fixes, with the connection still up `APP_HOLD_BREAK_PROBE_S` (5 s)
  after our last datagram, at `APP_HOLD_BREAK_MIN_KMH` (10) or more.  Replies
  due are taken in, unanswered records go back to the backlog, the socket
  closes.  The receiver fixes at 1 Hz and sends refuse at once while LTE is cut.
- **Restore:** after `APP_HOLD_BREAK_WINDOW_S` (20 s), at the next batch, LTE
  goes on and gets `APP_HOLD_BREAK_REG_S` (15 s) to register; the backlog goes
  out oldest first.  The next `APP_HOLD_BREAK_STICKY` (4) sends cut straight
  after their replies.
- **Ends early** for anything that cannot wait: key off, engine stop, a stop,
  track mode, an alert or impact, a failed send, a backlog three-quarters full.
  A restore that does not register switches the feature off until the modem
  has registered by itself, plus five minutes.
- **Cost:** a registration per cycle (2.8 to 5 s), and the track reaches the
  server in bursts about every 20 s while a cut runs.
- Car, 25 Oct (0.4.81): 44 of about 45 restores registered in about 3 s, and
  moving time in fix gaps of 20 s or more fell from 86 % to 14 %.  With the
  option off the image is byte-identical; tests in `tests/test_holdbreak.py`.

### A watchdog reset says where the hold breaker was
A watchdog reset mid-cut left nothing to say where the loop was.

- **A note in noinit RAM** (`crumb.c`, 20 bytes): the phase (`C` cutting, `O`
  LTE off, `R` restoring, `Q` search-report queries, `F` restore failed, `D`
  delivering the backlog), when the cycle and phase began, and the watchdog's
  last kick.  After a watchdog reset, lockup or crash, `rst=` carries it:
  `wdt+hb:Q98/0` is phase `Q`, last alive 98 s after the cut, 0 s into the
  phase.
- **`rst=` is capped at 47 characters** (the server column is `varchar(48)` and
  a longer value is refused with its record): cause first, then the note, then
  as many whole stall addresses as fit.
- Host-tested; not run on hardware.

### A reset on the road no longer starts an update
The power-on update check ran after a mid-drive reset (26 Oct) and cost a
download, a reboot and 7 min 48 s with no record.  `fota_check()` now leaves it
pending while the ignition is on; the first call after key-off, or a timed
wake, makes it.  Server-advertised updates are as before, and a unit switched
on with the key off still checks at power-on.  All builds with updates on.  Not
run on hardware.

### The search report waits for the key to go off
Both road resets on 26 Oct came during the modem's search report, four AT
queries (`CFUN?`, `CEREG?`, `CSCON?`, `CESQ`) every 30 s with no timeout of
their own: a lead, not a finding.  The 30 s report now runs only with the key
off (`hb_watch_due()`); the 5 s, 15 s and cap reports inside the restore are
as before.

### The hold breaker is off for the car
A restore never registered on 26 Oct and the car was dark for 54 minutes, the
fourth such failure, each after 33 to 46 reconnects in 20 to 30 minutes.  A
bench rig that only cycled `CFUN=20/21` was refused its 30th attach in an hour,
twice, until an hour after the first cut.  That fits the modem's own Radio
Policy Manager (GSMA TS.34, 30 attaches an hour; not confirmed, `+CGEREP` is
off); modem firmware 2.0.4 has it and no way to disable it is documented.

- **`CONFIG_APP_HOLD_BREAK` is commented out of the car's `remote.conf`.**  The
  code stays, inert when off.
- To bring it back: a cap well under 30 cuts an hour, counted from the hour's
  first, and a log buffer that survives it (the ~4 KB ring dropped 19 lines).

### The v4.0 board streams a record a second while the engine runs
The built-in receiver shares its antenna with LTE, so a drive went out three
records to a datagram, about 0.6 records a second.  The external receiver has
its own antenna: on the v4.0 build (`APP_DRIVE_STREAM`, on with
`APP_BOARD_HAS_EXT_GNSS`; the car's v3.x image is unchanged) the engine-running
cycle is one full record per fix, sent as built, `APP_DRIVE_STREAM_HZ` a second
(default 1).

- **The connection is held** (`RAI_ONGOING`): a unit sending every second never
  reaches the network's 10 s active time, so the modem stays out of PSM.  A fix
  that does not come within `APP_DRIVE_STREAM_FIX_WAIT_S` (5) gets a
  dead-reckoned record from the last position (`cl=1`); before a boot's first
  fix the stream waits for one.
- Records are still held until the reply comes and sent again without one
  (`stream_keeps_records`; track mode keeps none).  No reply is waited for
  except across an ignition change.  The K wire is polled right after each send
  (`obd_sample_now()`), not inside a record's build.
- **Quiet:** nothing is logged while the stream keeps up, and `drive stream
  short of 1/s: 27 records in 30 s = 0.90/s (...)` when a 30 s window falls
  short.  The per-record `sending`, `sent`, repeated `resp #`, `track=` echo and
  repeated dead-reckoning-stop lines are suppressed while streaming, and the
  receiver driver no longer warns when the short fix wait runs out.
- **Above 1 Hz** the receiver is asked for the target rate (`gnss_set_rate_hz`)
  and put back to 1 Hz when the engine stops.  The bench managed 3.4 to 3.6
  records a second at best, so 4 and 5 fall short.
- About 1.4 MB for an hour at 1 Hz.  When the engine stops the unit goes back
  to batching.  Run on the bench only, not yet on the car.

### The v4.0 board's receiver gets orbits from the server (u-blox AssistNow)
A receiver unpowered for hours has no ephemerides: 25 to 30 s to a fix with a
clear sky, minutes with a poor one (124 to 170 s on the bench).  u-blox's free
AssistNow Predictive Orbits fix that.  v4.0 only (`APP_ASSISTNOW`, on with
`APP_BOARD_HAS_EXT_GNSS` and `APP_FOTA`).

- **The firmware never talks to u-blox.**  The server registers each receiver,
  downloads the orbits daily and keeps them; the unit fetches `/assist/data.bin`
  over the manifest's TLS and passes the reply to the receiver.  u-blox's
  per-device limit (300 a month on an evaluation profile, 2 a day on a
  commercial one) is spent on the server's schedule, and its credential stays
  off the unit.
- **When:** once per power-up, when the first three UBX-NAV-SAT lists show
  fewer than five ephemerides and there is no fix.  A hot start asks for
  nothing.
- **How:** on a thread of its own (`assistnow.c`): the modem's clock first
  (UBX-MGA-INI-TIME_UTC), then the data a few messages at a time, each
  UBX-MGA-ACK counted (`CFG-NAVSPG-ACKAIDING` is now set).  Only assistance
  messages pass; frames are checksummed and anything else in the reply is
  dropped.
- **Registering:** a 404 means the server has not met the receiver; the unit
  sends its chip id (UBX-SEC-UNIQID) and version (UBX-MON-VER) as hex.
- **Cost:** about 14 KB of RAM (app 78 % to 88 %).  The server cuts the data to
  the 10 KB buffer a whole constellation at a time (`APP_ASSISTNOW_GNSS`,
  default GPS and Galileo).
- First bench run: registration worked.  The 7.4 KB reply, one TLS record,
  failed with `EMSGSIZE` (`http_client_req() error: -122`): the modem cannot
  decode a record above about 2 KB.  The server now writes it in 1,400-byte
  slices.  The data reaching the receiver is not yet seen.  Tests:
  `tests/test_assistnow_ubx.py`, `server/tests/test_assistnow.py`.

### The v4.0 board's receiver: the real pin map, its real baud rate, and NMEA when it will not listen
The first v4.0 board on the bench corrected the draft.  Built only where
`APP_BOARD_HAS_EXT_GNSS` is; the car's v3.4 image is unchanged.

- **The pin map is the PCB's of 25 Oct:** `APP_PIN_L_SENSE` 13 (AIN0; P0.5 has
  no ADC channel) and `APP_PIN_GNSS_BCKP_EN` 5.  The L-line short check works
  as on v3.3.
- **The receiver comes up at 38400, not 9600.**  It tries 38400, then the
  configured rate, then 9600, and gets 1.5 s to take a new baud rate (asked
  every 250 ms): the MAX-M10S moves about 940 ms after the baud item, which
  had been read as a deaf receiver.  Bring-up is about a second.
- **A receiver that is heard but takes no commands is read, not declared
  dead** (`APP_GNSS_EXT_NMEA_FALLBACK`, on by default).  The first board's RX
  pad was open: it sent NMEA, acknowledged nothing and was reported "not
  responding (UART)".  Now the driver uses its own sentences (`src/gnss_nmea.c`:
  RMC and GGA for position, speed, heading, altitude, HDOP and time; GSV for
  satellites and signal) as the same `struct ubx_pvt` NAV-PVT makes.  The
  receiver stays at its defaults (1 Hz, portable model, NMEA on) until a
  power-up where commands get through, and the alert says so: "GNSS receiver
  takes no commands, using NMEA (check UART TX)" at priority 0; "not
  responding (UART)" stays for a silent receiver.
- Tests: `tests/test_gnss_nmea.py` (host build, replay of the board's burst, 60
  random fixes against `pynmea2`, sanitizer fuzzing).

### The 12 V rail sense can no longer read "present" from a floating net
On the v4.0 bench board the boot self-test failed `PP12V_K off: expected 1,
still 0` ("SELFTEST:K 12V stuck"): P0.31 (PP12V_K_ST) read low with the rail
off.  Not an nRF pulldown (`PIN_CNF[31]` was 0): the net floated, so the
board's 100K pull-up (S7R7 to PP3V3) was not holding it; why is not found.  A
floating pin reads low, this sense's "rail present", so `hw_domain_request()`
would have taken a dead PP12V_K for a live one.

- **The inverted sense gets the nRF pull-up too** (`dom_rail_sense()`:
  `GPIO_INPUT | GPIO_PULL_UP`); the 3.3 V dividers stay with no pull.  About
  250 uA, only while the K rail is up.  Reaches v3.1 to v4.0.  Bench, v4.0: the
  pin reads high with the K rail off and the self-test passes.

## 0.4.79

### A tracker on the backup module reports at its own interval
`int` was written for a parked car on its own battery.  On the inline backup
module the tracker is spending a cell that does not recover, and the cadence
wanted there is not necessarily the same: a longer one spares the cell, a
shorter one follows a car whose power has been cut more closely.  Until now
the only interval on backup power was `int`.

- **The server holds a second interval, `device.backup_int`, and every reply
carries it as `backup=<seconds>`.**  It rides every reply as `track=` does, so
a unit that restarted or missed one converges on it, and the firmware applies
it as it reads the reply and takes it out of the commands, so it never reaches
`cmd_run()`.  1 to 9 become 10, as for `int=`.  Unlike `int` the unit never
reports it back: nothing on the unit changes it.  0, which is what every
device has, means `int` applies on backup power too, so nothing changes until
it is set.  The name is `backup_interval` as a server command and not
`backup_int`, because the firmware finds `int=` anywhere in a command string:
a command ending in it, queued by a server that did not know it, would have
set the engine-off interval.
- **The sleep loop uses it while the module is carrying the rail.**
`report_interval()` is the backup interval while the loop has seen the module
take over (`s_backup_seen`) and `int` otherwise; the countdown, the no-signal
backoff, the owed-report test and the quiet-pass test all go through it.  The
report that announces the cut still goes out at once; the next is one backup
interval later, and the report that announces car power back puts `int` back.
It works with `int` 0 as well: a unit that makes no timed reports on car power
reports on a schedule while it is on the cell.  `on backup power: next timed
report in 90s` is logged after each.
- **Movement keeps its ceiling.**  A confirmed movement already cuts the next
report to four hours when `int` is 0 or longer.  On the module the interval in
force is the backup one, so a backup interval over four hours is cut the same
way, for that countdown only and without lowering the setting.  A backup
interval of four hours or less is left alone, and the old rule no longer
applies on the module when a backup interval is set, because it would have
lengthened a shorter one to four hours.
- **`APP_BACKUP_LOOP_INTERVAL`** (default 0) is the value from boot until the
first reply, as `APP_ENGINE_OFF_LOOP_INTERVAL` is for `int`; it is also all a
Traccar build has.  `config` shows `backup=<n>` and the boot log prints it.
- **The server** gets the column (`schema.sql`,
`migrations/2026-10-18_device_backup_int.sql`), `backup` in
`GET`/`POST /api/1.0/config`, `backup_interval=<seconds>` as a command
(written to the column, not queued, since every reply carries it),
`tools/device.py show`, and the reply field in `docs/PROTOCOL.md`.  Older
firmware passes over `backup=`, and a server without it sends none, so either
can be updated first.
- On the bench, with a build whose default was 90 s against a server that
sent no `backup=` and an `int` of 300: cutting the 12 V supply at 15:11:05
was reported at 15:11:16 (the module's pulse, then the rail in the band 7.8 s
after it), and the next timed report came at 15:12:48, 90 s later, with the
battery gates bypassed, and set the one after it at 90 s again.  With the
supply back, car power restored was reported at 15:13:21 and the next timed
wake was 5 min later, the `int`.  The reply
parsing is tested on the host (`reply_take_int`, 22 cases under the
sanitizers) and the server side by its own tests; a reply that carries
`backup=` has not been through a real server and unit yet.  The car has not
been updated.

## 0.4.77

### Gaps of up to two minutes are filled
The motion through a gap between fixes (`mv=`) went on gaps of up to 60 s.
On 2026-10-11, after the car moved from O2 to Vodafone at 18:45, the network
held the radio for 67, 84 and about 88 s after a send, three times in ten
minutes.  GNSS saw no satellites for the whole of each, and the first two
were drawn as straight lines 250 and 420 m long.  Since 0.4.68 the car has
had 8 gaps of 60-120 s on the move, none of them filled.

- **`DR_MAX_GAP_MS` is 120 s.**  The heading log keeps 128 s and the ECU
speed log 192 readings.  A two-minute field is 249 bytes, which fits the
server's 255-byte column (`deadreckon.MOTION_MAX`), so the server needs no
change.  A `BUILD_ASSERT` holds the field to that.
- **The gyro's drift comes out on the device.**  The server removes drift in
a straight line only while it comes to 45 degrees or less.  Over two minutes
an uncorrected 0.5 dps is past that, and the fill was no better than the
straight line.  The field now takes drift out as the run past the last fix
does: the whole of a small turn in a second the ECU reads standing still,
and the learned rate in the rest.  In a host simulation of 65-119 s gaps,
with turns and a stop, the fill came within 15 m of the true path at 0.2
and 0.6 dps of residual drift, against 140-220 m for a straight line.  At 1
dps with little standing time beforehand to learn the drift from, it was
105-130 m.  Gaps of 4-50 s were as before.
- **A long field ends its batch a record early.**  Fields up to 128 bytes
still ride outside the batch's byte budget.  A longer one is counted,
because next to three records it would overflow the datagram and be left
off.
- **`APP_DATABUF_REC_MAX` is 768** (was 512): a record has to fit a backlog
slot with its field, or the field is left off.  That is 8 KB more BSS at 32
slots; the app is at 80% of RAM.

## 0.4.76

### The bench's deliberate send hang is out
0.4.75 was committed and published with a bench-only test still in
`transport_send()`.  It hung the third send after a boot for 45 s, so that
the watchdog would fire and test the stall note.  On the car that is one
watchdog reset about a minute after each boot that is not itself a stall
reset: once after the 0.4.75 install, then quiet until the next reboot.
Removed; nothing else changed.  The test did its job: the bench reported
`rst=wdt+stall:4b116/551ac/350b0/3da04`, which the map puts in `k_sleep()`
called from `transport_send()`, so noinit RAM survives a watchdog reset.

## 0.4.75

### An ignition change with no fix is stamped when it happened
An ignition-change record that cannot get a fix is sent from the last known
position, and it was also stamped with that fix's time.  The server orders
records by that time.  In a car park on 2026-10-11 the last fix was at
15:17:42.  The ignition went off at 15:18, back on at 15:19 and off again at
15:20.  Both ignition-off records carried 15:17:42, but the ignition-on came
through the cached-position path, which stamps the modem clock, so it carried
15:19:29.  It sorted last, and the map said "engine on" for a parked car.  A
record without a fresh fix is now stamped from the modem clock, like the
cached-position records.  The position is still flagged as not fresh (`cl=1`).

### A send can no longer hold the loop past the watchdog
At about 14:56 on 2026-10-11 the car reset mid-drive with `rst=wdt`, its
first watchdog reset since 0.4.47.  It was in the middle of an operator
change.  At 14:53:59 a cause 9 on Vodafone (TAC 6191) re-registered in
9 s, and the last records reached the server at 14:54:43.  The unit came
back on O2 B20 at -112 dBm with a new public IP.  Nothing in between reached
the server, so the warnings that would say what blocked went down with the
RAM.  What the cycle can block in without a kick: the modem's AT commands,
and the UDP send.  The modem library's `SO_SNDTIMEO` defaults to no limit,
and the socket never set one, so a send the modem would not take while it
changed networks could wait until the watchdog fired.
- **Sends time out after 10 s** (`SEND_TIMEOUT_MS`).  A timed-out send fails
like any other: the records go to the backlog.  A send normally returns in
milliseconds.
- **A kick before each send,** the retry included, so two sends at their
limit and the 4 s reply wait still fit the 32 s window.
- **A send that takes 2 s or more logs a WRN** with its time, so a stall
that stops short of the watchdog shows on the server.
- **A watchdog reset now says where it was stuck.**  The timeout callback
scans the main thread's stack for return addresses and keeps the first
four in noinit RAM, as the fatal handler does.  The next boot reports them
in `rst=` as `wdt+stall:<addr>/<addr>/...`, to look up in the map file.
It is a scan, not an unwind, so an old address left on the stack can show
up.  It fits the server's `varchar(48)`.  Whether noinit RAM survives a
watchdog reset (and not only a soft one) is not yet checked on the bench.

### A car park's key-off is sent from the bay, not the entrance
The dead reckoning (0.4.68) filled gaps between two fixes, and a car park
has only one: GNSS goes at the entrance, and the key-off record was sent
from there.  On 2026-10-11 the map put the car at the entrance at 15:17:42,
and nothing showed where it went after.  The ECU's speed and the gyro's
heading now also run the position on past the last fix, second by second
(`motion_position()`, `src/motion.c`).  A record with no fix of its own is
sent from there, flagged `dr=1`, which the server already stores in
`dead_reckoning`.  The position goes into the stored one too, so the timed
wakes while parked carry it as well.
- **The heading is the last fix's at 10 km/h or more,** carried on by the
gyro.  Slower than that the GNSS heading is mostly noise, and the last fix
at a car park entrance is usually at a crawl.
- **Standing still, the gyro's drift comes out.**  While the ECU reads 0, a
heading change under 1.5°/s is drift.  It is taken out of the heading and
learned for the seconds on the move, so a queue at a barrier does not bend
the rest.
- **The speedometer's error is learned** from fixes at 20 km/h or more.
- **It gives up rather than guess** until the next fix if: the ECU goes quiet
on the move, a hole in the heading log falls while moving, or there have
been 5 min of driving without a fix.  The record is then sent from the last
fix, as before.  A hole while stood still (the key off, the FIFO undrained)
keeps the heading, so a second key-on and re-park carries on from the bay.
- **With the key off, the run goes to now.**  A last ECU reading of 3 km/h or
less winds down to 0.  A faster one means the ECU went quiet on the move.
- **Limits:** it is 2D only, so a ramp counts its full length and nothing says
which level.  Reversing reads as forward, because the ECU speed has no sign.
It needs the ECU speed, so it does nothing on a unit without one.
- Checked on the host with the real `motion.c` in a simulated entry: a 75 m
crawl with a hairpin and a turn into a bay, gyro bias up to 1.2°/s, ECU
reading 3% high, and a 90 s queue.  The bay came out 1.4-9 m from the truth,
where the entrance fix was 19-23 m away.  A key-on, re-park and key-off came
out 2-9 m off, where the entrance was 30-34 m away.  An ECU going quiet on
the move gave no position.  Not yet checked on the car.

## 0.4.74

### Records name the operator they were actually sent on
The operator (mcc/mnc) was read only when the unit woke or booted, while
the cell and tracking area came from the modem's cell events as they
happened.  A drive that moved from one operator to another kept the first
one's code on every record after.  At 17:48 on 2026-10-10 the car came out
of the underground car park on EE B3, and its 125 records there went to the
server as O2.  The DB shows the same for most of the car's history.
Records on the Vodafone cells around Morden (TAC 12296 and its
neighbours, some 2,300 of them) were stored as O2.  Records on O2's TAC
4096 after a Vodafone stint (about 1,100) were stored as Vodafone.
The PLMN is now tagged with the cell it was read on (`plmn_cid`).  When a
record's cell group goes out on a different cell, one `%XMONITOR` reads it
again first.  That is one AT command per cell change; it does not use the
radio, so GNSS loses nothing.  The periodic signal reading picks up the PLMN
from the same `%XMONITOR` line, and an operator change is logged.  Track mode
runs no AT commands and is unchanged.

## 0.4.73

### The ignition-off record no longer waits for GPS underground
At 17:28 on 2026-10-10 the car drove into the same underground car park as
that morning and went dark for the whole 18-minute stay.  The records came
in as it drove out, none of them lost, but the ignition-off record was 18
minutes late.  A bench replay of the stay showed why:
- **A fix wait ran on past the key-off.**  The ignition is only looked at
between collections, so a key-off during a cold search waited out its
300 s.  Then the ignition-off record waited out another 300 s cold search
before falling back to the last known position.  The bench sent it 10
minutes after the key went off.  Now a fix wait ends when the ignition
changes, once the change has held past the crank dropout (5 s) or the
backup module's wake pulse (1.5 s).  A record that has to go out gives the
fix 15 s (`TRANSITION_FIX_WAIT_MS`).
- **A six-minute-old GPS speed started coast-to-stop.**  The car's last fix
before going underground said 5.3 km/h.  At key-off the ECU had no power,
so that speed was taken as the current one, and coast-to-stop began.  The
coast only ends after a send, which a collection with no fix never
reaches, so the unit stayed awake with GNSS running, never reaching the
sleep path that resends.  The ignition-off record, lost with the
registration, was held until the key came back on, though the modem had
registered again within a minute.  The GPS speed now only counts while the
fix is under `SPEED_FIX_MAX_AGE_MS` old, and a collection with no fix ends
the coast.
- **A key-off whose record cannot be sent no longer keeps the unit awake.**
With the modem registered but sends failing locally (a dead socket, a data
connection gone under a live registration, a failed lookup), the
ignition-off record was collected and sent again and again until modem
recovery restarted the radio, 10 minutes on.  Each pass added another copy
of it to the backlog.  The record is in the backlog after the first
failure, so the unit now sleeps, and `do_sleep()`'s delivery and the timed
wakes carry it from there.

## 0.4.72

### The server's address is looked up again when the server goes quiet
The address of `APP_SERVER_HOST` is still looked up once per boot and kept,
so a send costs no lookup.  Kept for good, though, a moved server would be
sent to until the next reboot, and the update notice that could have forced
one rides on the replies that no longer come.  Now three sends in a row with
no reply, all made with the modem registered and the first over 5 minutes
ago, close the socket and look the name up again.  Sends made without a
registration don't count, so a dead zone or a TAU reject never triggers it,
and 5 minutes is well past the 38 s stall seen on a registered link.  If the
lookup fails or finds the same address, the address in hand is kept and the
number of sends before the next try doubles, up to 48.  Any reply resets it.

## 0.4.71

### A parked unit falls back to NB-IoT where LTE-M does not reach
At 09:44 on 2026-10-10 the car drove into an underground car park at 7 km/h
and went silent: no ignition-off record, and nothing could reach it until it
was driven out.  LTE-M only is still the rule.  But when a parked search on
LTE-M runs out its `APP_NETWORK_SEARCH_TIMEOUT`, the modem now switches to
LTE-M plus NB-IoT, LTE-M preferred, and gets a fresh window with the report
still owed.  This happens on a timed wake, or at sleep entry when the search
had already run out on the way in.  The fallback stays on through later timed
wakes and goes off at key-on, so a drive never runs on NB-IoT.
`APP_NBIOT_PARKED_FALLBACK` (default y).

At home the bench attaches on EE NB-IoT (B3) and Vodafone NB-IoT (B20).
NB-IoT copes with about 8 dB more loss than LTE-M; whether that is enough
for that car park is for the car to show.
- **Key-on cost only after a dead-zone stay.**  `%XSYSTEMMODE` needs the
radio offline, so going back to LTE-M with the modem up is CFUN=4, the mode,
then a full bring-up.  Measured at 3.3-5.3 s with AT commands, and 4.1 s
from key-on to GNSS start in the firmware.  Otherwise a key-on still resumes
from PSM at no cost.  With the radio off the mode only applies at the next
bring-up, for nothing.
- **The CFUN=4 is waited for in watchdog-fed slices** (`nrf_modem_at_cmd_async`),
capped by `APP_NBIOT_OFFLINE_CAP_S` (90 s).  The detach took about 60 s once
on the bench.
- **Bench test** with `APP_DEBUG_NBIOT_TEST` (LTE-M held to an empty band
until the fallback is used, NB-IoT preferred, a simulated key-on 90 s after
the report): after 301 s on LTE-M the fallback came on.  It took 24 ms to go
offline, then 6 s to register on EE NB-IoT.  The owed report reached the
server with `rat=NBIOT`, and the modem stayed in PSM on NB-IoT.  At the
simulated key-on it went offline in 1.2 s, registered on LTE-M 2.7 s later
and started GNSS 4.1 s after the key, with the first ignition-on record at
the server 8 s after the key.

## 0.4.70

### Band 3 is back, on trial
EE's LTE-M is on B3 only here, and B3 had been locked out since EE kept
winning operator selection over O2 and Vodafone on B20.  On 2026-10-10 the
bench, unlocked at home, scanned all three.  O2's home cell 135829634 (B20) is
the strongest at -102 dBm, but with an SNR of -4 dB the modem needs every
downlink four times and rates it poor (`%CONEVAL` energy estimate 6).  EE's
cell 3167234 (B3) reads -110 dBm, but at +3 dB SNR, with no repetitions and a
normal estimate (7).  `CONFIG_LTE_LOCK_BAND_LIST` is now `"3,8,20"`, so the
modem can choose EE.  Every move between EE and O2 costs a full reattach after
an EMM cause 9 reject (the bench saw one switching O2 -> EE), so this is a
trial: if rejects or gaps on the road go up, set it back to `"8,20"`.

### A record lost with the registration is resent when the network is back
At 23:14 on 2026-10-09 the parked car's hourly report went out, and 6 s later
the registration was lost: the modem had moved to TAC 12296 cell 289044, where
the network rejected it (cause 9) and discarded the queued datagram.  The
record went back into the backlog after 8 s unanswered.  The wake had already
checked for a registration before waiting for replies, found one and owed
nothing, so it powered the modem down.  The record reached the server with the
00:15 report, an hour late.  Now, if records are still in the backlog once
the replies have been waited for and the network has gone, the report is owed
like an unsent alert.  The loop keeps the modem searching through
`APP_NETWORK_SEARCH_TIMEOUT` and sends as soon as it registers.

## 0.4.69

### An update check on a dead link no longer runs the watchdog out
At 13:05 on 2026-10-04 the car's hourly wake found 0.4.68 on offer and asked
for the manifest.  The link was dead, so the request ran its full 30 s
timeout and failed (-116), and the failure handling after it took the time
since the last kick past 32 s.  The task watchdog fired ("no kick for 32s —
resetting"), and the main loop kicked again inside the two seconds before the
hardware fallback would have reset the SoC.  Nothing reset, and the update
went in at the next key-off, but that was two seconds from a reboot.
- **A kick straight after the request,** whichever way it ends, so what
follows starts a fresh window.  `fota_check()` already kicked just before it.
- **`APP_FOTA_MANIFEST_TIMEOUT_S` is 25 s, at most 25.**  The request holds
the loop for its whole timeout, DNS included, with no kick inside, so 30 s
left two seconds of a 32 s window.  A `BUILD_ASSERT` keeps 7 s.  Not lower:
a check over a working link took 15.6 s on the bench.

### The track through a gap is measured, not guessed
GNSS gets nothing while LTE holds the radio, and every send holds it.  Most
cells here let go about 2.5 s after the reply; the TAC 12296 cells keep it for
about 10 s, and no cell here honours release assistance (every `%RAI` report
the bench has logged reads `as_rai=0, cp_rai=0`, so `SO_RAI` changes nothing).
On those cells a drive is three one-second fixes every 14 s joined by straight
lines 100-180 m long: all of the 22:49 drive on 2026-10-03, at half the record
rate of a drive on TAC 4096.  A rejected tracking-area update blinds the
receiver for longer still: at 22:37 the same evening it was 24 s, then 15 s
more for the re-attach's own connection, and the replay drew 214 m in one
straight line across it.  The firmware cannot shorten either.

So it now measures what it cannot see.  The record that ends a gap of 2.5-60 s
on the move carries `mv=<gap>:<v0>:<steps>:<end>`: the ECU's road speed and
the gyro's heading change for each second of the gap.  The server fits that
path between the two fixes and the replay draws it dashed.  See `src/motion.c`.
- **Heading change from the gyro.**  The IMU's FIFO already batches the gyro
at 26 Hz whenever the unit is awake.  Every drain now feeds the samples,
projected onto gravity (the accel words averaged over ~20 s), into a running
heading noted at each whole second.  The fix wait's tick and the top of every
main-loop pass drain it, so the ring (about 7.4 s at 26 Hz, measured on the
bench) does not overrun in an ordinary cycle.  One that does — the loop held
up for longer than that, as by the key-on fault-code read — or a restarted
FIFO starts the log again, and a gap across the hole gets no field.  Checked against the car's records before it was written:
over 2,084 one-second pairs the GNSS heading change was -1.0 times the
projected gyro, the sign a right-handed gyro gives with gravity pointing up.
The car's unit sits 19 degrees off level with Y up, so Z alone would not do.
- **Speed from the ECU.**  Every K-line speed reading is kept with its time,
and each second's is interpolated between the readings either side, which
bridges the poll's pause for a send.  Without an ECU the field carries
headings alone and the server takes speeds from the fixes.
- **The fix's real moment.**  `gnss_fix.epoch_ms` is the uptime the receiver
delivered the fix at.  `fix_uptime_ms` is when the loop picked it up, which a
K-line reopen can make 4 s later.
- **Two bytes a second, never at a record's expense.**  A 3-4 s gap between
batches costs 15-17 bytes, a 12 s one 33, about 1.5 KB per ten minutes of
driving.  The batch's flush threshold leaves the field out
(`data_motion_bytes()`), so it never makes a batch go early and cost fixes.
The field is built to fit a backlog slot (`APP_DATABUF_REC_MAX`) with the
record, and `send_data()` drops it from a batch that would not fit a datagram.
- **An impact's profile stays in the FIFO.**  The FIFO gives each sample once,
so nothing drains it for the dead reckoning while an impact is waiting for
`crash_check()`; the impact's own drain feeds the dead reckoning instead.
The pre-impact history is now whatever has come in since the last drain, a
second or so in a cycle, rather than the whole ring; the peak and everything
after it are there as before.

`APP_DEAD_RECKONING` (default y) turns it off.  A host harness ran the real
`motion.c` through simulated drives with the car's mounting, gyro noise and
bias, a 1.5% IMU clock error, irregular drains and holes in the ECU readings,
and decoded the fields with the server's `deadreckon.py`: the fitted path was
within 0.3-4.5 m of the truth where the straight lines it replaces were
21-38 m off.

### A long gap between fixes says why
At 20:28 on 2026-10-03 the car went 31 s between fixes at 24 mph and left no
trace of why: no registration loss, no starved-receiver warning.  A warm fix
wait that LTE blocks outright never logged anything.  Now fixes 20 s or more
apart (`APP_FIX_GAP_WARN_S`), with the key on and a fix at either end moving
at 10 km/h or more, get one WRN line: how long the loop waited for the fix,
how long GNSS was blocked by LTE and an RRC connection held, how many epochs
the receiver flagged as short of radio time, the cell before and after, and
whether registration was lost.  That separates a radio-blocked gap from one
the loop spent elsewhere.  At most one a minute, the next saying how many were
held back.  Run over the car's records from 2026-09-25 it would have fired 14
times in eight driving days, never more than five in a day.  Drive starts are
not counted: the record at key-on is the stored position, not a fix.

## 0.4.67

### An unfitted interface's rail senses are left disconnected
The parts that drive each rail-status line belong to its interface: S7R3/S7R4
for CAN, and S7R8/S7R9 plus the S7Q1/S7R7 inverter for the K line.  A board
built with one interface leaves the other's sense lines as bare nets, but
`hw_domain_init()` made all four connected inputs on every v3.1+ board.  So a
CAN-only board had P0.00 and P0.31 (PP3V3_K_ST, PP12V_K_ST) floating with
their input buffers on.  A K-line board without the CAN parts had P0.22
(PP3V3_CAN_ST) the same way.  Nothing reads them on such a board, and a
floating connected input can only cost current: Nordic give no figure for
it, and it depends on where the node drifts.  A sense line is now an input
only when `APP_BOARD_HAS_CAN` or `APP_BOARD_HAS_KLINE` says its interface is
fitted.  Otherwise it is set to the reset state (input disconnected), written
through the HAL because `GPIO_DISCONNECTED` leaves alone a pin the driver has
not configured.  It is not driven low or pulled down: on a board with both
interfaces fitted, S7R7 holds PP12V_K_ST at 3.3 V and either would draw ~30 uA.
The other K pins needed nothing.  On a CAN build K_TX, K_RX, K_SLEEP and
L_SEND are never configured, and K_EN is driven low, so the K pull-downs
missing on such a board (S1R5, S10R5, S10R6, S10R9) cost nothing.

## 0.4.66

### Setting off is not a tow
At 10:01 on 2026-10-03 the car sent "tilt 24.5deg - possible tow/jack" as it
pulled away, and at 23:37 on 2026-10-01 it sent "movement: 17.6deg tilt" the
same way.  Both times the next record had the key on and the car rolling, at
21 km/h and 4 km/h on the ECU.  A sleep pass checked tilt, then the ignition,
then movement, and the tilt debounce (2 s) and the movement confirm (up to
10 s) can each hold a pass that long.  A driver who gets in, starts up and
drives off inside one pass was measured as a parked car being tilted or
moved: the tilt check compares single accelerometer reads with the parked
attitude, and pulling out of a junction is many degrees of that.
- **The ignition comes first in every pass.**  A pass that starts with the key
on goes straight to the drive without looking at tilt or movement.
- **A key that comes on during the pass ends it.**  After the tilt debounce,
and during and after the movement confirm, the line reading on (or an edge
the interrupt latched) drops the alert and leaves the key to the next pass.
The confirm now stops at the first 100 ms poll that sees it, rather than
running out its 10 s.  No parked-impact fallback is sent from such a pass
either.
- **A key turned straight through to the starter is a key.**  The car's sense
line drops out while the starter turns.  If that happened inside the 200 ms a
wake waits for, the pass logged "too short for a key" and went on to the tilt
and movement checks.  A short pulse now gets `IGN_CRANK_MAX_MS` (5 s) for the
line to come back before it is ignored.

### A crank is not a low battery
At 10:16 the same day the car sent "low battery: 9.82V" as it was started
after an 11-minute stop.  The key-on woke it, and when IDLE first looked a
second or two later the starter was turning and the sense line was out.
IDLE took that for a short key cycle: it built an ignition-off record at the
bottom of the sag and went back to sleep, and the same key woke it again
four seconds later.  The 60 s settle guard (`BATTERY_WARN_SETTLE_S`) did not
hold the alert back, because it counted from the last record that said the
ignition went off, the key-off eleven minutes earlier.
- **IDLE gives the line `IGN_CRANK_MAX_MS` to come back** before it reports a
short key cycle after a key-on wake.  A crank no longer produces a record, a
sleep and a second wake.
- **The settle time also counts from the last time the line read on**,
wherever it was read (`ignition_last_on_ms()`).  So no reading taken within a
minute of a key-on alerts, by any path.  The backup-power alert uses the
same guard.

### Movement alerts give the real deviation
Every movement alert from the car has said about 3000 mg (3010 on 2026-10-01,
3225-3484 in September), however gently the car moved.  The figure was read
straight after `accel_irq_disable()` moved the IMU from ±2 g low-power to
±8 g, before it had a valid sample at the new setting.  On the bench, a read
at that point was wrong on 5 tries out of 8 (11-14 g from a unit at rest),
while the same read taken at ±2 g just before the switch was 1-18 mg every
time.  The figure is now read before the switch, at the ±2 g the confirm ran
at.

## 0.4.65

### No more phantom impacts from FIFO samples read at the wrong full-scale
The IMU's FIFO ring was never emptied when the accelerometer changed range,
and the drain converts every sample at the range in force when it runs.  So
after a confirmed-movement wake in sleep, which goes to ±8 g and re-arms at
±2 g, the next drain read the ±8 g samples at a quarter of their size: a still
unit came out at ~250 mg, a deviation from 1 g of 744 mg, which the
parked-impact path takes for a hit.  The reverse happened on a wake from
sleep, where the awake ring started out holding ±2 g samples that it read at
±8 g, so a still unit read 4.1 g.  The IMU also keeps its FIFO, still
batching, through an MCU reset.  `accel_enable_wake_int()` and
`accel_fifo_enable()` now go through bypass, which empties the ring, before
starting it again.  On the bench, the two switches read 744 mg over 3154 ms
and 4.1 g over 3914 ms before the change, and 31 mg and 26 mg with nothing
over threshold after it.

## 0.4.64

### A power cut is reported, with or without the module's wake pulse
The first bench tests of the inline battery backup, on 2026-09-30, found two
things wrong with how a sleeping tracker learned of a cut.  The module fires
its ignition pulse as the car rail falls through about 10.06 V, but its
switchover comparator watches the car side of its ideal diode, and at that
moment the tracker's own rail is still held at the car's level by its input
capacitance: 11.31-11.35 V at the pulse, in the backup band 4.4-4.7 s later.
0.4.47 read the rail at the pulse and required the band, so it could never
recognise a cut, and without `APP_BACKUP_SUPPLY` a pulse that had ended by
the 200 ms re-read left nothing in the log at all.  Separately, IGN passes
straight through the module and the pulse goes in through 10K, so a bench
lead holding pin 5 at ground for "ignition off" shorted it; with pin 5 open
the tracker saw 482 ms and 706 ms pulses.  In a car the ignition wire's own
loads hold it down the same way, which is a module fix (an isolation diode),
so the firmware no longer depends on the pulse.
- **A pulse is told from a key by how long it lasts.**  With
`APP_BACKUP_SUPPLY`, the line still on 1.5 s after the interrupt
(`BACKUP_PULSE_MAX_MS`) is a key, timed from the interrupt itself.  So a
key-on from sleep is recognised after 1.5 s instead of 200 ms.  Without the
option the 200 ms debounce is unchanged.
- **Then the rail is watched, not read once.**  Up to 60 s for it to fall into
the band and stay there 2 s with the line off (`BACKUP_SETTLE_MS`,
`BACKUP_CONFIRM_MS`).  The watch gives up early if the line comes back on (a
key, or a crank ending) or the rail holds steady above the band, falling less
than 20 mV in a second, which is a car still connected.  A pulse that was
not a cut but lasted 200 ms or more is reported as a short key cycle, as
before; a shorter one is ignored.
- **Every ignition wake that is not a key is logged**, with the pulse length
and the rail: "wake: ignition pulse, on for 482 ms, rail 11.35V".
- **The rail is also polled while asleep.**  With `APP_BACKUP_SUPPLY`, every
sleep-loop pass takes one INA conversion (`battery_poll_voltage()`, about
5 ms) at the tilt poll's 30 s, so no extra wakes (`BACKUP_RAIL_POLL_S` sets
the cadence if tow detection is off).  In the band, confirmed 2 s later, it
reports the cut once.  Back above it, it reports the car supply's return
once, past the battery gates, so `car power restored` goes out straight
away.  On the bench a cut was reported 37 s after the supply went off
without the pulse, and 8.3 s after with it; a return 20 s after the supply
came back.
- **A report owed on a cut or a return survives the pass.**  It was a
per-pass flag, and a movement check that ended the pass early (a cut that
also jolts the car) dropped it.
- The `APP_BACKUP_SUPPLY` help said the module runs from an LTO pack; it is a
CR123A cell.

### Quiet sleep passes stay quiet with the modem in PSM
`sleep_modem_release()` counted a registered modem as one to release, and in
PSM the modem is registered for good.  So every 30 s tilt poll woke the
console and called `modem_sleep()`, which only logged "sleep: modem left
registered": about 9 ms of UART and HF clock per pass, as much as the pass's
own work.  A pass that raised nothing now leaves alone a modem that says it
is asleep in PSM (`modem_psm_asleep()`).  One that is registered but awake —
just used, back on the network by itself, or not getting into PSM — is still
released as before.  Not yet seen on a cell that grants PSM: the bench's
refused it for the whole test.

### Alerts are held until answered
On 2026-09-30 at 19:55:19 the bench's `backup power: 9.19V` went out two
seconds before the network rejected the registration (EMM cause 9, TAC
12296), and the server never saw it.  The record sent with it was held and
arrived three minutes later; the alert, forgotten the moment the modem took
it, did not.
- **Alerts are held like records.**  Each keeps its slot until the reply to
the datagram that carried it comes in (`databuf_ack()` credits alerts too).
Unanswered after `APP_ACK_TIMEOUT_S`, or when the socket is about to close
(`databuf_settle()`, which now waits for alert replies as well), an alert is
sent again with the next send.  The queue is 8 alerts, up from 5.
- **An alert lost with the network is owed like a report.**  The sleep loop
keeps the modem searching and sends it as the network returns, rather than
an hour later with the next timed report.  One unanswered with the network
still up waits for the next send, so a server that is not answering is not
asked again every 30 s.  With timed reports off, an owed alert goes on its
own.
- **An alert sent on its own waits for its reply**, up to 4 s
(`RESPONSE_TIMEOUT_MS`), since the radio goes down straight after.
- **`aid=<n>`**: each alert line now ends `,aid=<n>`, consecutive within a
boot from a random start like `rid=`, and the server drops a copy rather
than notify twice.  Traccar builds are unchanged: they hold nothing and send
no id.
- **Needs the server's alert dedup.**  A server without it shows the
`,aid=<n>` in the alert text and relays a resent copy twice.  Both the
l0destar server (`server/`, with tests) and the car's deployment have it.
It remembers ids in memory, so a copy that arrives across a server restart
is relayed again.
- Not yet proven on hardware: the bench test with `APP_DEBUG_DROP_DATAGRAMS`
was cut short when the module came off the bench.

## 0.4.63

### A datagram the modem accepted is not taken as delivered
Both drives on 2026-09-27 lost records the firmware had counted as sent.
Where tracking area 4096 meets 12296 (Morden/Mitcham) the network rejects
the tracking-area update with EMM cause 9, "UE identity cannot be derived",
and the modem drops its registration, attaches again and discards whatever
it had queued.  The device log has 16 such rejects at that boundary since
2026-09-11, on nearly every crossing and on Vodafone as well as O2, so it is
the network's and not ours.  At 10:57 it took a batch of three (rid
30531-30533).  At 11:50, pulling up at home, it took the last position and
the ignition-off record (30662-30663): the send that carried them had waited
for its reply, got none, and still counted.  Apart from that boundary, about
1% of driving records vanish with no network event at all (17 datagrams on
2026-09-26).  `transport_send()` returning 0 only ever meant the modem had
the datagram.
- **The reply is the receipt.**  The server answers every datagram, bound
to the request's nonce, so a reply identifies exactly the send it answers.
Each send now gets an id, the transport keeps the last eight nonces, and a
reply is credited to its send however late it turns up.  The socket is
kept between sends instead of closed after each one, so the replies have
somewhere to land.  That costs the radio nothing: the reply was always
transmitted, and was thrown away with the socket.  The release hint is now
`RAI_ONE_RESP` on every send, since a reply is always wanted.
- **Records are held until answered for.**  `databuf.c` keeps each sent
datagram's records under its id (`APP_DATABUF_UNACKED_SLOTS`, 6).  Once the
reply is in they are dropped.  If it has not come within
`APP_ACK_TIMEOUT_S` (30 s) they go back into the backlog and are sent again,
and the server drops the copy of anything that did arrive (same rid, same fix
time).  With every slot waiting, the oldest makes room the same way.  The
log says so at WRN, "datagram #N unanswered after S s — K records back in
the backlog", so the device log shows every datagram that went missing.
- **The backlog waits for proof the link works.**  It is flushed only once
something sent since the previous record — or since the network came back —
has been answered.  At 11:48 the modem sat on seven datagrams for 38 s on a
weak cell and delivered them in one burst, and the one after them never
arrived.  Resent records now wait for the link to come back instead of
joining the pile; the live record still goes each cycle, as before.
- **Before sleep, what is owed goes.**  Going to sleep, and at the end of
each timed wake, the device waits up to 4 s for the replies still owed
(`databuf_settle`), then sends the backlog while the radio is up, a couple
of datagrams at a time for as long as they are answered (`databuf_deliver`).
The ignition-off record's reply is collected rather than closed on, and a
backlog no longer waits an hour for the next wake.
- **Every reply is read, and so are its commands.**  Replies to sends that
were not waited for used to arrive at a closed socket.  The server deletes
a command once it has put it in a reply, so a command in one of those was
lost.  Each reply's settings and commands are now applied whichever send it
answers.  Several can arrive between two runs of the command parser, so they
merge: one-shot commands accumulate, and `fota=` and `track=` come from the
newest reply.
- Track mode's records are not held: they carry an IMU burst too big for the
backlog's slots, and a second copy of a one-second sample, a minute late, is
not worth the airtime.  The Traccar transport is unchanged: its HTTP 2xx
already is the receipt, and `APP_DATABUF_UNACKED_SLOTS` defaults to 0 there.
- **`APP_DEBUG_DROP_DATAGRAMS`** (bench only, default 0) reports every Nth
send as sent and discards it, which is how a lost datagram looks from here.
- **Needs the server's copy detection.**  A server without it stores a
resent record twice.  Both the l0destar server (`server/`, with tests) and
the car's deployment have it.

### A drive keeps recording without a network
`STATE_IDLE` parked the loop while there was no registration and recorded
nothing but ignition changes.  The backlog's "drive into the backlog" path
only ran if a send failed first, and a modem in the middle of a
tracking-area update accepts sends.  At 10:57 the receiver kept fixing
through the 16 s outage and a single record was built.
- **With the key on, recording carries on into the backlog.**  `send_data()`
puts the records straight into it rather than hand them to a modem with no
registration, which would take them and then lose them with its bearer.
The first send after the network returns leads, and the backlog follows
once that send is answered.
- **The radio's retry timer runs from `STATE_SEND` too**, since a drive
recording through an outage cycles between collecting and sending without
passing the idle poll.  It is reset whenever a send finds the modem
registered, so a later outage is not measured from an earlier one.
- The ignition-on fault-code read and the update check wait for a
registration.  The read goes out as its own datagram at once and would be
lost, and an update cannot download without one.

### A late record says when it was built
The server filed every record at the moment it arrived.  So a record sent
late, from the backlog after an outage or again after an unanswered send,
landed in the track and the journey after records built later than it.  A
late ignition-on record behind an ignition-off one was worse: the server
saw an ignition-on and would have raised the ignition alert for a drive that
had already ended.
- **`age=<s>`**: a record sent 10 s or more after it was built carries its
age, worked out afresh at each send from its own `up=`.
- **The server files it at arrival time less age**, and when something
built later is already stored treats it as history.  History fills in the
track but raises no ignition alert, opens or closes no journey, and changes
no settings or track mode.  The packaged server sums journey miles in time
order, so a resent record adds no detour.  A late record that is still the
newest, such as an ignition-off recorded during an outage, is the latest
state and acts like one, at the time it happened.

### The report owed after an outage goes when the network returns
A drive that ends without a registration leaves a report owed, sent once the
modem registers.  The sleep loop only looked every `RESEND_POLL_S` (30 s),
and an accelerometer wake that came to nothing skipped the look altogether.
On 2026-09-27 the modem was registered again at 11:50:54 and the report went
at 11:51:32.  The LTE handler now ends the sleep wait as registration lands
(`modem_on_registered()`), and a pass that finds the report owed on a
registration already there goes straight to it.

## 0.4.62

### PSM sleep engages
The car has run `CONFIG_APP_PSM_SLEEP=y` since 0.4.58.  When the network
grants PSM, sleep leaves the modem registered instead of taking it to CFUN=0:
the modem falls into PSM on its own once the active timer runs down, and the
next wake resumes instead of attaching again.  A modem that stays registered
without ever reaching PSM would draw milliamps, so the sleep loop checks for
that and falls back to CFUN=0.  On the car the fallback fired on every parked
wake from 0.4.58 to 0.4.61 — "PSM granted but the modem is still awake 70s
on", about 90 s after each send — so every wake still paid the full attach
PSM exists to avoid, on top of the tail PSM adds.
- **The modem's sleep notifications are compiled in.**  `APP_PSM_SLEEP` now
selects `LTE_LC_MODEM_SLEEP_NOTIFICATIONS`.  Without it the link controller
never subscribes to `%XMODEMSLEEP`, so `LTE_LC_EVT_MODEM_SLEEP_ENTER` never
arrived and the check could not see a modem that had gone to sleep.  The
modem was very probably in PSM for most of those 90 s — on the bench, on the
car's home cell, it gets there 12 s after the reply — and the fallback then
woke it only to power it off.  The notification threshold comes down from
the stock 20 minutes to 60 s
(`LTE_LC_MODEM_SLEEP_NOTIFICATIONS_THRESHOLD_MS`).
- **The check measures from the radio's last activity.**  It used to arm a
deadline on one pass and judge it about 90 s later.  When that deadline fell
due on the pass of a timed report, the send had just woken the modem out of
PSM, so it read as awake and was powered off — one wake in four.  On the
bench, with 150 s wakes, it fired on the fourth wake as predicted from the
log, and the wake after it attached again (3.9 s, 3.3 s of it attaching).
modem.c now records the radio's last sign of life — a registration, an RRC
change or a wake from PSM — and the loop falls back only when the modem is
not in PSM and the radio has been quiet for the active time plus
`APP_PSM_SLEEP_GRACE_S`.  Six bench wakes, no false fallback.  The warning
now reads "still awake 70s after its last radio activity".
- **A wake from PSM takes about a second.**  On the bench, on the car's home
cell (O2 234-10), a timed wake that resumes from PSM was awake 0.92 to 1.35 s
with no attach, against 3 to 4 s when it attaches (0.4.61 on the car: median
3.0 s, 2.6 s of it attaching).  The modem enters PSM about 12 s after the
reply: the network releases the connection about 2 s after the last data,
then the 10 s active timer runs.  `wake_ms` ends when the modem is left to
fall asleep, so a PSM wake's figure leaves that tail out.
- **No RAI on this network.**  `%RAI` reports neither AS nor CP RAI on O2's
cells here, so the `SO_RAI` hints transport.c gives are ignored and the
connection stays up until the network's inactivity timer releases it.

### A wake from PSM still reports the signal
- **The reading is taken after the send.**  A wake that finds the modem in
PSM builds its record before the radio is up, and `%XMONITOR` has no
measurement to give from a sleeping modem, so on the bench every PSM wake's
record went out without `rsrp`/`snr`/`band`.  When a record goes out without
a reading, the wake now reads `%XMONITOR` once the reply is in, while the
connection that carried it is still up.
- **It travels as `ws=<rid>:<rsrp>:<snr>:<band>`,** beside `wt=` on the next
record, and like `wt=` it describes the record it names.  The server files
it there only where that record has no reading of its own, and never holds
it the way it holds a wake figure: the reading follows a send the server
answered, so the record is already stored.  No schema change; a server
without the change ignores the field.  On a Traccar build it rides as
`wakeRssi`/`wakeSnr`/`wakeBand` attributes, joined on the same
`wakeRecordId`.

### A part that does not answer at boot raises an alert
- **An INA228 or accelerometer that does not answer on I2C is alerted, not
just logged.**  The warnings reached the captured log, but they are silent
losses of what the device is for: with no accelerometer there is no
movement, impact or tow detection, and with no INA228 there is no battery
voltage, which the low-battery alert, the sleep safety gate and the
engine-running fallback all read.  The unit carries on reporting position as
though it were whole.  Seen on a new bench build on 2026-09-24, where the
INA228 did not ACK while the accelerometer on the same bus was fine.  Queued
to ride out with the first record, once per boot, so a board with a dead
part reports again after every restart, FOTA reboots included.
- **`CONFIG_APP_HW_FAULT_PRIORITY` (default 1)** sits above the 0 used for
settings changes and below the movement alarm's 2: a dead sensor needs
noticing, not acknowledging at 3am.  -2 silences it, for a bench board
deliberately running without part of its hardware.

## 0.4.61

### Telling a weak location from a weak antenna
The car reports -108 to -112 dBm on band 20, from two separate eNBs within
4 dB of each other.  That is cell edge, and O2 carries LTE-M on band 20 only,
so there is no better band being missed.  What a single reading from a single
parked spot cannot say is whether that is the location or the hardware.
- **Signal is sampled on its own cadence (`APP_SIGNAL_SAMPLE_S`, 60 s)**
rather than riding the cell group.  One reading per wake describes the
parking space and nothing else; separating a weak location from a weak
antenna needs readings from many places, because coverage swings tens of dB
along a route while a detuned or badly-fed antenna is close to the same
offset everywhere.  A drive now surveys the route.  `AT%XMONITOR` is free on
the radio — it reads measurements the modem already keeps for cell
reselection — so this costs an AT round trip a minute and about 23 bytes on
the records that carry it.  Skipped in track mode, which avoids AT commands
by design.
- **`CONFIG_APP_CONN_EVAL` (default n) adds path loss, RSRQ, CE level and TX
repetitions.**  `dl_pathloss` is the one that travels: RSRP says how strong
the signal arrived, path loss says how much was lost getting here,
normalised against what the cell says it transmits — so unlike RSRP it is
comparable across cells and distances, and excess attenuation in the antenna
path shows up in it directly.  `ce_level` above 0 says LTE-M is using
repetitions.  Off by default because unlike `%XMONITOR` it runs an
evaluation and is refused while the radio is busy, which on a drive with
GNSS running is much of the time; a refusal is not an error and the
`%XMONITOR` figures still go out.
- **`CONFIG_APP_NCELLMEAS` (default n) reports what else the modem can
hear.**  Camped on -111 dBm while a neighbour reads -95 is a selection
problem wearing an antenna problem's clothes.  The count matters too: a weak
antenna pulls the serving cell and its neighbours down together, so levels
alone cannot separate it from a bad location, but marginal neighbours fall
below the detection floor and the list thins.  The scan is asynchronous, so
the wake waits for it rather than powering the modem off underneath it.
- New columns `pathloss`, `rsrq`, `ce_level`, `tx_rep`
(`sql/2026-09-23_log_conn_eval.sql`).  None are carried forward: they are
measurements of a moment, and NULL means no evaluation ran.

### A wake stops paying for a second it did not need
- **Registration is signalled, not polled.**  `wait_for_registration()` slept
a whole second before its first look and stepped in seconds after that, so
every wake paid at least 1 s however fast the modem actually was — a quarter
of a 4 s wake.  It now waits on a semaphore the LTE event handler gives the
moment registration arrives, and checks the status once before blocking in
case the URC beat it there.  The slices left in the loop only feed the
watchdog; a registration inside one ends the wait immediately.

### PLMN selection optimization is back on
- **`CONFIG_LTE_PLMN_SELECTION_OPTIMIZATION=y`** (NCS defaults it on; this
build had turned it off).  Its help calls it faster "especially for
stationary devices", which is what a parked car is, and the attach is where
a wake's time goes.  It had been disabled so the modem would re-evaluate
operators each connection rather than stick with the last one — a fix for EE
on B3 winning selection over O2/Vodafone on B20, which locking the band list
to 8 and 20 has since settled on its own.  `attach_ms` now measures the
difference directly, so this is falsifiable rather than a hunch.

### A diagnostic for whether PSM is worth adopting
- **`CONFIG_APP_PSM_PROBE` (default n) asks the network for PSM and reports
the answer.**  The modem is at CFUN=0 for the whole sleep with PSM disabled,
so every wake re-attaches from scratch; PSM would make a wake an RRC resume
while drawing what an off modem draws.  Whether that is available cannot be
read off a modem that has never asked — `AT%XMONITOR` reports the
network-provided Active-Time, but a UE that does not request PSM is never
assigned one, so the field is empty either way.  The probe requests PSM
before CFUN=1 and logs `LTE_LC_EVT_PSM_UPDATE` at WRN, so on an
`APP_DEBUG_LOG` build the answer reaches the server's device log without
needing a console: "granted" with the timers, or "refused" when the network
returns an active time of −1.  Repeats are demoted to INF.
- **It observes without adopting.**  Sleep still ends at CFUN=0, which
detaches long before the requested active time could expire, so PSM never
engages and neither sleep current nor wake behaviour moves; the request only
adds a few IEs to the attach.  The requested active time (60 s) is
deliberately clear of both the timed wake, which powers the modem off within
a second or two of its send, and the 30 s ignition-sleep cadence.  Safe to
enable on a deployed vehicle, which is the point — it is the one place the
question can currently be asked.

### A slow wake says why it was slow
Six wakes on 2026-09-23 ran 3.9 s to 44.6 s on one cell, same RAT, no GPS
involved.  The records themselves showed the send was not the problem — 0.51
to 0.72 s from the device building a record to the server storing it, on the
fast wakes and the slow ones alike — so all of the variance is before the
record exists.  That is the LTE attach, which every wake pays in full: the
modem is at CFUN=0 for the whole sleep and PSM and eDRX are disabled, so
there is no registration to resume.  Neither of these changes that; they make
it measurable.
- **`wt=` gained a third part: how much of the wake was the attach.**
`wt=<rid>:<total_ms>:<attach_ms>`, stored in the new `attach_ms` column
alongside `wake_ms`.  Timed from the CFUN=1 that started the search to the
registration event that ended it, not from `wait_for_registration()`'s return
— that polls at 1 Hz and sleeps a second before its first look, so every
attach read as at least 1 s and was rounded to the second.  The event handler
runs on the URC, so this is the modem's own timing.  0 means the modem was
already registered and the wake paid no attach.
- **Records carry the serving cell's signal quality.**  One `AT%XMONITOR`
after each attach yields `rsrp=` (dBm), `snr=` (dB) and `band=`, converted
from the 3GPP indices on the device since that mapping is fixed by the spec.
The command is free on the radio — it reads measurements the modem already
keeps for cell reselection, with no over-the-air transaction — and costs one
round trip per wake, not one per record.  The figures ride the existing cell
group, but only while the reading is that record's own: the group also goes
out on a cell change and on a record built from a stored position, and on
those there is no fresh reading, so an old one is dropped rather than sent as
if it were taken now (`SIGNAL_FRESH_MS`, and the cell-change event drops the
reading it invalidates).  Never carried forward by the server either, unlike
the cell identity: signal moves continuously, and a copied value would read
as a measurement that was never taken.  This is what
makes the obvious hypothesis testable — LTE-M raises its repetition count as
coverage worsens, so the same procedure on the same cell takes several times
longer at a lower RSRP.
- Schema: `sql/2026-09-23_log_attach_signal.sql`.  On a Traccar build the
attach rides as a `wakeAttachMs` attribute and the signal as `rssi`/`snr`/
`band`.

## 0.4.55

### A quiet tilt poll no longer wakes the console
- **The parked sleep loop leaves the console suspended when a pass has
nothing to do.**  With tow detection on (`APP_TOW_TILT_DEG`, default 6) the
sleep wait is capped at `APP_TOW_POLL_S`, so a parked unit wakes every 30 s
for the tilt check, and every one of those passes resumed the console UARTE
first.  An enabled UARTE holds the HF clock, so each poll showed on the input
current as a brief ~100 µA hump over the ~35 µA sleep floor, spent on a pass
that reads the accelerometer twice, reads the ignition pin and logs nothing.
A pass is now quiet when the wait timed out, no ignition or accelerometer
interrupt is latched, no resend is owed and no timed report is due; a quiet
pass runs with the console suspended, and skips the log drain and 2 ms settle
before the next wait.  Every branch a quiet pass can still turn into — tilt
over the threshold, the tow re-arm, the orientation tamper check, a polled
ignition change, the accelerometer's INT1 still high, the modem
power-off, the wake-cost line and key-on — resumes the console first,
so nothing it logs is lost.  The bit-banged accelerometer reads still run the
CPU for about 2 ms per poll, so the hump shrinks rather than disappears.  Not
yet measured on hardware.

## 0.4.54

### Every engine-off wake reports what it cost
- **`wt=<rid>:<ms>` carries a wake's duration and names the record it sent.**
Engine-off telemetry is where a parked unit spends its power — each wake pays
for a modem bring-up, a registration, a fix and a send, and one that cannot
register pays the whole `APP_NETWORK_SEARCH_TIMEOUT` before giving up — and
none of that was visible afterwards: the stored row said what was sent, never
what it took to send it.  The sleep loop now times from the wake to going
back to sleep with the modem off, spanning the `RESEND_POLL_S` passes of a
report that had to wait for registration, since that is exactly where a bad
wake's power goes.  The server files it against the record named, in the new
`wake_ms` column.
- **The figure lags at least one record by necessity.**  A wake cannot measure
itself: the device is still awake when it builds the record, and on a bad
wake most of the time comes after that record exists.  So it is finished once
the wake is over, held in `wake_pending`, and emitted on the next record of
any kind.
- **Every record now carries `rid=`, the device's own id for it.**
Consecutive within a boot, so a gap in it is a record that never arrived, and
seeded at random at each boot, so no two boots reuse the same ids.  It is
what lets the wake figure name its record instead of meaning "the one
before" — which is the wrong row in exactly the case the figure is most worth
having.  A wake whose own send failed leaves its record in the backlog, and
the backlog is flushed *behind* the live record that describes it; the server
holds the figure on the `device` row until that record lands.
- A wake that built no record at all has nothing to attribute the figure to,
so it is logged and dropped rather than filed against an unrelated record; a
wake that skipped its send on the battery gate is not measured at all.  On a
Traccar build the pair goes out as `wakeRecordId` and `wakeMs` attributes of
the record carrying them, since Traccar cannot amend a stored position.
- Schema: `sql/2026-09-22_log_wake_ms.sql` and `sql/2026-09-22_log_rec_id.sql`
(`migrations/` in the packaged server).  Not to be confused with the existing
`waketime` column, which despite its name holds seconds of uptime.

### A parked unit that cannot reach the network stops looking
- **`CONFIG_APP_NETWORK_SEARCH_TIMEOUT` (default 300 s, 0 = no limit) bounds
the search.**  With the ignition off, the radio is left looking for a network
for this long — counted from the moment it is brought up, so the 60 s
`APP_NETWORK_REGISTRATION_TIMEOUT` is part of it — and then powered off until
the next timed report.  Nothing else keeps a parked unit awake, so this is
what bounds the power it spends somewhere the network cannot be reached.
Before, a timed wake that missed registration left the modem searching until
the next wake, up to an hour (it was left up on purpose so the record could
go out when registration arrived, and now still is, for the length of the
window), and a boot with the key off idled in the main loop with GNSS and the
modem both searching until the network came, however long that took.  A key
that has been turned off again on a wake or a boot that never registered,
and a drive that lost the network and then parked, waited the same way; they
give up at the same point.  Anything recorded while waiting goes to the
backlog for the next send that gets through.  The search is not limited with
the ignition on: the car is running, and the drive should be reported as
soon as coverage returns.
- **No fix is attempted without a network to send it over.**  A timed wake
that could not register ran the receiver anyway when a fix was due — up to
the cold-start timeout, five minutes — for a record that could only go to the
backlog.  The search is left to the next wake that has a network: the no-fix
backoff (1st, 2nd, 4th, 8th, 16th wake, then every 16th) now counts only
wakes with a network, so the first of them searches, and a movement fix stays
wanted until then.  The same at boot: with no network and the key off the
receiver is not started, and the unit goes to sleep with the modem searching
for what is left of the window; the sleep loop sends the first record, and
runs the power-on update check, if the modem registers in time.
- **A wake with no stored position now polls for the registration it needs.**
The report was only marked as owed when a record had been built and its send
had failed, so a unit with no position since boot — which builds no record —
left the modem searching with nothing watching for the registration that
would have let it search for a fix.  The report is owed whenever the wake
ends unregistered.
- **The wake interval backs off while there is no network.**
`ENGINE_OFF_BOOT_INTERVAL` — the cadence from boot until the first server
reply sets one — is an hour rather than 900 s, and each consecutive timed
wake that cannot register doubles the wait until the next, up to
`CONFIG_APP_NO_SIGNAL_MAX_INTERVAL` (default 86400 s, 0 = no backoff): 1, 2,
4, 8 and 16 hours, then a day.  A unit somewhere with no coverage at all —
an underground car park, a container, a shipped spare — was waking on its
full cadence to spend a bring-up and a search window on a send that could
not happen.  The first registration puts it straight back to the configured
interval, and so does confirmed movement, since the likeliest reason
coverage returns is that the vehicle has been moved into it.  The server's
interval is never overwritten: the backoff is local, and by the time a
record reaches the server it has already been cleared, so the `int=` the
device reports stays the one it was given.
- **Key-off during an outage no longer floods the backlog.**  With the last
send failed and the ignition off, the send state went round again to report
the change — once a second, for the whole outage, each pass pushing another
copy of the ignition-off record into the backlog and thinning the drive's own
records out of it.  It now hands over to the idle state, which records the
change once, holds it for the send that follows registration, and gives up at
the timeout above.

## 0.4.51

### A stale reply no longer costs a warning
- **A tag that fails to verify is logged at debug, not warning.**  The
response AAD binds a reply to the nonce of the request it answers, so a reply
the server sent to an earlier datagram fails the tag check by construction,
and `transport.c` already treats that as a stale reply: it skips it and
listens on for the one it wants, warning only if nothing valid arrives by the
deadline.  But `crypto_decrypt()` warned on every failed check of its own, so
each skipped reply still sent `psa_aead_decrypt: -149` to the server — 60 on
the car, 42 of them within seconds of a registration outage ending, when the
replies to the sends made during the outage arrive together.  An
invalid-signature status is now debug-only; any other status, a key or buffer
problem, is still a warning, and the transport's own `response decrypt
failed` still fires when no reply authenticates.

## 0.4.50

### An hour of sleep is no longer logged as an outage
- **A deliberate modem power-off is not a lost registration.**  The car's
device log carried a pair of warnings for every timed wake on 2026-09-20:
`registered again after 3628 s (status 5)` as the modem came up, and a second
later `registration lost (status 0) — waiting for the modem` as it went back
down.  Both were the firmware's own doing.  A timed wake brings the modem up
with CFUN=1, sends the record and powers it off again with CFUN=0; the modem
answers that with a not-registered URC, and the LTE event handler — which
logs a loss at WRN so a real outage and its length reach the captured log —
could not tell it from the network going away.  The 3628 s was the 3600 s
loop interval plus the bring-up: every hour of sleep read as an hour without
a network, and a real hour-long outage would have looked the same.
`modem_power_off()` clears the handler's state before CFUN=0, so the URC is
logged as the plain status change it is and the next registration has
nothing to be measured against; sleep entry, the end of a timed wake, the
parked-impact branch and the pre-reboot power-off in the update path all go
through it.  A genuine outage still open when the modem is powered off gets
its closing line, `powering off still unregistered, N s after losing the
network`, so the log never shows a loss without an end.  Verified on the
bench: sleep entry now logs `nw reg status: 0` at INF and nothing at WRN.

## 0.4.49

### Threshold alerts on OBD telemetry
- **`CONFIG_APP_OBD_ALERTS` queues an alert when a PID crosses a line.**
A comma-separated rule list, `"coolant>=90,rpm>6500,stft<-12.5/2"`, judged
on the live snapshot after every poll (`src/obd_alert.c`), so a slow PID is
checked as soon as its rotation slot reads it rather than when the next
record is built.  One alert per crossing, at `APP_OBD_ALERT_PRIORITY`
(default 1), worded `coolant 92C (>= 90C)`; a clear at priority 0 once the
value is back across the threshold by the hysteresis, a twentieth of the
threshold unless the rule gives one.  Rules re-arm at key-off, not on a
mid-drive reopen.  A rule that does not parse disables the list with the
reason logged.  On a Traccar build a coolant or intake alert is a
`temperature` alarm.  See KWIRE.md, "Threshold alerts".

### A cell change on the motorway no longer costs a minute of tracking
Two dropouts on 2026-09-19's long drive, at 10:43 and 11:00, each held the
track for a minute or two on a motorway with a clear sky.  Both were the
firmware making a routine LTE cell change worse; the captured log shows how.
- **The registration retry timer measures the current outage.**  When the
modem loses registration the idle poll starts a timer and, after
`APP_NETWORK_RETRY_INTERVAL` (300 s), brings the radio up again.  The timer
was cleared only by the poll seeing registration return, but the LTE event
handler flips `network_ready` back on its own after every blip, and the poll
is then skipped — so the timer kept the start of some earlier outage.  Every
later blip fired the bring-up at once: at 10:43:10 the modem reported status
4 while reselecting on the motorway, and 5 s later the log reads `no
registration for 300s — bringing the radio up again`; the same again at 11:20
(3 s) and on 2026-09-18 at 20:12 (21 s).  It now resets whenever the unit is
registered.
- **`modem_radio_up()` leaves a modem that is already up alone.**  The
bring-up reapplies the link settings and CFUN=1, which is what a modem
reinitialised after a fault needs (it comes back at CFUN=0).  Issued to a
modem that is already in normal mode it is not idempotent: `+CGDCONT` is
refused while attached (`CGDCONT: 65536` in the log), and `+COPS=0` makes the
modem start PLMN selection over even in automatic mode (Nordic's own advice
for leaving an unwanted network) — the likeliest reason the 10:43 blip became
63 s without a network, and a 30 s hole followed the 11:20 one (the EMM cause
9 rejects around that one were the network's, and happened before the
bring-up too).  The comparable blips left alone (09:19, 10:14) cost under
15 s.  It now reads `+CFUN?` first and does nothing when the modem is in
normal mode; a modem that is up but not registering is left to its own
periodic search.
- **A starved warm search says so.**  At 10:59:41 the receiver had a fix;
then none for the whole warm wait while the modem worked through a cell
change.  Whether LTE's idle-mode work was starving the receiver of windows or
an RRC connection was blocking it outright is not in the log, because a warm
wait recorded neither.  Priority mode is not the answer there: it takes the
radio from the very measurements the modem needs to finish a cell change, and
Nordic's note on the call is to time it away from anticipated data transfer,
which a drive never is.  So a warm wait now logs its starved epochs, and the
timeout line carries what the receiver saw (satellites, blocked or not), so
the next one can be read.
- **The fix wait is a deadline.**  It counted down its one-second semaphore
waits and ignored the OBD poll that runs between them, so the 60 s warm wait
above took 88 s.  It now runs to a `k_uptime_get()`-based deadline.
- **A receiver that fixed within the last half hour searches before it asks
nRF Cloud.**  The restart after a warm timeout makes the next collect a cold
one, and a cold collect with an assistance request outstanding fetched it up
front, pausing the receiver for the whole exchange.  At 11:01:11 that fetch
ran 21 s into a TLS connect timeout on the very link that had just failed,
before the search even began; the retry from the wait succeeded in 5 s.  With
a fix younger than `AGNSS_FIX_FRESH_MS` (30 min) the ephemerides are still
good, so such a collect searches first and only fetches from the wait after
`AGNSS_RETRY_INTERVAL_MS` (15 s) without a fix.  A receiver that has really
lost its data — boot, a long stop — still fetches first.

### Recovery brings the radio up the same way everywhere
- **`modem_recover()`'s CFUN cycle and library restart go through
`modem_radio_up()`.**  Both set the APN and CFUN=1 and nothing else, so a
modem that came back through either registered without `%REL14FEAT` and
`%RAI`, quietly costing the GNSS duty cycle — the gap `modem_rescan_plmn()`
already closes after its own CFUN=4.  Neither path ran on 2026-09-19.

## 0.4.48

### Telemetry can go to a Traccar server
- **`CONFIG_APP_TRACCAR=y` reports to Traccar instead of the l0destar
server.**  `src/traccar.c` is built in place of `src/transport.c` and sends
the same lines — records, alerts, fault-code reports — as OsmAnd-protocol
HTTP requests to `APP_TRACCAR_HOST` on its OsmAnd port (`APP_TRACCAR_PORT`,
5055), the device identified by its IMEI or `APP_TRACCAR_ID`, over TLS when
`APP_TRACCAR_SEC_TAG` names a CA.  The record builder, batching, the backlog
and the alert queue are untouched.  Record fields arrive under Traccar's own
attribute names where it has one (`power`, `ignition`, `sat`, `versionFw`,
`rpm`, `coolantTemp`, the fuel trims unscaled ...) and their own otherwise;
alerts become positions with `alarm=` set from the wording (movement, tow,
tampering, accident, powerCut ...).  Traccar's *custom* command is returned
in the response and goes through the same command parser as the l0destar
server's, so `int=`, `movealarm=`, `locate`, `fota` and `reboot` work from
there.  See `TRACCAR.md` for the mapping and what Traccar cannot do:
settings from the server, track mode, update adverts, the device log.
- **One TCP connection is kept across sends.**  Release assistance drops the
RRC connection after each response, and closing the connection after that
would need a fresh one just for the FIN, so `transport_close()` keeps the
socket and only hints the release; `transport_teardown()` drops it, which
now happens before every `lte_lc_power_off()` (a no-op for the UDP
transport, whose socket is already closed by then).  A request on a
connection the server has meanwhile dropped is retried once on a new one.
- **A 4xx answer drops the report, a 5xx keeps it.**  400 is Traccar not
knowing the identifier; holding such a report in the backlog would retry it
forever and escalate the modem recovery for a link that is fine.
- **A build with no update server skips the update check** instead of
failing DNS on an empty hostname at every power-on: `APP_FOTA_HOST` empty
and `APP_SERVER_HOST` empty, as a Traccar build has them.

## 0.4.47

### A short key cycle no longer leaves the unit idling awake
- **IDLE sleeps when the ignition is off and nothing is owed.**  Leaving
sleep on the ignition line needs it on for only 200 ms, but IDLE then spends
seconds in `modem_connect()` before it polls the line again; a key that was
off again by then left no transition to act on, and since sleep was only
entered from the send state the unit sat polling with GNSS running until the
next timed record (or the next key).  Seen on the bench on 2026-09-16 with a
quick ignition pulse: awake and silent for minutes until the ignition was
poked again.  The same idle followed a routine collection that found no fix.
- **A key cycle that is over by then still reports once**, from the cached
position, before sleeping — so poking the ignition to get an update works
whatever the pulse length instead of needing the key held for a second or
two.

### A tracker on the inline battery backup keeps reporting
- **`CONFIG_APP_BACKUP_SUPPLY` (default `n`) declares the backup module.**
The module holds the rail at about 9 V while car power is absent, which is
under both timed-report gates (`APP_BATTERY_POWEROFF_MV` 11.8 V, after which
the next check is a day away, and `APP_SLEEP_SAFETY_MV` 12.0 V): a unit whose
power had just been cut would have gone silent for 24 hours, the opposite of
what the module is for.  With the option set, a reading between
`APP_BACKUP_MIN_MV` (8.5 V) and `APP_BACKUP_MAX_MV` (9.7 V) with the ignition
off is backup power: the timed wake reports as normal and the two gates are
bypassed.  Off by default because without the module a car battery in that
band is flat.
- **`backup power: 9.05V` goes out at priority 1, `car power restored: 12.60V`
when the rail returns.**  A cut supply on a parked car is a tamper signal, so
it carries the movement alarm's priority rather than the low battery's.  The
same 60 s ignition-off settle guard as the low battery alert keeps a crank
sag out of it, and the low battery alert itself stays quiet in the band.
- **A power cut wakes a sleeping tracker.**  Nothing about a cut reaches a
sleeping unit on its own - the wake sources are the timer, the accelerometer
and ignition-present - so revision F of the module lifts the ignition line to
about 12 V for ~0.4 s as its boost starts.  The sleep loop now latches the
ignition interrupt rather than trusting the pin level (which is also why a
quick key cycle used to need a second or two to take), acts on a pulse that
landed while it was busy before the next wait, and on an ignition wake reads
the rail first: in the backup band it is the module's pulse, so
the unit reports at once (the `backup power` alert goes with that record,
without the settle wait) and goes back to sleep; anything else is the key-on
it always was.  Without the pulse a cut is still found at the next timed
wake.

## 0.4.46

### A timed report that misses registration goes out when the modem registers
- **The sleep loop sends it instead of powering the modem off.**  A timed
wake gives up on registration after `APP_NETWORK_REGISTRATION_TIMEOUT` (60 s)
and leaves the radio searching, and the record goes to the backlog.  When the
modem registered a minute or two later, the next pass of the sleep loop
powered it straight off, so the record waited for the next timed wake an hour
on.  Observed on 2026-09-14: the 07:57 wake gave up, the modem registered at
08:00:31 and was powered off at 08:00:57, and the record arrived at 08:59; the
same happened at 02:49 and 04:51.  A report that failed for want of
registration is now owed: the loop polls every `RESEND_POLL_S` (30 s) and, once
the modem registers, reruns the timed report — a fresh record, the backlog and
the server's reply — before powering the modem off.

### A parked unit's records no longer carry a phantom speed
- **A speed goes out only with the fix it came from.**  Every timed check-in
while parked reuses the stored position, and it used to repeat that fix's
speed too, for as long as the unit slept: on 2026-09-14 the car's hourly
records carried 0.68 mph from the fix taken after its 06:56 reboot, and the
page showed 1 mph.  A fix older than `SPEED_FIX_MAX_AGE_MS` (10 s) now goes out
with speed 0.
- **Every ignition-off record reads a residual GNSS speed as stopped.**  The
`IGN_OFF_STOPPED_KMH` cut (3.22 km/h, 2 mph) applied only to the record where
the key turned, so a fresh fix taken while parked, such as the one after a
reboot, still reported the receiver's standstill noise.  Above the threshold a
roll-away or a tow reports what it measured.

### Connect Kit builds from a fresh clone see satellites
- **The GNSS antenna settings are committed.**  The Connect Kit's GNSS
amplifier is powered from the nRF9151's COEX0 pin, which the modem only drives
once the modem antenna library has sent `AT%XCOEX0`.  NCS turns that library
on only for Nordic's own boards, and the settings lived in the gitignored
`makerdiary.conf`, so a fresh clone built Connect Kit firmware that could not
see a satellite.  They now live in
`boards/nrf9151_connectkit_nrf9151_ns.conf`, which every Connect Kit build
applies.

### Bench harnesses no longer reset themselves
- **The watchdog is armed only in tracker builds.**  Since 0.4.36 a missed
feed really resets the SoC, and the board test, provisioning mode, K-wire
discovery, the CAN and K-line tests, the accel, voltage and L-sense streams,
the CAN bench agent and the LTE power test all wait in loops that never feed
it, so each reset about 35-45 s in.

### A unit with no position sleeps instead of searching awake
- **With the ignition off and no fix since boot, it goes to sleep.**  A record
needs a position and sleep was only entered after a send, so a unit that
started where GNSS could not see the sky, such as an underground car park
after a key-off update, stayed awake with GNSS searching until a fix turned
up.  Its timed wakes now search for a first fix on the 1st, 2nd, 4th, 8th and
16th wake and then every 16th.

### An update no longer interrupts a drive or retries in a loop
- **No update starts while the engine is running.**  The main loop ran any
pending check on every pass, so a download usually began mid-drive: GNSS and
telemetry stopped for minutes, then the unit rebooted while driving.  It now
waits for the engine to stop; key-off and timed wakes still check, and a
manual `fota` command waits too.
- **A failed download backs off.**  It only bumped the failure count, so the
`fota=` in the next reply re-armed the check, within half a minute while
driving, stopping GNSS each time.  It now backs off like any failed check, 10
minutes doubling to 80; the `fota` command still overrides it.
- **One download budget per check.**  `APP_FOTA_DOWNLOAD_TIMEOUT_S` was meant
to bound a whole check, but each attempt started its own deadline, so one
check could keep GNSS stopped for about 40 minutes.  Every attempt now shares
the check's deadline.
- **The failure alert counts the attempts made.**  `fota: x -> y failed after
N attempts` always gave the configured number, even when the budget stopped
the check sooner.
- **A reverted update is reported once.**  The record of a staged update
survives a warm reset, and nothing marked its revert as reported, so every
later warm reset raised `failed to boot` again and sent the server another
`F,fota,failed` line.  Later boots now only restore the refusal of a version
that has used up its attempts.
- **An inhibited build says so.**  With `APP_FOTA_INHIBIT` the `fota` command
replied `fota: check queued` and cleared the record of a version that had
failed to boot, though no check would run.  It now replies `fota: updates
inhibited` and leaves the record alone.

### A late registration no longer leaves the IMEI unset
- **The IMEI is read before connecting.**  It was read only inside a
successful start-up connect, so a modem that registered after the 60 s
start-up wait left it unset for the whole boot: every send was dropped with
`IMEI not set`, and the power-on update check asked for `imei=unknown`.
`AT+CGSN` needs no network, so it is now read as soon as the modem library
starts.

### Command replies match what the unit does
- **`locatenow` and `tomtomnow` take a fresh fix while awake.**  The send path
stops GNSS before it runs the commands in a reply, so their record waited out
the 60 s fix timeout on a stopped receiver and reported the last known
position.  With the ignition on they now resume GNSS first.
- **A build without track mode ignores `track=`.**  `APP_TRACK_MODE=n`
compiles the mode out, but a `track=1` in a reply still set the flag and sent
`track mode ON`.

### The K-wire L line is driven only for a vehicle that needs it
- **Discovery tries K alone first.**  It drove the L line whenever
`APP_L_SEND_ENABLED` allowed, the default on v3.3 and v3.4, and its summary
said `L wire driven` whenever that setting was on, so it could not show
whether a vehicle needed L.  Each 5-baud init now goes out on K alone, and
again with L only if that gets no answer; the summary says `L wire needed`
only then and suggests `CONFIG_APP_KLINE_USE_L=y`.  A sweep that finds nothing
on K alone is repeated with L, which takes about as long again.
- **The runtime session can drive L.**  `kline_session_open()` always opened
on K alone, so a vehicle that needed L would pass discovery and then never
open a session.  With `APP_KLINE_USE_L` it drives L as well, after the same
short-to-battery test.

### The bench tools no longer leave a board drawing milliamps asleep
- **`reset.sh` does a pin reset.**  Its soft reset left the nRF9151 in debug
interface mode, drawing milliamps asleep until a pin reset or power cycle.
USB now re-enumerates on every reset, as it does after `flash.sh`.
- **`ifmcu/build.sh` refuses a clone without the whole fix.**  It builds only
a Makerdiary clone that contains PR #20's merge and has no local changes.  An
older version of the script patched the clone itself, which made a clone from
before #20 look fixed.

## 0.4.43

### A failed A-GNSS fetch no longer leaves a cold start unassisted
- **The in-search fetch is retried.**  When the receiver asks for assistance
and the fetch at the start of a cold search fails, `gnss_collect()` now
tries `AGNSS_RETRIES` (2) more times, `AGNSS_RETRY_INTERVAL_MS` (15 s) apart,
from inside the fix wait and only while the modem is registered; the
receiver keeps searching between attempts.  It used to make one attempt and
then wait out the search unassisted, with nothing asking again until the
next cold collect.  Observed on 2026-09-13: one fetch timed out at key-on
(-116, HTTP 0), the search took 2 min 23 s, and no telemetry went out
meanwhile.
- **GNSS priority mode is only requested when the receiver is starved.**
Every cold collect turned it on straight away and re-armed it every 30 s,
holding it for the whole search — over two minutes in that same cold
start, during which the modem dropped off the network.  It is now requested
only after `GNSS_PRIO_STARVED_EPOCHS` (5) consecutive epochs flagged
`NOT_ENOUGH_WINDOW_TIME` — Nordic's documented trigger, and the count its
location library uses — and not again while the modem's 40 s window may
still be running.  The first request in a search logs at WRN, so it reaches
the server's device log.

## 0.4.42

### A lost datagram no longer silences a parked unit
- **A reboot always leaves something to wake on.**  Settings live in RAM, so
every boot starts at the compiled `APP_ENGINE_OFF_LOOP_INTERVAL` — 0 on
these builds, meaning "never wake to report" — and only a server response
restores the real value.  One lost record was therefore enough to silence a
parked unit indefinitely.  Observed on 2026-09-12: the unit booted into
0.4.39 at 19:21:18, sent its post-boot record (the modem accepted the
datagram; the server never saw it, and logged no rejection), got no
response, and then had no telemetry timer for 90 minutes until the key
turned — uptime 5519 s on the next record, so it had neither rebooted nor
crashed.  `ENGINE_OFF_BOOT_INTERVAL` (900 s) is the cadence until the first
response, which then replaces it, including with 0.
- **`fw=` and `rst=` are cleared by the reply, not by the send.**
`s_fw_pending` was cleared as soon as `transport_send()` accepted the
datagram, so the once-per-boot diagnostics were discarded even when nothing
received them — precisely the case where the reset cause is worth having.
They now clear on a decodable response, the only proof the record arrived,
and ride the next record until then.  It is why the boot above is
unexplained: its `rst=` went out once and was lost.

## 0.4.39

### A waiting update installs at key off
- **`fota_check()` runs on the way into sleep**, so an update the server has
advertised is installed when the engine stops rather than at the next
telemetry wake.  The device already knew one was waiting — `fota=<version>`
rides every response, including the reply to the ignition-off record it has
just sent — but the key-off path reached `STATE_SLEEP` without passing any
of the three `fota_check()` call sites, so the pending flag sat there for
up to an hour.
- Key off is also the right moment for it: the radio is still registered
from that last record, the battery has just come off the alternator, and
the vehicle is not about to be driven.  The alternative was a download an
hour later on a colder battery, and only on a unit that still had an
engine-off interval to wake on.  A no-op when nothing is pending, so an
ordinary key off costs no traffic.

### The "updated to" notification comes from the server
- **The device no longer raises it; it only logs it.**  It could only ever
raise it on the one boot that writes the MCUboot confirm flag — every later
boot returns at `boot_is_img_confirmed()` — and on that boot it was an alert
queued in RAM that had to survive a working link and no reset before the
next send.  When it did not, nothing re-raised it, so an update that worked
perfectly could look silent and a missing notification meant nothing either
way.
- The server raises it instead, in `fw_check_running()`, when the version a
device reports in `fw=` matches the version it was told to stage.  That is
state rather than a one-shot event: it survives every reboot and arrives
with the first record that gets through.

### A failed update is remembered, reported, and not retried forever
- **The device knows whether its own update took.**  What it stages is
recorded in `__noinit` RAM, which survives the reboot that applies it, and
the next boot compares it against what is actually running: the same
version means success, anything else means MCUboot reverted it.  Until now
the device had no memory of having tried, so a bad image was downloaded
again on every wake — 300 KB an hour with the engine off, which is a
flattened car battery rather than a missed update.
- **A reverted version is blocked locally** after `FOTA_MAX_ATTEMPTS` (2),
and the block is version-scoped: the `fota=<ver>` advert that rides on every
response stops meaning anything for that version, so no manifest is fetched
either, while a newer version is still picked up automatically.
- **Two new lines tell the server what happened**: `F,fota,staged,<new>,
<old>` before the reboot, and `F,fota,failed,<staged>,<running>` from the
boot that finds itself running the old image.  Sent as their own datagrams
like the DTC report, queued until there is a link.
- **`status=blocked` in the manifest is understood** as the server
withholding an image from this device, with an optional `reason=`.  Logged
once, not retried, and scoped to that version.
- **The bare `fota` command is the manual retry**: it clears the local
block, the attempt record and the failure holdoff, so an operator can force
another go at a version the device has given up on.

## 0.4.37

### The tracker stopped tracking mid-journey on a car with charging control
- **The vehicle sheds its alternator on purpose, and that read as "engine
off".**  Once the battery is topped up this car's ECU cuts alternator output
to save drag, and two days of logs show the rail sitting at 12.2-12.5 V for
up to 140 s at a stretch — at any engine speed, including 2000-2500 rpm —
before climbing back to 14.3 V on overrun.  Parked, the same battery rests
at 12.0-13.1 V.  The driving-with-charge-cut band therefore overlaps the
engine-off band and is frequently *below* it, so no voltage threshold
separates the two.  `ENGINE_RUNNING_VOLTAGE` (13 V) was being crossed dozens
of times per drive and each crossing dropped the unit to its engine-off
cadence in the middle of a journey.
- **The debounce that was supposed to cover this was not in the path.**
`engine_is_running()` was a bare compare with no hysteresis at all, and the
`ENGINE_STOPPED_COUNT` counter lived only in `data.c`'s sampler — so
`main.c` demoted on a single sub-13 V reading and never consulted it.  Both
call sites now go through one function, which is the only place the voltage
verdict is formed.
- **Demotion needs corroboration, promotion does not.**  Nothing but an
alternator puts the rail above `ENGINE_RUNNING_VOLTAGE`, so voltage still
promotes on its own.  Going the other way now needs the rail low *and* the
vehicle standing still *and* both sustained for `ENGINE_STOPPED_HOLD_S`
(300 s); any GNSS speed above `ENGINE_MOVING_KMH` restarts the hold, so a
charge-cut episode cannot accumulate towards a stop however long it runs.
Key-on-engine-off while rolling — a tow, a coast — holds the running
cadence, which is the side to err on for a tracker.  Replaying both versions
over the logged drives: 39 false "engine stopped" calls mid-drive, now none.
- **Unchanged where the ECU answers.**  A fresh RPM figure still settles it
outright, so this only bites builds with no K wire, no session, or a reading
gone stale.  `ENGINE_STOPPED_COUNT` is replaced by `ENGINE_STOPPED_HOLD_S`,
`ENGINE_MOVING_KMH` and `ENGINE_FIX_MAX_AGE_S` — a wall-clock hold rather
than a sample count whose real duration depended on which state was polling.
- **The averaging in `battery_read_voltage()` was miscredited.**  Its
comments claimed it existed to suppress "~12 V readings mid-drive on a car
with no charging fault".  Those readings are real and no amount of averaging
removes them.  The eight-conversion average stays — it rejects alternator
ripple, worth a few tens of mV — and the comments now say so.

## 0.4.36

### A fatal error halted the unit instead of rebooting it
- **The firmware defines its own `k_sys_fatal_error_handler()`.**  Zephyr's
default calls `arch_system_halt()`, which locks interrupts and spins
forever, and `CONFIG_RESET_ON_FATAL_ERROR` (Nordic's opt-in reboot handler)
was not enabled.  So any fatal error anywhere — bus fault, failed assert,
stack overflow, a fault in any thread — killed the whole device: no
telemetry, no console, no ignition wake and no accelerometer alerts, because
interrupts were off, and nothing short of pulling power recovered it.  That
is the state a unit was found in after a drive on 2026-09-12, dead for hours
with the key having been cycled several times.
- **The handler leaves a note before rebooting.**  Reason, PC and LR go into
a `__noinit` struct that survives the warm reset, and dbglog folds them into
the `rst=` field of the next record that reaches the server:
`rst=sw+fatal:4@0x2a1c8` instead of a bare `rst=sw` that reads like a
commanded reboot.  Enough to place the fault in the map file.

### The watchdog is armed at the top of main(), not the end of bring-up
- **Arming it last caused a FOTA revert loop.**  The nRF watchdog cannot be
stopped once started and is not cleared by a soft reset, so after any
reboot — a FOTA swap, a fatal error — the previous image's watchdog is
still counting down its 12 s window while the new image boots.  With
`watchdog_init()` at the end of bring-up, behind the modem connect and the
A-GNSS fetch, the app did not take ownership until about eleven seconds in
and the watchdog fired first, at the same point every boot.  A swapped-in
image therefore never reached `fota_confirm_image()`, MCUboot reverted it,
the old image downloaded it again, and the unit spent 300 KB a cycle going
nowhere.  Armed at the top of `main()` the app takes ownership within a
couple of hundred milliseconds — task_wdt allocates the same hardware
channel, so the reload feeds the running watchdog — and every slow step in
bring-up already kicks as it waits.
- **The reset cause is logged at boot and cleared there.**  RESETREAS bits
are sticky until something reads them, and until now that only happened
when the first telemetry record was built.  A unit resetting during
bring-up never got that far, so the bits accumulated and a reading of
`sw+wdt` could not distinguish "rebooted, then watchdogged" from "one of
these happened three boots ago".  Reading it at boot makes each line the
cause of that one reset.  A unit already in a watchdog loop needs a pin
reset or a power cycle, which is what stops the watchdog.

### The watchdog was never armed
- **`task_wdt_init()` is given the hardware watchdog, and the timeout
callback lets it fire.**  Neither layer was active: Zephyr only configures
the hardware fallback when `task_wdt_init()` is passed a device, and this
passed NULL, so `CONFIG_TASK_WDT_HW_FALLBACK=y` did nothing; and task_wdt
only reboots by itself for a channel registered with no callback, so the
empty callback replaced that reboot with nothing.  A thread that stopped
feeding was therefore never noticed — which is how a unit that blocked
inside a modem call sat dead in a car for over an hour, ignoring the
ignition and the accelerometer, until it was power-cycled by hand.  The
callback deliberately does not call `sys_reboot()`: leaving the hardware
watchdog unfed resets the SoC a couple of seconds later and RESETREAS then
records a watchdog reset, so the next record carries `rst=wdt` rather than
the `rst=sw` of an ordinary commanded reboot.
- **`CONFIG_TASK_WDT_MIN_TIMEOUT` 100 ms -> 10 s.**  That symbol is how
often the background timer feeds the hardware watchdog, so with the fallback
finally armed it is also how often the CPU wakes during an engine-off sleep.
The default would have been ten wakes a second for the whole sleep; at 10 s
(the maximum the symbol allows) the cost is a rounding error against 134 uA.
- **The sleep wait is sliced.**  An engine-off sleep waits up to an hour in
one `k_sem_take`, far past the 32 s window, so it now waits in 20 s slices
and feeds between them.  A slice that expires does not take the semaphore,
so wake behaviour is unchanged.  Two operations that cannot be sliced — the
A-GNSS REST fetch and the modem's DNS lookup — are bracketed with kicks
instead, and the A-GNSS request timeout is 20 s rather than 30 s so that a
full timeout still fits inside the window.

### A modem crash recovers itself
- **`CONFIG_NRF_MODEM_LIB_ON_FAULT_RESET_MODEM=y`** replaces the
`DO_NOTHING` default.  A modem fault was logged and then ignored, and every
modem call returned `-NRF_ESHUTDOWN` from then on: the unit stayed awake,
fed and tracking GNSS, but mute.  Whether it ever came back depended on
`s_connected` still reading true at the moment of the crash — if it did,
`modem_recover()` reached its 30-minute restart branch eventually; if it
did not, the escalation timer never started and nothing recovered it short
of a reboot.  The library's reset thread now reinitialises within a second,
and unlike a reboot it keeps the databuf backlog.
- **`CONFIG_NRF_MODEM_LIB_FAULT_STRERROR=y`** so the fault line names the
reason (`NRF_MODEM_FAULT_BUS`) instead of printing a bare `0x4`.  It is an
ERR, so dbglog carries it to the server.
- **STATE_IDLE brings the radio back up.**  A reinitialised modem comes back
at CFUN=0 with no APN, no `%REL14FEAT` and no `%RAI`, and nothing awake put
those back — so the fix above on its own would have traded "mute until
reboot" for "mute until the next key cycle".  While unregistered, the idle
poll now calls `modem_radio_up()` (settings + CFUN=1, no wait) every
`APP_NETWORK_RETRY_INTERVAL`, which until now was defined and referenced by
nothing.  Not a blocking connect: the one-second poll stays in charge, so
the ignition line and the K-wire keep-alive keep being serviced.

### A late reply no longer costs the socket
- **A response that fails the tag check is skipped, not treated as the end
of the exchange.**  The response AAD binds a reply to the request nonce,
which is fresh random bytes per send, so a reply the server sent to an
earlier datagram cannot authenticate against the current one — by design.
Track mode already knew that and kept reading; the normal path did not, and
logged `psa_aead_decrypt: -149` / `response decrypt failed: -13` and closed
the socket instead, so the next send had to build a new RRC connection,
which made the next reply later still.  Both paths now read on until the
caller's deadline and report the skipped count with the fresh reply (INF) or
with the failure (WRN), which also distinguishes "the reply was late" from
"the only reply we got would not decrypt".  Nothing that fails to
authenticate is ever acted on; this only changes how long the socket
listens.
- **The response window is 4 s rather than 2 s** (`RESPONSE_TIMEOUT_MS`).
RAI releases the radio after each datagram, so a reply arrives after an
idle-to-connected transition and possibly a paging cycle, which two seconds
does not reliably cover on LTE-M.  Only paid when a reply is late or lost,
and only on the sends that ask for one.

### Modem recovery no longer blocks the whole firmware
- **`lte_lc_connect()` is gone from `modem_connect()` and
`modem_recover()`.**  It ends in a semaphore take of up to
`CONFIG_LTE_NETWORK_TIMEOUT` — 600 s by default, and this build never
overrode it.  Both escalation branches called it, so a unit that reached the
CFUN cycle or the modem restart in bad coverage stopped doing everything
else for up to ten minutes at a time: no ignition read, no accelerometer
service, no K-line keep-alive, no console output, and no watchdog kick.
From outside it was indistinguishable from a dead unit.
- Recovery now brings the radio up with `lte_lc_normal()` and returns.
STATE_IDLE already polls registration once a second while servicing
everything else, and records an ignition change that happens during the
outage, so waiting inside the recovery call bought nothing.
`modem_connect()` waits with the same polled helper `modem_rescan_plmn()`
uses, bounded by `APP_NETWORK_REGISTRATION_TIMEOUT` (60 s) and feeding the
watchdog each second, and leaves the radio searching when it gives up.

## 0.4.32

### Batch size is a build-time option
- **`CONFIG_APP_BATCH_SIZE` (default 3, range 1-16) replaces the hardcoded
`BATCH_SIZE` in `config.h`.**  Every other cadence and threshold in that
header already comes from Kconfig, so the one knob that decides how many
records ride in a datagram was the odd one out: changing it for a bench run
or a per-device build in `remote.conf` meant editing tracked source.  The
trade-off it sets is unchanged - a larger batch raises the record rate
(0.33/s at 1, ~0.6/s at 3) because each send costs an RRC connection and a
GNSS re-acquisition, at the price of the page updating every N records
instead of every cycle.  Values above three mostly hand the decision to
`BATCH_FLUSH_BYTES`, which flushes a datagram before it can overflow;
ignition changes, settings syncs and send failures still flush at once.

## 0.4.31

### Rail-fault alerts name the rail, not the domain
- **`RAIL:<net> fail` replaces `RAIL:<domain> rail fail`.**  K_EN switches two
rails (PP3V3_K and PP12V_K) and CAN_EN one, but the alert only carried the
domain name, so a K-line fault said `RAIL:K rail fail` with no way to tell
the 3.3V shifter supply from the 12V K output.  Each sense line now carries
its schematic net name, and the alert and the error log list the sense
line(s) that were not up when the timeout expired: `RAIL:PP12V_K fail`, or
`RAIL:PP3V3_K+PP12V_K fail` when both are down.  A domain with no named
senses still falls back to the domain name.

### Network mode is LTE-M only
- **`CONFIG_LTE_NETWORK_MODE_LTE_M_GPS` replaces
`CONFIG_LTE_NETWORK_MODE_LTE_M_NBIOT_GPS`.**  NB-IoT is no longer enabled in
`%XSYSTEMMODE`, so the modem will not fall back to it when LTE-M is
unreachable.  Registration has one RAT to scan instead of two; the cost is
that a site with no LTE-M coverage now has nothing to fall back to.  GNSS is
unaffected and stays enabled.
- **`CONFIG_LTE_MODE_PREFERENCE_LTE_M` dropped.**  Every
`CONFIG_LTE_MODE_PREFERENCE_*` symbol depends on one of the two dual-mode
network choices, so keeping it alongside a single-RAT mode is an unmet
dependency, and Zephyr's warnings-as-errors turns that into a failed build.
lte_link_control now sends preference 0 (auto), the value `%XSYSTEMMODE`
takes when one RAT is enabled.
- **Set in `remote.conf.example`'s `[common]` as well as `prj.conf`.**  A
per-device build layers only `[common]` and the IMEI section over `prj.conf`,
so that is where a fleet-wide RAT change belongs.

### Registration outages: visible, and the key-off record no longer waits
- The 16-minute silence on 2026-09-12 (08:51-09:07) was the modem losing
LTE-M and searching until it found NB-IoT.  Registration changes were logged
at INF, so the captured log showed nothing, and STATE_IDLE waits for
registration before it looks at anything else, so the ignition-off record
was built when the network came back rather than when the key turned: right
position, 15 minutes late.  Losing and regaining registration now logs at
WRN with the outage length, and the idle wait records an ignition change
straight away from the current fix (or last known position) and sends it
the moment registration returns instead of collecting it again.  The wait
also polls every second rather than every five, so the K-line keep-alive
stays inside P3max and the session is not dropped each time round.
- **"dbglog: N lines dropped" every datagram** was the deferred log core
overflowing its 1 KB buffer on every send (three ~300-byte record lines
logged back to back, and the log thread only wakes on a 1 s timer or ten
queued messages).  That count is global and level-blind, so the marker was
reporting lost console INF lines as if they were lost warnings.  The buffer
is now 4 KB with a wake threshold of 3, and dbglog keeps the core's count
apart from its own, reported as "console lines dropped (log buffer
overflow)".  Bench builds with `CONFIG_LOG_MODE_IMMEDIATE=y` warn that the
two settings have no effect; that is expected.

### IF MCU patch dropped - both fixes are upstream
- makerdiary/nrf9151-connectkit#20, the follow-up that routes every IF MCU
power-off path through the SEVONPEND-clearing helper, merged on 2026-09-10.
`ifmcu/patches/` is gone and `ifmcu/build.sh` builds the Makerdiary clone
unmodified; it now refuses a checkout that predates #20 rather than one that
merely predates #19. Neither PR is in a published Makerdiary release (v2.0.0
is from June 2026), so Connect Kits still need the IF MCU firmware built from
current `main` and flashed once by hand, as QUICKSTART.md describes. An
existing clone with the old patch applied needs `git checkout -- .` before
`git pull`.

### L-line sense streamer (bench)
- **`CONFIG_APP_L_SENSE_TEST`** (v3.3+ only) samples L_SENSE at 5 Hz from
boot and prints each reading in millivolts with its LOW/HIGH classification
against `CONFIG_APP_L_SENSE_LOW_MV`, marking transitions.  It opens by
asserting L_SEND for 2 s so the pulldown and the sense can be verified
against each other, then releases the FET and only observes the wire.
Loops forever like the accel and voltage streamers.
- **`CONFIG_APP_L_SENSE_LOW_MV` default raised from 1500 to 2800.**  The
SAADC pull-up ladder measures ~65K to VDD on v3.3, not the ~400K the sense
code assumed, so a grounded L wire reads ~2.0 V rather than 0.7-0.9 V and
the old threshold never classified it LOW.  A high, open or shorted line
still pins at the 3.6 V full scale; 2800 sits midway.  This also fixes
`kline_l_line_probe()`, which would have reported every healthy L wire as
shorted to battery.

### GPS rail fault no longer switches the bias tee off
- **A GPS rail that fails its rail-sense check at power-up now stays
enabled.**  `hw_domain_request()` used to treat every sensed rail the same:
if the sense line did not report the rail up within 50 ms it parked the
domain's pins and drove the enable low, which for the AUX/GPS domain meant
no antenna bias for the whole session.  That protection exists to stop the
nRF backfeeding a dead rail through a peripheral's clamp diodes, and on
v3.x no signal pin terminates in the GPS domain, so there is nothing to
protect.  A pin-less domain now keeps GPS_ENABLE high through the fault,
counts as on, and returns success; the `RAIL:AUX rail fail` alert and log
line are unchanged.  Domains with signal pins (CAN, K) behave as before.
- `hw_domain_faulted()` exposes the sticky fault, and the boot self-test
uses it to report the GPS rail without queueing a second alert.

## 0.4.26

### Faster telemetry while driving: one poll shape, records batched three to a datagram
- **The K-wire poll is the rotating one everywhere.**  RPM, speed, throttle
and load every call and one slow PID in turn, four or five exchanges instead
of thirteen, merged into a live snapshot; a slow value keeps its last
reading for up to 30 s.  The GNSS fix-wait tick now runs that poll (it
sampled RPM alone before), so the record built after the fix takes the
snapshot and normally costs no bus time; it polls itself only if the
snapshot is more than a second old.  The tick still never opens or reopens
a session.
- **`BATCH_SIZE` is 3.**  Each send costs an RRC connection and, because
GNSS and LTE share the antenna, a fix re-acquisition; with a record now
costing about a second, three per datagram roughly doubles the record rate
(~0.6/s from ~0.33/s) for a page update every five seconds or so.  Ignition
changes, settings syncs and send failures still flush at once.
- **The batch flushes against the datagram cap**, not the record buffer:
`BATCH_FLUSH_BYTES` leaves room for one more record plus log lines under
`UDP_PACKET_SIZE`.  The old threshold sat above what the transport can
send, which a larger batch would have hit as `-EMSGSIZE`.
- Track mode defaults move to a steady one record a second
(`APP_TRACK_PERIOD_MS` 1000) carrying the full 26 Hz IMU burst
(`APP_TRACK_IMU_SAMPLES` 24); 500 ms still works for two a second.

### Sleep-state power: wake interrupts moved off GPIOTE IN channels
- The two sleep wake sources (ignition sense and the accelerometer's INT1)
were edge-triggered, which on the nRF91 allocates a GPIOTE IN channel and
keeps the pin-detect logic clocked for the whole sleep, ~20-45 uA on the SiP
by Nordic's figures.  Both are now level-triggered (`GPIO_INT_LEVEL_LOW` on
the active-low ignition sense, `GPIO_INT_LEVEL_HIGH` on INT1), which routes
through the PORT/sense path and costs nothing while waiting.  Detection is
unchanged: sleep is only ever entered with the ignition off, so the one
transition that can matter is the sense pin going low, and INT1 is an
active-high pulse that idles low.  nrfx re-arms a level trigger after every
callback while the level persists, so both ISRs now disarm themselves and
the sleep loop re-arms the ignition wake before each wait (after the
semaphore reset, so a level already present is not swallowed).  The
awake-side impact trigger keeps its edge configuration.
- Measured on a v3.2 board across a 10K series resistor: sleep current down
from ~140.8 µA to 134 µA.

## 0.4.24 - track mode and minor bugfix

### Track mode (`APP_TRACK_MODE`, [TRACK_MODE.md](TRACK_MODE.md))
- **A server-side switch that turns the tracker into a live data logger.**
While it is on and the ignition is on, GNSS is stopped and a record goes
out every ~500 ms with the ECU's fast PIDs (RPM, speed, throttle, load every
cycle, the slow ones one per cycle in rotation, so the K wire sees four or
five exchanges a cycle rather than thirteen) and a burst of up to sixteen
IMU samples drained from the sensor's 26 Hz FIFO (`acc=`).  The transport
holds the socket and keeps the RRC connection up between sends
(`RAI_ONGOING`) instead of releasing the radio after each one.  Key-off
ends it with the usual final record; a switch-off from the server resumes
GNSS and the normal state machine.
- **The switch rides on every server response** as `track=<0|1>` beside
`fota=`, so a rebooted device converges on it.  The firmware acts only on a
change.  Records built in the mode carry `tm=1`.
- **The mode ends with the drive.**  The server clears the switch on the
ignition-off record, and after an hour of silence from a device that never
sent one; the firmware drops the mode on ignition-off and ignores a
`track=1` that arrives with the ignition off.  A switch left on by a page
that was never revisited no longer puts the next drive, or a device
rebooting after an update, into the mode.
- **Driving devices now read a server reply at least every
`APP_RESP_POLL_S` (30 s).**  Before, a send while moving never waited for
one, so a setting changed on the server did not reach the device until it
stopped.
- Server: `device.track_mode`, `log.track_mode`, `log.imu_burst`
(migration in `remote_tracker/sql/`), `/api/1.0/trackmode`, the live
stream sends every row and polls at 250 ms in the mode.  The tracking page
gains a **track** toggle and, while on, replaces the map with a dashboard:
RPM and redline, speed, throttle and load bars, a friction circle with a
learnt forward axis, a 60 s strip chart, and the slow values as tiles.

### No low-battery alert from a crank
- **The low-battery warning waits for the ignition to have been off for
`BATTERY_WARN_SETTLE_S` (60 s) and re-checks the line before alerting.**
Cranking pulls the rail to 9-10 V for a second or two, and the ignition
sense can read "off" for a moment inside that sag; the firmware then built
an ignition-off record at the bottom of it and raised "low battery: 9.8V"
on a healthy car.  A flat battery is still flat a minute later, so nothing
real is delayed by more than that.

## 0.4.22

### Warnings and errors reach the server (`src/dbglog.c`, `APP_DEBUG_LOG`)
- **Every WRN/ERR log line is kept in RAM and sent with the next telemetry
record that gets through.**  A deployed unit has no console, so until now a
stall in telemetry left nothing to read but the gap.  A second log backend
captures the lines (4 KB static: a 1 KB head that keeps the onset of an
incident and a 3 KB tail that keeps its most recent lines, evictions
counted), and `send_data()` appends as many as fit beside the record as
`L,<uptime_ms>,<E|W>,<module>: <text>` lines, at most
`APP_DEBUG_LOG_PER_RECORD` bytes per record.  They are freed only once the
datagram has left, so an outage's lines wait it out and arrive with the
first record after recovery.  Consecutive identical lines are collapsed into
one plus a "repeated N times" marker.  Nothing goes on the air while the log
is quiet.
- **The reset cause is reported on the first record after boot** as
`rst=<cause>` (`wdt`, `sw`, `pin`, `por`, `bor`, `lockup`, ...), read from
RESETREAS and then cleared so each boot reports only its own.  The server
already understood the field; the firmware never sent it.
- **Known-benign lines are not sent.**  `GNSS blocked by LTE` and the
A-GNSS `JWT needs modem time` wait were logged at WRN but are routine, and
now log at INF.  Lines the firmware does not own are excluded by a short
table in `dbglog.c` (module name plus message prefix): nrf_cloud's
once-a-second `Modem does not have valid date/time` during that wait, and
the modem's ERROR reply to `AT%REL14FEAT` on every boot.  The console still
shows all of them.
- Server: `L,` lines are appended on receipt to `/var/log/tracker/device.log`,
each stamped with the wall-clock time the device logged it (derived from the
`up=` field of the record they arrived with, or the receipt time marked
`(rx)` when there is none) plus the raw device uptime.

### An update announces itself before the download, not only after it
- **`fota: x -> y available, downloading` is sent as the transfer starts**,
standalone, once every gate (version, board, battery, NB-IoT) has passed.  A
multi-minute download followed by a reboot was otherwise a silent gap in
telemetry, and one that never completed showed nothing until the failure
alert.  Raised once per advertised version, like that failure alert, so a
download retried on later wakes does not repeat it.  The socket the send
brings up is closed again before the download opens its own.

### Battery voltage is averaged, and the ECU's RPM decides "engine running"
- **Every battery read now averages 8 INA228 conversions** 3 ms apart instead
of trusting one.  Alternator ripple and ignition noise on the 12 V rail can
drop a single ~1 ms conversion a volt or so low, which is how a car with no
charging fault reported 12.01 V while being driven — and the engine-running
logic took that at face value.  Bus and shunt conversions run back to back
(~2.1 ms per cycle), so the spacing guarantees each sample is a fresh
conversion.  A NACK drops that sample rather than failing the read; a read
only returns -1 when no sample succeeded.  When the samples span 0.5 V or
more the min, max and average are logged (`VBUS noisy: ...`) as evidence.
- **A fresh RPM figure from the ECU now overrides the voltage proxy
everywhere.**  The main loop already preferred `obd_rpm()`; the telemetry
builder in `data.c` still set `engine_running` from voltage alone every
record, so on K-wire builds the two disagreed whenever the rail dipped.
`engine_is_running()` has moved to `data.c` and is exported, and the
per-record check follows the same precedence: RPM > 0 is running, RPM 0 is
stopped, and only with no fresh RPM (no K wire, no session, stale reading)
does the 13 V threshold with its 10-reading hysteresis apply.

### A-GNSS no longer competes with the GNSS search it is meant to help
- **Assistance is fetched before GNSS starts**, while the radio is entirely
LTE's.  It used to run from inside `gnss_collect()` during a cold search, and
GNSS and LTE share one RF front-end on the nRF91: a cold search wants long
uninterrupted windows, leaving a TLS handshake plus a multi-kilobyte download
almost no airtime.  That is the `-116` (`ETIMEDOUT`) with `HTTP 0` — the
request never reached the server at all, so it was never a credentials or API
problem.  The boot-time call asks for full assistance rather than a targeted
request, since the receiver has not started and so has not asked for anything
specific yet.
- **The remaining in-search path yields the radio.**  `agnss_fetch()` now
pauses GNSS around the download and resumes it afterwards, using
`gnss_resume()` rather than `gnss_start()` so a warm receiver is not turned
cold.  `gnss_stop()` only reports success when the receiver was actually
running, which is how the boot-time call knows to leave it alone.
- **A failed fetch is retried.**  `gnss_collect()` cleared the pending request
*before* attempting the fetch, so one timeout cost the assistance for the
whole cold start with no retry until the receiver independently asked again.
The request is now only cleared once the fetch succeeds.

### Accelerometer alert priority backoff (`APP_ACCEL_ALERT_BACKOFF_S`)
- **One physical event no longer produces a string of urgent alerts.** Impact,
tilt/tow and movement all raise the same high-priority alert and routinely
trip together — opening a glovebox the tracker lives in gives a movement
alert, then a tilt alert, then another movement alert. The first now goes out
at `APP_ACCEL_ALERT_PRIORITY` and opens a window; anything inside it is sent
at `APP_ACCEL_ALERT_BACKOFF_PRIORITY` (default 0, normal) instead. Nothing is
suppressed — every alert is still delivered and logged, just not urgent.
- **The window is fixed, not sliding** (default 300 s), so once it expires the
next event is urgent again. Sustained interference still raises one
high-priority alert per window rather than silencing itself by persisting.
- Applies to all six accelerometer-derived alert sites: awake and parked
impact, tilt/tow, tamper orientation change, and movement.

### Unsendable telemetry is held instead of discarded (`src/databuf.c`)
- **A record whose send fails is now buffered rather than thrown away.**
`data_reset()` runs unconditionally after a send attempt, so an outage used to
cost the position data for its whole duration — a twelve-minute coverage drop
on 2026-09-05 left a hundred-mile drive with no track at all for those twelve
minutes, even though the device was up throughout and the data existed.
- **Statically allocated, so the risk is a link-time one.**
`APP_DATABUF_SLOTS` (32) x `APP_DATABUF_REC_MAX` (512) is ~16 KB of BSS; a
size that does not fit fails the build rather than the device, and there is no
allocation to fail in a tunnel. Application RAM went from 66,416 to 84,024
bytes of a 154,264 byte region, leaving ~70 KB free.
- **A full buffer is thinned by half, not truncated.** Dropping the newest
loses the recovery and dropping the oldest loses the start of the outage, so
instead every second record is discarded and the sample interval doubles. 32
slots then cover 2.7 minutes at 5 s, or 21 minutes at 40 s after three
thinnings — a complete track at coarser resolution rather than a truncated
one. That 12-minute gap would have come back at about 20 s spacing.
- **Draining never delays live telemetry**: `APP_DATABUF_FLUSH_PER_CYCLE` (2)
datagrams ride alongside the current record, each packed to stay inside the
transport's packet limit, kicking the watchdog and asking for no reply.
- Ring, decimation, packing and refusal of oversized records are covered by a
host-compiled test (FIFO order under capacity, order and span preserved across
three thinnings, nothing lost when the link is down, oversized records refused
rather than truncated, multi-record buffers split correctly).

### Modem recovery no longer tears the radio down (`src/modem.c`)
- **Losing coverage is now left to the modem**, which handles registration,
cell reselection and RAT reselection autonomously — the same way a phone does.
Previously three consecutive failed sends triggered `lte_lc_offline()`, which
deregisters, and five triggered a full modem-library shutdown. At a five
second cadence that is roughly fifteen and twenty-five seconds of trouble, so
a motorway tunnel was enough to fire it. Both paths discard everything the
modem knows about local cells and force a full band scan afterwards, which on
LTE-M and NB-IoT takes minutes — making the outage substantially longer than
doing nothing, and risking the 3GPP backoff timers on top.
- **Escalation is now time-based and only counts time spent registered but
unable to send**, which is the contradictory state actually worth acting on
(usually a PDP context the network has silently deactivated).
`APP_MODEM_STUCK_CFUN_S` (default 600) and `APP_MODEM_STUCK_RESET_S` (default
1800) replace `APP_GSM_ESCALATION_POWERCYCLE`, `APP_GSM_ESCALATION_SLEEP` and
`APP_GSM_RECOVERY_SLEEP_INTERVAL`. Time spent unregistered is not counted.
- **Send failures while unregistered no longer count.** Registration state
comes from the LTE event handler rather than being inferred from a failed UDP
datagram, which carries almost no information about the radio.
- **GNSS is never stopped for a modem problem.** The old recovery called
`gnss_stop()`, so a radio outage also lost position for its whole duration —
the difference between a gap in the telemetry and a gap in the journey. A
12-minute hole in a drive on 2026-09-05, ending on NB-IoT with no position
data at all, is what that looked like.
- `modem_recover()` lost its failure-count parameter; `modem_is_registered()`
and `modem_send_ok()` are new.

## 0.4.16

### IF MCU: SEVONPEND fix on every power-off path (`ifmcu/patches/`)
- makerdiary/nrf9151-connectkit#19 put the Connect Kit's nRF52820 into
SYSTEM OFF on USB unplug and found that `sys_poweroff()` needs SEVONPEND
cleared first, but applied that only to the unplug path. The charger poll
and the shell `shutdown` still called the bare poweroff, and the poll can win
the race after an unplug (the BQ25180 drops VIN-good at a higher voltage than
the nRF52820's VBUS detect) and hang the chip at ~2 mA with the fixed path
queued behind it on the same workqueue. `ifmcu/patches/0001-ifmcu-system-off-
sevonpend.patch` routes all three sites through one helper; `ifmcu/build.sh`
now applies `ifmcu/patches/*.patch` before building. Drop the patch once it is
merged upstream. See QUICKSTART.md.

### Update inhibit for bench builds (`CONFIG_APP_FOTA_INHIBIT`)
- **New flag, default off.** Leaves the update machinery compiled in but never
uses it: no manifest fetch at power-on, no download, and a server advertising
a newer version or sending a manual `fota` command is ignored.  The power-on
check is unconditional, so without this a local build — version 0.4.0, below
whatever the fleet is on — is swapped out within seconds of booting and the
change under test never runs.
- **Deliberately not `APP_FOTA=n`**, which also stubs out
`fota_confirm_image()`.  An image installed over the air boots on probation
and MCUboot reverts it on the next boot unless that call runs, so disabling
the whole subsystem would make a test build delivered by FOTA roll straight
back.  With the inhibit the image is still confirmed.
- Logged once as a warning so it is obvious from the console why a unit is
not updating.

### K-line vehicle init at boot (`CONFIG_APP_KLINE_DISCOVER`)
- **`kline_vehicle_init()`** in `hw_kline.c`: opens a diagnostic session with
the vehicle's ECU over K and reports the outcome on the console and as an
alert (priority 1 on success), then the tracker starts as normal.  Stages,
each gated by its own Kconfig: the KWP2000 5-baud init (ISO 14230-2) on 0x33,
the ISO 14230-4 fast init (`APP_KLINE_INIT_FAST`), the 5-baud handshake on a
list of known addresses (`APP_KLINE_INIT_ADDRS`, with a raw capture of any
address whose handshake breaks down), and full physical-address sweeps of
both inits (`APP_KLINE_INIT_SWEEP`, ~15 min).  `APP_KLINE_INIT_DIAG` adds an
L-hold and a listen window for meter-and-wire checks.  Nothing is sent over K
beyond the init itself.  See KWIRE.md.
- **10.4 k / 9600 data bytes go through UARTE1** via the nrf HAL (the Zephyr
UART driver only knows a fixed list of rates); GPIO bit-banging is kept for
the 5-baud address, the wake-up pulse, and the bench loopback.  The bit-bang
receiver's few-percent rate error misread the last bit of a real ECU's key
byte, which is what made the handshake fail.  `APP_KLINE_BAUD` sets the
rate (default 10400); the slow init retries at the other of 9600/10400 when
the sync byte does not decode.
- **Result:** a 2006 Toyota Harrier 2.4 (ACU30) answers on ECU addresses
0x13/0x29/0x58/0xB4 with KWP2000 key bytes E9 8F at 9600 baud, on K alone;
the handshake completes on all four.
- **OBD-II telemetry over the K wire** (`APP_KLINE_TELEMETRY`, default off):
each telemetry record carries the mode 01 PIDs the ECU supports — RPM, speed,
coolant and intake temperature, load, throttle, MAF, timing advance, fuel
trims, the malfunction lamp and the stored-code count — polled at the moment
the record is built.  The support bitmap is read once per session and only
advertised PIDs are requested.  The session is opened once and held for the
drive rather than per record, since a 5-baud init holds the bus dominant for
2.4 s; a request that times out reopens it once.  Values travel as scaled
integers so the packet needs no float formatting.  New `obd_*` columns on the
server's `log` table.
- **Fault-code reporting** (`APP_KLINE_DTC_REPORT`, default off): stored codes
are read after ignition-on and whenever the stored-code count in mode 01
PID 01 changes — that byte is already read by every telemetry poll, so a code
appearing or clearing mid-drive is caught immediately with no extra bus
traffic, and there is no periodic re-read.  There is no ignition-off read:
sleep is only entered with the ignition off and the ECU unpowered, so it
could only ever time out.  Codes are sent as a standalone
`D,<code>,...` line carrying the complete current set.  The server reconciles
it against a new `dtc` table (device, code, `raised_at`, `cleared_at`,
`active`), alerting at priority 1 on codes appearing and 0 on codes clearing,
and keeping every occurrence as history.  A failed read sends nothing rather
than an empty set, which would wrongly clear live faults.  Read-only.
- **Review fixes** before any of this ran on a vehicle: a silent ECU was being
reported as "no fault codes", which would have cleared every live fault on the
server (a timeout now returns an error, and the session is dropped at
ignition-off so a stale one cannot be mistaken for a working one); the
mid-drive fault-code trigger was hung off `STATE_IDLE`, which a drive never
enters with `BATCH_SIZE` 1, so it could not fire until the next key-on; the
RPM accumulator's minimum started at zero and so never moved; `obd_close()`
cleared the abort flag one line after it was set; and the per-frame request
tracing written for discovery was running in the poll path, which with
`CONFIG_LOG_MODE_IMMEDIATE` is synchronous console I/O about once a second
forever.
- **A silent mode 03 is disambiguated by the stored-code count.**  Treating
silence as a failure is right in general, but ECUs that never answer mode 03
when they hold no codes — the reference Toyota among them — then never report
at all and retry forever.  Mode 01 PID 01 carries the count independently, so
silence is read as an empty set only when that count is zero.  Failed reads
now back off for 30 s instead of retrying every loop iteration.
- **Fault-code reporting retries until a report lands.**  The count watch only
fires on a change, so a failed ignition-on read would otherwise mean codes the
ECU already had were never reported at all.
- **Fault-code alerts are batched**: one notification per event listing the
codes, not one per code — a single root fault routinely raises three or four.
- **`obd_speed` is stored in mph**, converted server-side with the same
constant and in the same function as GNSS speed, so the two speed columns are
directly comparable.  The wire stays km/h, which is what both sources natively
produce, and firmware-internal use stays km/h because the coast-to-stop
threshold is expressed that way.  The column changed from an integer to
`decimal(5,2)` to match `speed`.
- **The ECU's own figures now drive the tracker's movement and engine-state
logic**, with automatic fallback when it is not answering.  Vehicle speed
(PID 0x0D, km/h by J1979 on any market's vehicle) replaces GNSS speed for
"are we moving": across 106 stationary records the ECU read 0 km/h throughout
while GNSS averaged 0.66 mph and peaked at 5.11 mph.  Engine RPM (PID 0x0C)
replaces the 13 V charging-voltage proxy for `engine_running`, which was
mis-reading a running engine as stopped and dropping the tracker to its 30 s
engine-off cadence mid-drive.  Both are refreshed every 3 s by the keep-alive
rather than only when a record is built, since records are 30 s apart in the
engine-off state.
- **The diagnostic session is kept alive across a whole cycle.**  P3max is 5 s
and a tracker cycle does not naturally stay inside it: the OBD poll happens
after the GPS fix, so the send and idle that follow are unprotected and a slow
send alone can exceed it.  The RPM sampler covers the fix wait; a new
`obd_keepalive()` on the main loop covers the rest, firing only after 3 s of
silence and reading mode 01 PID 01 — which is also the stored-code watch, so
it costs nothing extra.  Reopening is rate limited to two per minute, after
which the firmware stands off for a minute rather than re-initialising the
bus every cycle.
- **Engine RPM is sampled ~1 Hz**, not once per record, from a new
`gnss_set_tick()` callback on the GNSS fix wait — the thread is otherwise
asleep on a semaphore there, and running on it means no locking against the
rest of the K-wire code.  Reported as `obd_rpm_min` / `_max` / `_avg`
alongside the instantaneous value.  The sampler never opens a session.
- **Ignition-off is handled throughout the K-wire runtime path.**  Every entry
point checks it, a poll in flight abandons its remaining PIDs on the first
timeout with the ignition gone instead of burning one per PID, runtime
requests use a 250 ms timeout against discovery's 1 s, and the session is
closed without StopCommunication when the ECU is already unpowered.
- **`src/kline_obd.c`** holds the application layer — which PIDs to ask for,
unit conversion, record formatting — while `hw_kline.c` keeps the wire and
the discovery.
- **Discovery and the runtime session are now separate operations.**
`APP_KLINE_INIT_AT_BOOT` is renamed `APP_KLINE_DISCOVER`: a one-shot
investigation of an unknown vehicle that hunts protocol, rate and addresses,
asks each responder what it supports, and ends with a summary plus the
`local.conf` block that configures the runtime path — so the log only has to
be read once.  Addresses that handshake but answer nothing are listed as
inert.  Alongside it, `kline_session_open()` / `kline_obd_pid()` /
`kline_session_close()` are the polling path: no address hunting, no rate
retry, no capability probing, opening at `APP_KLINE_ECU_ADDR` (new, default
0x33) and `APP_KLINE_BAUD`.
- **ECU identification and fault codes** (`APP_KLINE_IDENT`, `APP_KLINE_DTC`,
both default off): with a session open, ask each address who it is —
StartDiagnosticSession, ReadEcuIdentification, OBD mode 01 supported-PIDs /
MIL and DTC count / RPM / coolant, mode 09 VIN — then read stored, pending and
permanent DTCs (modes 03/07/0A), decoding each to its P/C/B/U form and
following multi-frame responses.  Every request is read-only; mode 04, which
erases codes and the readiness data with them, is deliberately not
implemented.  On the reference vehicle 0x13 is the engine ECU (PID bitmap
BE 1F B8 00, live RPM and coolant, speed on PID 0D); it supports no PID above
0x15 and ignores every non-OBD service, so no VIN is available over K.
- **`APP_KLINE_BAUD` and `APP_KLINE_INIT_ADDRS` are now unconditional.**  They
had `depends on APP_KLINE_DISCOVER`, but `hw_kline.c` is compiled for every
board and reads both as values, so turning the boot init off broke the build.
- **Terminology:** the interface is now called the K-wire (ISO 14230-1
K-line) throughout — Kconfig prompts, board_test.sh, console banners,
comments.  "ISO-9141" was inaccurate: the physical layer is ISO 14230-1 and
the protocol in use is KWP2000 (ISO 14230), not ISO 9141-2.  ISO9141.md is
replaced by KWIRE.md, which covers the bench loopback test, the in-vehicle
session init and the reference-vehicle configuration.

### LTE TX power / brown-out test mode (`src/lte_power_test.c`)
- **New bench rig, `CONFIG_APP_LTE_POWER_TEST`** (build with
`LTE_TEST=1 BUILD_SUBDIR=build_lte_test ./build.sh`). Replaces the tracker:
the modem registers once at boot, then the board idles with LED1 on. An
ignition OFF->ON edge — or ENTER on the serial console, when USB is attached
(a PSU-only run, the point of the test, has none: USB takes over the power
input) — starts a ~10 s burst of uplink UDP datagrams pushed at the
modem as fast as it will queue them, keeping the radio transmitting for the
whole window — the sustained full-power TX load of a unit in a low-signal
area. LED2 joins LED1 for the burst; if the supply carries it, all three LEDs
light and hold until ignition is turned OFF, which returns the rig to LED1
alone and re-arms the trigger. A brown-out resets the board
instead, so LED3 never lights and the unit comes back up at LED1 only. The
burst reports progress and the modem's own VDD reading (`AT%XVBAT`, sampled
under TX load) every 2 s, so sag is visible on the console before it becomes
a reset.
- **`led_mask()`** added to `led.c`: direct steady-state control of LED1-3
(stops every pattern timer first), used by the rig for its fixed LED states.

### Relay support removed (firmware + server)
- **The latching relay is gone from the product, so it is gone from the code.**
`src/hw_relay.c`, `APP_RELAY_CONNECTED`, the four `APP_PIN_RLY_*` assignments,
`APP_BOARD_RELAY_FB_ON_AUX` and its `hw_domain.c` park/release entries, and the
`relay=` server command are all deleted.
- **`always_on` went with it.** Its only effect was holding the relay set
regardless of ignition, so `APP_ALWAYS_ON`, `g_settings.always_on` and the
`ao=` command are removed too.
- **Wire format changed.** The settings-sync group is now `,int=<n>;ma=<n>`
and the server response is `1,<int>,<ma>[,<cmd>]` — one field shorter in both
directions. The server (`/var/www/tracker/main.py`) drops `ao` in lockstep:
`UPDATE_KEYS`, the `ao` extras key, the `/api/1.0/config` field, and the
response builder. **Sequencing matters** — an older image parses the shorter
response with `matched == 2`, which fails its `>= 3` gate and silently discards
both the settings and the `fota=` indication riding the command field. Publish
the firmware first, let the fleet take it, then restart the server.
- The unused `ALWAYS_ON_POWER` macro (a leftover from the Polaris port,
referenced nowhere) is removed as well.
- **Dropped the relay-only battery wake.** `do_sleep()` armed a
`BATTERY_CHECK_INTERVAL` countdown when `loop_interval == 0` so a relay unit
could still wake to check the battery and cut power — but the telemetry block
it fed is gated on `loop_interval > 0`, so it only ever produced a wake that
did nothing. It is gone with the relay.
- The `device.always_on` column is left in place on the server; nothing reads
or writes it now.

### Board test boot noise (`board_test.sh`, `src/main.c`)
- **The boot rail self-test is skipped in board-test builds.** Tests 1 and 2
walk the same rails interactively moments later, so at boot `hw_selftest()`
only cycled them a second time and pushed the start prompt off the screen.
- **Module logs default to warning** in the generated test overlay
(`APP_LOG_LEVEL=2`). Every test prints its own result with `printk`, so the
driver init chatter was pure scrollback; warnings and errors still print, and
`VERBOSE=1 ./board_test.sh` puts them back at info.
- **No more serial port menu** — the console is always the first
`/dev/cu.usbmodem*` (the Connect Kit's DAPLink exposes two). `SERIAL=` still
overrides.

### Demo mode (`APP_DEMO_MODE`)
- New build flag that masks latitude and longitude wherever the firmware
prints them on the console — the telemetry records echoed by `send_data()`, the
`locate`/`tomtom` alert text logged by `alert_enqueue()`, and the board test's
raw-fix line (`board_test.sh` copies the flag into its generated overlay).
`APP_BOARD_TEST_HIDE_COORDS` stays the stricter board-test option — it drops
the field rather than masking it, and wins if both are set. Coordinates are matched by
shape in `demo_mask_coords()` — five or more decimals at the start of a field —
so the timestamp's fractional seconds, the `%.2f` voltages and the `%.1f`
temperatures print as usual. Console only: the record and the alert still carry
the real position to the server.

### v3.3 carrier board (`Kconfig.boards`, `board_test.sh`)
- New `APP_BOARD_L0DESTAR_V3_3` profile, extracted from the KiCad netlist in
`../hardware/l0destar_v3.3/`. Same map as v3.1 — split OBD domain, four
rail-sense inputs, MCP2518FD XSTBY, no INA228 ALRT — except LED1 and LED3
swap pins (P0.28 / P0.26), L_SENSE arrives on P0.14 (AIN1) and the PP3V3_GPS
rail sense moves to P0.05 to free that AIN channel. Selectable from
board_test.sh, where it is now the default entry.

### K-wire L line (`src/hw_kline.c`)
- **Driving the L line is now off by default on every board before v3.3**
(`APP_L_SEND_ENABLED`). Those boards switch the 2N7002 pulldown straight
across the wire, and an L wire shorted to battery is indistinguishable from a
healthy idle one — both sit at 12-16 V — so a 5-baud init saturates the FET
into the short, where it dissipates 1-12 W in a SOT-23 and fails inside the
first address bit. Roughly half of those failures involve the gate, which puts
battery voltage on the L_SEND GPIO, past the nRF9151's absolute maximum. The
pin is still parked low (FET off); `kline_l_send()` is now the only way to
assert it and returns `-EPERM` where the gate is off. Cost is the L half of a
5-baud init, which nothing implements yet.
- **L_SENSE support (v3.3+)**, which is what makes that short detectable.
v3.3 taps the wire through a 1N4148 (cathode to L) and a 47K: the diode blocks
the vehicle's 12 V from the pin, so the line can only be read by sourcing
current into it. `kline_l_sense_mv()` samples it on the SAADC with the
internal pull-up resistor ladder engaged — ~0.7-0.9 V when the line is pulled
low, full scale when it is high, open or shorted. A GPIO input cannot do this
(the nRF's ~13K pull-up against the 47K leaves a grounded line at ~2.7 V,
above VIH) and Zephyr's ADC driver hard-codes the ladder to bypass, so this
goes through nrfx directly. `kline_l_line_probe()` pulses the pulldown for
5 ms and reports whether the line followed; `kline_test()` (board test step
10) prints both readings.
- The SAADC can only sample AIN0-AIN7 = P0.13-P0.20, so `kline_l_sense_init()`
rejects an `APP_PIN_L_SENSE` outside that range and reports the sense
unavailable rather than silently returning garbage.

### Board bring-up test (`src/board_test.c`)
- The tilt and impact steps merged into one accelerometer test: it streams
live roll/pitch instead of demanding 90° on each axis, keeps the impact
interrupt armed throughout, and continues at the first impact (reported with
its metrics). The suite is 11 steps now, not 12.

## 0.4.9

- Rail sensing was boot-only — the README's headline v3.1 feature wasn't
actually protecting anything. hw_domain_request() raised the enable, slept 15 ms
and assumed success. If a load switch failed, hw_can_init() would then drive
CS/SCK/SDI as outputs into an unpowered MCP2518FD — precisely the clamp-diode
backfeed the README's Notes exist to prevent. The request path now waits for the
domain's sense line(s), and on failure re-parks every pin, drops the enable,
alerts once (latched so it can't spam the 5-deep queue), and returns -EIO.
hw_can_init/hw_can_power_on/kline_power_on now bail instead of driving.
hw_domain_request and kline_power_on changed from void to int.

- The self-test's "rail off" check would false-alarm on healthy boards. It
sampled once after a fixed 20 ms. Nothing on these rails is actively discharged:
PP3V3_CAN carries 10.2 µF (S9C5 + two 100 nF) draining through the parked
CAN_CS/CAN_INT pulldowns in series with their 10 K pull-ups once the MCP2518FD
and MAX33041 drop out of regulation — roughly 130 ms to fall below the sense
threshold. PP12V_K is ~100 nF against the 280 K sense divider plus the
TJA1027T's sleep current, which lands in the same tens-of-ms range as the old 20
ms window. Both now poll with a 500 ms timeout, keeping the per-rail alert
labels.

## 0.4.5

### Ignition-off telemetry (`src/main.c`, `src/data.c`)
- **The final ignition-off point is no longer lost to a latching race.**
  `collect_data()` bakes the ignition state into the record, but `STATE_SEND`
  then set `previous_ignition` from a *fresh* read of the line.  Those differ
  routinely: the collect blocks up to `GPS_FIX_TIMEOUT_MS`,
  `handle_ignition_state()` re-reads every loop iteration, and `BATCH_SIZE` is
  1, so turning the key any time between the two left the server marked as
  told "off" while the record it received said "on".  The transition was
  consumed unsent, the state machine slept, and the drive ended on an
  ignition-on point at the parking spot.  `previous_ignition` now tracks what
  the record actually carried, the line is re-read after `send_data()`, and a
  pending change routes back through `STATE_GPS_COLLECT` instead of to sleep
- A no-fix record is no longer discarded outright either.  `collect_data()`
  returned 0 without a fix, and both ignition-off paths advanced
  `previous_ignition` regardless, so that transition was lost too
- `force_record` (set only for an ignition change) builds the record from the
  last known position instead.  At ignition-off that is where the vehicle is;
  `speed` and `satellites` report 0 rather than stale values, and the cell
  fields go out with `cl=1`
- `cl` was previously hardcoded to 0, so the GPS fallback the protocol already
  described could never actually occur
- A transition whose send fails no longer advances `previous_ignition`, so it
  is retried rather than lost to one bad send
- Coast-to-stop now requires a live fix, so a stale speed can't start it
- Still dropped if the unit has had no fix at all since boot: the CSV would
  carry empty lat/lon into the server's `log` row

### Per-device firmware builds (`remote.conf`, `push_fw.sh`, `src/fota.c`)
- Images are built and published per IMEI, from `remote.conf` rather than
  `local.conf`, so a bench session's board config can't ship to a deployed
  unit.  The server resolves `/fw/manifest.txt?imei=` to that device's
  manifest; a device not listed gets no `fota=` and no update
- Manifests carry `board=<APP_BOARD_ID>[+can][+kline][+aio]` and the device
  refuses an image that doesn't match its own build
- `push_fw.sh` refuses to publish a build carrying bench settings, and reads
  the server over HTTPS (`/fw/published.txt`) rather than ssh
- `VERSION` holds `0.4`; the patch number is derived from what is published
  and never committed
- Removed a stray `CONFIG_APP_DEBUG_IGNITION=0` from `makerdiary.conf`, which
  applied to every Connect Kit build including deployed units and was masked
  on the bench by `local.conf`

### Over-the-air updates (`src/fota.c`, [FOTA.md](FOTA.md))
- MCUboot added via `sysbuild.conf`, splitting the 1 MB flash into two 416 KB
  slots. **The first build carrying it must be flashed over SWD** - a unit
  running a pre-MCUboot image has no bootloader to swap slots
- `pm_static.yml` pins the flash map so later builds stay installable by the
  bootloader already on deployed units, and an image that outgrows its slot
  fails the build instead of silently re-laying-out the map
- Zero-polling trigger: every telemetry response carries `fota=<latest>`
  (server reads fw/manifest.txt, cached on mtime); the device compares against
  its running build locally and only fetches the manifest + image when the
  server has something newer.  Steady state costs no extra requests.  One
  unconditional check at power-on; bare `fota` server command forces one
- Served from the telemetry TLS port 65481 - the one TCP path forwarded to
  the server - whose listener protocol-sniffs the first two bytes and answers
  HTTP GET/HEAD on /fw/* with keep-alive + 2 KB range support alongside the
  telemetry framing (`_handle_fw_http` in the server)
- Device trusts the endpoint via a dedicated sec_tag (42, auto-provisioned
  with the same private CA): telemetry tag 1 carries leftover DTLS/PSK
  credential types in modem NVM, and a mixed tag breaks cert-mode TLS connects
- `./push_fw.sh` releases an update: build, stale/non-newer refusal, upload,
  atomic manifest flip, then end-to-end endpoint verification (CA, manifest,
  ranged 206) the way a device fetches.  Manifest URL carries `?imei=&v=` for
  per-device staging
- Failed attempts hold off retries (10 min doubling to 80 min) since the
  server re-advertises on every response
- Verified on the bench (v3.0): 0.4.0 -> 0.4.1 advertised on a sleep
  telemetry wake, downloaded, swapped, rebooted and self-confirmed unattended,
  with `fota:` alerts at both ends of the swap
- Downloads are deferred below `CONFIG_APP_FOTA_MIN_BATTERY_MV` (12.0 V);
  nothing is written to flash before that gate, so an update can't drain a
  weak battery and a brownout mid-download can only spoil the secondary slot
- A swapped image is `BOOT_UPGRADE_TEST` until `main()` finishes bring-up and
  calls `boot_write_img_confirmed()`, so firmware that hangs or faults during
  init is rolled back on the next boot
- Version lives only in the `VERSION` file, feeding `<zephyr/app_version.h>`,
  the MCUboot image header and the comparison in `fota.c` - they can't drift.
  Reported to the server as `fw=` in the settings-sync field and by `config`
- Application flash use 156 KB -> 178 KB of the 320 KB app partition

### v3.1 carrier board (`Kconfig.boards`)
- v3.1 board profile re-extracted from the KiCad netlist in
  `../hardware/l0destar_v3.1/` and corrected: CAN_CS/SDI/SCK/SDO were
  rotated (now P0.15/16/17/18, header J3-23..26) and ACC_INT1 moved
  P0.31 -> P0.30, since P0.31 carries the 12V rail sense
- Split OBD domain (`CONFIG_APP_BOARD_SPLIT_OBD_DOMAIN`): v3.1 has three
  independent load switches, not v3.0's shared OBD_ENABLE.  GPS_ENABLE
  (P0.13) gates the bias tee, CAN_EN (P0.23) gates PP3V3_CAN, K_EN (P0.10)
  gates PP3V3_K + PP12V_K.  New `HW_DOMAIN_CAN`; the K-line moves to
  `HW_DOMAIN_K`, so selecting one OBD interface no longer powers the other
- Four rail-sense inputs instead of three: PP3V3_GPS (P0.14), PP3V3_CAN
  (P0.22), PP3V3_K (P0.0) and PP12V_K (P0.31).  The three 3.3V senses are
  100K/1M dividers off their own rail (high = up, ~3.0 V, ~3 uA); the 12V
  sense is a 2N7002 inverter with a 100K pull-up to the always-on rail and
  reads **low** when PP12V_K is present (`APP_BOARD_RAIL_ST_12V_ACTIVE_LOW`).
  All four are read with no internal pull so they can't fight the dividers
- `hw_selftest()` follows the split: `CONFIG_APP_OBD_MODE=1` cycles CAN_EN
  and checks PP3V3_CAN only, mode 2 cycles K_EN and checks PP3V3_K plus the
  inverted PP12V_K

### Sleep-state power
- Console UARTE is suspended for the duration of the blocking wait in
  `do_sleep()` and resumed on every wake (`CONFIG_PM_DEVICE`).  An enabled
  UARTE holds the nRF91 HF clock even with no traffic (~600-900 µA at 3.3 V),
  which accounted for the bulk of the ~300 µA parked input draw measured on
  v2.5K; the expected parked floor is now ~40-55 µA at the 12 V input.  All
  logging while awake is unaffected - the deferred log queue is drained
  before each suspend, and anything logged during the wait is dropped by the
  suspended driver rather than blocking.

## 0.3.0 - 07/08/2026

### Carrier-board definitions
- One selectable board definition per l0destar PCB (`Kconfig.boards`, chosen
  via `CONFIG_APP_BOARD_*` in local.conf): full GPIO map, fitted-hardware
  flags and power-domain topology for v2.1, v2.1 mini, v2.5C/K/M, v2.6C/K/M
  and v3.0, extracted from the KiCad PCBs and verified against the board
  netlists. Bench (DK / Connect Kit + breadboard) remains the default and
  keeps the previous pin assignments, including the Connect Kit console
  re-park (now a `BOARD_NRF9151_CONNECTKIT`-conditional Kconfig default
  instead of makerdiary.conf, so it no longer overrides PCB pin maps)
- Per-board hardware presence handled in code: relay skipped when the pins
  aren't fitted, K-wire test skipped without the second bench transceiver,
  LEDs active-high on all PCBs (bench stays active-low), external ignition
  pull-up used on PCBs instead of the internal one (~3x lower sense current
  with ignition on), LED4/5 parked on v2.1 mini

### Power-domain sequencing (`src/hw_domain.c`)
- All signals terminating in a switched rail are parked (input + pulldown)
  before that rail drops and released only after it rises: CAN SPI pins
  (MCP2518FD abs max is VDD + 0.3 V - a high pin would backfeed the dead
  rail through the clamp diodes), CAN_INT/CAN_CS whose 10K pull-ups sit on
  the switched rail, K-line pins (TXS0104E A-port / TJA1027T with switched
  pull-ups), and v2.1 relay feedback (supplied from the AUX domain)
- Domains are reference-counted per board topology: v2.x single AUX domain,
  v2.5K/v2.6K AUX + K_EN (pins released only with both rails up), v3.0
  GPS_ENABLE and OBD_ENABLE switched separately - engine-off telemetry
  wakes now power only the GPS bias rail, and sleep wakes re-enable it
  (previously the aux rail stayed off after the first sleep, killing GPS)
- v3.0 TJA1027T put to sleep (SLP_N low) before its rail is cut

### CAN controller power handling (`src/hw_can.c`)
- MCP2518FD verified and configured at boot, then left in sleep mode
  (~10 uA); `IOCON.XSTBYEN` drives the transceiver standby pin from sleep
  state on v2.5C/v2.6C (TCAN334 STB otherwise floats - it has no other
  drive) and v3.0 (MAX33041). On v2.5/v2.6 the CAN rail shares the GPS AUX
  domain, so controller sleep + transceiver standby is the only power-off
  path during engine-off telemetry wakes; on v3.0 the OBD domain switches
  off entirely

## 0.2.1 - 13/06/2026

### Telemetry
- Gyro zero-rate bias auto-zero: while stopped (good GNSS fix, speed below
  `GYRO_REST_KMH`) the device averages a short burst of raw samples and
  EMA-tracks the sensor's temperature-dependent offset, subtracting it from
  every `gx/gy/gz` reading. Bench data showed gy ≈ −132 LSB (~−1.2 dps) at
  rest; logged rates are now honest. A per-burst rotation reject
  (`GYRO_AUTOZERO_REJECT_LSB`) prevents a stale/zero GNSS speed during motion
  from corrupting the offset.

## 0.2.0 - 12/06/2026

### Transport & security
- Replaced the ChaCha20-Poly1305 UDP envelope with DTLS 1.2 offloaded to the
  modem (server cert verification at sec_tag 1, DTLS CID + session caching,
  RAI hints to release the radio after each exchange)
- Server CA generation script (`certs/gen_certs.sh`); CA embedded via
  `src/ca_cert.h`

### GNSS & A-GNSS
- A-GNSS assistance from nRF Cloud REST (`src/agnss.c`), authenticated with a
  per-device JWT - cold TTFF drops from minutes to ~10 s
- Device onboarding to nRF Cloud without external sample firmware: `PROV=1`
  build (`prov.conf`, `APP_PROVISION_MODE`) turns the app into an AT-host
  bridge for `nrfcloud-utils`; credentials persist in modem NVM
- GNSS cold-start handling: extended timeout, periodic priority-mode windows,
  restart on cold-fix timeout

### Telemetry
- Gyroscope enabled (104 Hz ±250 dps) - `gx/gy/gz` (raw LSB) per record
- nRF9151 SiP die temperature - `mt` (°C) per record, via `AT%XTEMP`
- IMU die temperature - `it` (°C) per record
- Accelerometer fields `ax/ay/az` now in milli-g (FS-independent; previously
  raw LSB at ±2 g)
- Record batching support (`BATCH_SIZE`)
- Low-battery warning gated to ignition-off and demoted to normal priority -
  with smart/regenerative charging the rail swings 11.8–14.9 V by design while
  driving (load-shed at idle/under acceleration, boosted on overrun), so an
  instantaneous mid-drive dip is no longer mistaken for a failing battery

### Impact detection
- While awake: accel at ±8 g with a high-g interrupt
  (`APP_CRASH_THRESHOLD_MG`, default 4 g) and a 26 Hz accel+gyro FIFO ring
  (~9 s of history); on impact the ring is drained and the alert carries peak
  g (per-axis), peak rotation rate, disturbance duration and speed, with the
  waveform around the peak dumped to the serial log
- While asleep: FIFO keeps running accel-only at ±2 g; unconfirmed movement
  wakes are classified by true FIFO peak - `parked impact` alert above
  `APP_PARKED_IMPACT_MG` (default 0.8 g) instead of being silently ignored
- 100 ms settle after accel full-scale changes, fixing a spurious wake
  interrupt (and false impact) fired by the sensor's slope filter on every
  sleep entry

### Theft detection (while parked/asleep)
- Tow/jack: gravity vector polled against a sleep-entry reference every
  `APP_TOW_POLL_S` (30 s); sustained tilt past `APP_TOW_TILT_DEG` (6°) raises
  a `tow/jack` alert - catches slow, vibration-free flatbed lifts and jacking
  that never trip the motion wake
- Tamper: the IMU's 6D orientation engine is armed during sleep; a change of
  orientation zone vs. the armed face (unit flipped / pried off its mount)
  raises a `tamper` alert, checked on every wake (zone compare, not the
  transient event flag)

### Modem
- Rel-14 features + RAI requested before network attach; RAI URC logging
- eDRX/PSM disabled for continuous tracking duty cycle

### Configuration & hardware abstraction
- All pin assignments moved to Kconfig (`APP_PIN_*`) with production-PCB
  defaults - any signal remaps from `local.conf`; every pin has a defined
  assignment even when the hardware isn't fitted (relay pins parked)
- Bench debug overrides replace in-code stubs: `APP_DEBUG_IGNITION`,
  `APP_DEBUG_BATTERY_MV`, `APP_RELAY_CONNECTED`; live GPIO ignition sense and
  INA228 battery reading restored as the default paths
- Removed dead code: duplicate `transport 2.c`, orphaned `stubs.c`, unused
  `DK_PIN_WORKAROUNDS` and `NRF_CLOUD_KEY` Kconfig symbols

### Build & docs
- `flash.sh` (auto-picks the connected J-Link); `build.sh` overlay support
  for `local.conf` + `prov.conf`
- README rewritten: architecture, DTLS protocol, nRF Cloud provisioning
  run-book, impact detection, full Kconfig reference
- Corrected IMU part: ASM330LHHX (automotive 6-axis), not LSM6DSO

## 0.1.0 - 29/05/2026

- Initial working l0destar firmware for nRF9151

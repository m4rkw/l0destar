# Device protocol

Everything a device sends is a list of newline-separated ASCII lines, and
everything it gets back is one short comma-separated string. Both travel over
UDP, encrypted and authenticated with the device's own key. Firmware updates
are downloaded separately, over TLS.

The format is shaped by one constraint: on LTE-M every byte is radio time, and
radio time is the whole power budget. A field that rarely changes is not sent
on every record, and the server reconstructs it.

## Records

```
ts,lat,lon,spd,alt,hdg,hdop,sat,bat,ign,up,pon[,extras...]
```

| Field | Meaning |
|---|---|
| `ts` | modem clock in UTC, `dd/mm/yy,HH:MM:SS.uuuuuu+00` — **contains a comma** |
| `lat`, `lon` | decimal degrees |
| `spd` | km/h (the server stores mph) |
| `alt` | metres |
| `hdg` | degrees true |
| `hdop` | horizontal dilution of precision **× 10**, a whole number: `12` is an HDOP of 1.2. The server stores the HDOP itself |
| `sat` | satellites used |
| `bat` | vehicle battery, volts |
| `ign` | ignition, 1 on, 0 off |
| `up` | seconds since boot, the same figure as the `up=` extra. Stored in the `waketime` column, whose name is older than the field's current meaning |
| `pon` | the device's powered-on flag; the server derives its own `powered_on` from the ignition transition |

The timestamp is always UTC: the firmware converts the modem's clock, appends microseconds and writes the offset as `+00`.

### Extras

Anything after the twelve fixed fields is a comma-separated group of
`key=value` pairs joined by semicolons:

```
...,mcc=234;mnc=10;lac=1a2b;cid=00112233,ax=12;ay=-4;az=1010,vs=4.54
```

| Key | Column | Sticky? |
|---|---|---|
| `ri` | request config in the response | per-packet |
| `int`, `ma` | settings the device believes it has | per-packet |
| `fw` | running firmware version; also kept on the device row (`device.fw`), written when it changes | **carried forward** |
| `bd` | board the running build is for, for example `v4.0p1+kline`; stored as `board` | **carried forward** while `fw` is the same; from firmware without it, read from the image published at that version; also kept on the device row (`device.board`), which a build that names none leaves as it was |
| `hw` | the parts fitted, `<role>:<value>` joined by `/`, for example `pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4` (roles `pm`, `imu`, `fl`, `gn`, `io`, `mfw`; value characters `A-Za-z0-9._+-`; at most 128 characters in all, else dropped). Sent on the first record after boot and on settings sync. Kept only on the device row (`device.hw`), merged per role with what it holds (a role the record leaves out, such as `gn` on a wake without GNSS, keeps its last value; an explicit `none` replaces it, and `-`, sent for a part the board profile does not have, drops the role), never blanked by a record without it; a change from a known value is a device event (`Hardware changed: pm INA228 -> INA238`). The API returns it as `hw` and as `hardware` (`power_monitor`, `imu`, `flash`, `gnss`, `io_expander`, `modem_fw`) | device row |
| `fi` | sent beside `bd` (live records): `1` = the build takes no updates (`APP_FOTA_INHIBIT`, or built without FOTA), `0` = it does. Kept on `device.fota_inhibit`; a record with `bd` and no `fi` sets it back to NULL (firmware that does not say) | device row |
| `mcc`, `mnc`, `lac`, `cid` | serving cell | **carried forward** |
| `rat` | `CATM1` or `NBIOT` | **carried forward** |
| `cl` | position is cell-derived, not GNSS | per-packet |
| `ax`, `ay`, `az` | accelerometer, raw LSB | per-packet |
| `gx`, `gy`, `gz` | gyro, raw LSB at ±250 dps | per-packet |
| `mt`, `it` | MCU and IMU temperature, °C | per-packet |
| `up` | seconds since boot | per-packet |
| `vs` | SiP supply rail, volts | per-packet |
| `dr` | `1`: no fix of its own, so the position is the last fix run forward by ECU speed and gyro heading (firmware 0.4.75+) | per-packet |
| `dbg` | debug counters — only after a fault | per-packet |
| `rst` | reset cause — only after a reset: the reset-register flags (`pin`, `sw`, `bor`, `por`, `wdt`, `lockup`, ...) joined by `+`, then notes the firmware left: `fatal:<reason>@<pc>`, `stall:<addr>/...`, `fz:<pc>/<lr>[/i<irq>]`, `mc:<name>` (after a watchdog reset, lock-up or crash: the modem library call the unit was in, e.g. `mc:send`, `mc:at-cfun`, `mc:lte-normal`, `mc:hnd-reg`; absent when none was in progress), `isr:<bytes>`. Only the part before the first `:` of each is used as a flag, so unknown tokens are harmless; the column is VARCHAR(64) | per-packet |
| `orpm`, `ormin`, `ormax`, `oravg` | engine RPM, and its min/max/mean over the cycle | per-packet |
| `ospd` | ECU road speed, km/h | per-packet |
| `ocl`, `oit` | coolant and intake temperature, °C | per-packet |
| `old`, `oth` | engine load and throttle, % × 10 | per-packet |
| `omaf` | mass air flow, g/s × 100 | per-packet |
| `otim`, `ostft`, `oltft` | timing advance and fuel trims, × 10 | per-packet |
| `ofs`, `omil`, `odtc` | fuel system status bitmap, MIL lamp, stored code count | per-packet |
| `o<2hex>` | any other selected PID, `o0B=95`: the wire integer is `round(value * scale)` by the catalogue (`GET /api/1.0/obd/pids`, tracker/obd.py); stored in `log.obd_extra` as JSON `{"0B": 95.0}`, unknown PIDs dropped. A key is sent only when its PID is selected (`xop`) | per-packet |
| `tm` | old units only: 1 = built in the removed track mode. Still stored (`log.track_mode`), not used or shown | per-packet |
| `acc` | old units only: IMU burst of the removed track mode, `ax/ay/az/gx/gy/gz` per sample, samples joined by `:`, oldest first, 26 Hz. Still stored verbatim (`log.imu_burst`), not shown | per-packet |
| `rid` | the device's own id for this record, consecutive within a boot | per-packet |
| `age` | seconds between the device building the record and sending it — only on a record sent late | per-packet, not stored |
| `fl` | `1` on a record that was held in the unit's external flash before it was sent (the flash backlog); stored as `log.flash` | per-record |
| `fc` | erase cycles of the flash log's most used sector (rated 100,000), sent when the value changes and only once the log has been opened this boot; kept on the device row (`device.flash_cycles`, `flash_cycles_at`) | device row |
| `osp` | the car's supported-PID bitmaps from a scan, 8 uppercase hex digits per 32-PID word from PID `00` (`BE1FA813`), whole words only, at most 56 characters; stored on `device.obd_supported` / `obd_supported_at`, clears `device.obd_scan`, logs a device event; a late copy from the backlog is kept too | device row |
| `fe` | sectors of the flash log erased since the chip was new (2016 per lap, so `fc` = `fe` / 2016); moves on the first write, sent when it changes; kept on `device.flash_erases` | device row |
| `rsrp` | serving cell RSRP, dBm (−140…−44) | per-packet |
| `snr` | serving cell SNR, dB (−24…+24) | per-packet |
| `band` | LTE band in use | per-packet |
| `pd` | parked wakes that put their timed report off since the record before (intelligent power saving, `APP_SMART_POWER`), on the first record built after them; absent otherwise. The server accepts it but does not store it (`log` has no column; see `migrations/2026-11-28_log_deferred_wakes.sql`) | per-record |
| `wt` | `<rid>:<ms>[:<attach_ms>]` — how long the device was awake for the send of record `<rid>`, and how much of that was the LTE attach | retrospective |
| `bk` | `<state>:<age_s>[\|<state>:<age_s>...]` — each change of the GNSS receiver's backup supply (V_BCKP) on a board that switches it, oldest first: 1 supplied, 0 dropped, and how long before this record was built it changed. Boot is not a change and is not reported (the server holds the state and answers `gb=`); a cut-off during the night is told by the next record. The newest is kept on the device row (`gnss_backup`, dated record time minus age) unless the API set it later | retrospective |
| `ap` | `<int>:<ma>:<backup>` (an old unit adds `:<track>`, read and dropped) — the settings the unit is running, sent on the first record after a boot and whenever one changes (a setting the server sent shows as applied). Kept on the device row (`ap_*`) | live |
| `ak` | `<name>\|<name>...` — commands the unit has run since the last record that said so (`int`, `movealarm`, `track`, `movereset`, `locate`, `locatenow`, `tomtom`, `tomtomnow`, `gpsfix`, `netscan`, `selftest`, `status`, `gnssstat`, `backlog`, `sleep`, `logdump`, `gnssbk`, `fota`, `config`). Kept as `ack_cmd` / `ack_at`; a restart with `rst=sw` and an unchanged `fw=` is filed as `reboot` | live |
| `mv` | `<gap>:<v0>:<steps>:<end>` — the motion through the gap between the previous record's fix and this one's (0.4.68): ECU speed and gyro heading change for each second of it | per-packet, stored as sent |

"Carried forward" means the device sends the field only when it changes or on
the first record after a wake, and the server copies the previous row's value
onto every row that omits it. A firmware version costs about ten bytes per
boot instead of ten bytes per record, and every row is still attributable to a
build.

### Delta records

The drive stream sends up to four records in a datagram, and most of a record
repeats the one before it. A record after the first of its datagram may
therefore be sent as a delta, against the record before it in the same datagram
(never against another datagram, so a lost, repeated or late one decodes as it
would have in order):

- `d=1` is among its extras;
- a fixed field from `spd` on that equals the previous record's is empty:
  `spd`, `alt`, `hdg`, `hdop`, `sat`, `bat` and `up` are the ones the unit
  blanks, but any field from the fourth on may be (the timestamp and position
  are always sent, and so are `ign` and `pon`);
- an extra of the sticky set that equals the previous record's is not sent:
  `it`, `mt`, `vs`, `up`, the signal reading (`rsrp`, `snr`, `band`,
  `pathloss`, `rsrq`, `ce`, `txrep`) and the OBD keys (`orpm`, `ormin`, `ormax`,
  `oravg`, `ospd`, `ocl`, `oit`, `old`, `oth`, `omaf`, `otim`, `ostft`, `oltft`,
  `ofs`, `omil`, `odtc` and `o<2 upper-case hex>`);
- everything else (`ax`..`gz`, `rid`, `age`, `fl`, the cell group, and the
  compound extras such as `dbg=` and `tb=`) is sent as usual.

The server makes each delta whole (`tracker/deltarec.py`) before anything else
reads the datagram, so a row is stored exactly as if the whole record had been
sent. The first record of a datagram is always whole. A record the unit cannot
express as a delta is sent whole: one that lacks a sticky extra the previous
record had, since leaving it out would read as "unchanged". A delta with no
whole record before it in its datagram is refused and logged like any malformed
record. This is not the carrying forward above: there the server fills in a
value the unit did not send; here the unit took the reading, it came out the
same, and the row gets the value it would have been sent with.

`rid` is the device's own id for a record, stored in `rec_id`. It is
consecutive within a boot, so a gap in it is a record that never arrived, and
it is seeded at random at each boot, so no two boots reuse the same ids and a
reference to one can never be resolved against the wrong record.

It is also how a copy is recognised. A send the modem accepts is not a send
the server got — a modem that loses its registration discards what it had
queued — so the device holds each datagram's records until the reply to that
datagram comes back, and sends them again if it has not within
`APP_ACK_TIMEOUT_S`. A datagram that arrived but whose reply was lost
therefore arrives twice. A record whose `rid` and fix time are both already
stored for the device is a copy: it is answered like any other, and not
stored again. Records without a `rid` (firmware before 0.4.62) are never
treated as copies.

`age` is on a record sent long after it was built: one held in the backlog
through an outage, or sent again after its datagram went unanswered. Such a
record is filed at the time it was built (`timestamp` is arrival time less
`age`) rather than on arrival, so the track and the journey put it in its
place. When something built later is already stored it is *history*: it
fills in the track, and journey distances are summed in time order so it
adds no detour, but it does nothing a live record would — no ignition-on
alert, no journey opened or closed, no settings change. A late
record that is still the newest, such as an ignition-off recorded during an
outage and sent when the network came back, is the latest state and acts
like one, at the time it happened.

"Retrospective" is `wt` alone: it describes the record it names, not the one
it rides on, and the server writes it back to that row's `wake_ms` column. It
is what an engine-off wake cost — from the timer firing to the device back
asleep with the modem off, covering the modem bring-up, the registration, the
fix, the send, and on a wake that never registered the whole search window
before it gave up. A wake cannot measure itself: the device is still awake
when it builds the record, and on a bad wake most of the time is spent after
that record exists, waiting for a registration that never comes. So the figure
is finished once the wake is over and travels on a later record.

It names the record rather than meaning "the one before" because arrival order
does not say which that is. A wake whose own send failed leaves its record in
the device's backlog, and the backlog is flushed *behind* the live record that
describes it — so in exactly the case the figure is most worth having, the row
before is the wrong row. When the named record has not arrived yet the figure
is held on the `device` row (`wake_pending_rec_id`, `wake_pending_ms`) and
applied as the record lands; at most one is outstanding per device, since the
device clears its own pending figure as it emits it.

`attach_ms` is the part of `wake_ms` that went on registering. It is the part
that matters: on the car, the send is uniformly 0.5–0.7 s from the device
building a record to the server storing it, while the wakes themselves ran
3.9 s to 44.6 s on one cell with no GPS involved — so a slow wake is a slow
attach, and nothing else. It is timed on the device from CFUN=1 to the
registration event rather than from the 1 Hz registration poll, which sleeps a
second before its first look and rounds every attach up to a whole second. 0
means the modem was already registered and the wake paid no attach.

`rsrp`, `snr` and `band` come from one `AT%XMONITOR`, taken once per wake just
after the attach they exist to explain — not per record, which would cost an
AT round trip each time for a figure nothing would read. `AT%XMONITOR` itself
is free on the radio: it reads measurements the modem already maintains for
cell reselection, with no over-the-air transaction.

They ride the cell group, but only while the reading is the record's own. That
group goes out for other reasons too — a cell change, a record built from a
stored position — and on those there is no fresh reading, so a device drops
the figure rather than send one measured earlier. Unlike the cell identity
they are never carried forward by the server either: signal moves
continuously, so a copied value would read as a measurement that was never
taken, and NULL honestly means "not measured on this record".

They are there to attribute a slow attach: LTE-M raises its repetition count
as coverage worsens, so the same procedure on the same cell takes several
times longer at a lower RSRP.

`wake_ms` is NULL where nothing was reported for a row — every ignition-on
record, the first after a boot, a wake that built no record to attribute it
to, and any row whose figure was lost. Note that the eleventh fixed field is
stored in a column called `waketime` for historical reasons; that one is
seconds of uptime and unrelated.

`mv` fills the gaps GNSS leaves. The receiver gets nothing while LTE holds the
radio, which every send does — about 2.5 s after the reply on most cells, 10 s
on cells that ignore release assistance, 25 s or more through a rejected
tracking-area update — so a track is runs of one-second fixes with gaps
between them. The device measures the motion it cannot see: the ECU's road
speed, polled about once a second, and the gyro's heading change, integrated
from the IMU's 26 Hz FIFO after projecting it onto gravity so the mounting does
not matter. It goes on the first record after a gap of 2.5–120 s on the move,
whose predecessor (`rid` one less) is the fix the gap starts from:

| Part | Meaning |
|---|---|
| `gap` | tenths of a second between the two fixes, by the device's clock |
| `v0` | km/h at the first fix; empty when the device has no ECU speed, and the steps then carry headings alone |
| `steps` | one entry per whole second after the first fix and before the second: a speed change then a heading change, or the heading change alone |
| `end` | the heading change from the last whole second to the second fix |

Each change is one character of the base64url alphabet (`A–Z a–z 0–9 - _`),
the value plus 32: `g` is 0, `_` is +31. `A` (−32) in a speed slot means not
measured. Speeds are whole km/h and headings whole degrees, clockwise; each
step is the change in the rounded running value, so rounding does not add up,
and a change beyond ±31 in one second carries into the next. Two bytes a
second: a 12 s gap is 33 bytes. The device leaves it off a batch that would
not fit a datagram, and off a record that would not fit a backlog slot,
rather than lose either.

The server stores it as sent, in `motion`, and fits the path when a journey is
drawn (`tracker/deadreckon.py`): the shape is integrated from the first fix,
the gyro's drift taken out against the two fixes' headings, then turned and
stretched about the first fix to end on the second. A fill whose turn or
stretch is implausible — the motion disagreeing with the fixes — is dropped,
and the replay draws the straight line it always did. Filled points carry
`dr: 1` and are drawn dashed.

When the gyro and the fixes' headings disagree by more than 45°, the headings
are usually what is wrong: a receiver's heading lags a tight turn at low speed
(40° behind the car after one on 2026-10-04). With both fixes good (HDOP 3 or
better) the headings are set aside and the positions fit the path alone, as
long as it still leaves along one fix's heading or arrives along the other's.
With either fix poor the fix itself may be wrong, and the gap is left
unfilled. The rows the fit reads need `hdop` as the HDOP itself; a server that
stores tenths divides in its query.

`dbg` is compound — its own body uses semicolons — so it is parsed whole rather
than split like the others, and a trailing `;rst=` is separated off.

IMU readings are stored as raw LSB, unscaled. A change of full-scale range in
firmware would otherwise silently reinterpret every historical row.

The `o*` keys are OBD-II values read over the K wire, present only on vehicles
with a K interface and only for the PIDs that ECU supports. The device sends
integers with the scale factors above so a packet never carries a decimal
point; the server unscales them, converts the ECU's km/h to mph, and stores a
`combined_speed` column that is the ECU's road speed when reported and the
GNSS speed otherwise. That is what the interface shows: the vehicle's own
figure does not wander with a poor fix and reads a clean zero when stationary.

### Fault codes

A line beginning `D,` is the vehicle's complete set of stored diagnostic
trouble codes:

```
D,P0133,P0420
```

Because it is always the complete set, the server reconciles it against the
`dtc` table as a set difference: a code not already active is newly raised, and
an active code missing from the report has cleared. `D,` alone means "no
stored codes" and clears everything. Rows are never deleted, so the table is a
history of when each fault appeared and disappeared. One notification goes out
per report, not per code.

### Network scan

The `netscan` command makes the unit sweep every band and report each cell it
hears, other operators' included, as one line of its own:

```
F,scan,3,234-30:24501:3167234:1617:-110:-120|234-10:4096:135829634:6400:-102:-170
```

Per cell: `mcc-mnc:tac:cell:earfcn:rsrp (dBm):rsrq (dB x 10)`, strongest first,
at most 16. The server keeps the newest list on the device row (`net_scan`,
`net_scan_at`) and `GET /api/1.0/devices` returns it as `net_scan`
(`{at, cells: [{plmn, tac, cell, earfcn, rsrp, rsrq}]}`, `null` before the
first). A sweep takes tens of seconds to minutes and can drop the connection.

### Report commands

`selftest`, `status`, `gnssstat`, `backlog` (`backlog=flush` also sends what
is stored) and `logdump` each make the unit answer with one line:

```
F,rep,<name>,<text>
```

The text is `key=value` pairs, spaces between. The server keeps the newest per
device and name in `device_report`, and `GET /api/1.0/devices` returns them as
`reports` (`{name: {text, at}}`). `selftest` is deliberately light: it reads
the battery, accelerometer, modem, GNSS receiver (no fix awaited), GNSS rail
and, where fitted, the backlog flash and the v5.0p2 GPIO expander
(`expander=`), and raises an alert for anything that fails. `logdump` sends the captured WARN/ERR lines at once as `L,` lines.

`sleep=<s>` (10-86400) sets the next timed wait once, then the normal
interval resumes.

### Captured log lines

A datagram may carry, after the record, lines beginning `L,`:

```
L,<uptime_ms>,<E|W>,<module>: <text>
```

Each is a warning or error the firmware logged since its last successful send,
held in RAM until a datagram carrying it gets through. They are not stored;
each is appended to `device.log` on receipt, stamped with the wall-clock time
the device logged it, worked out from the `up=` field of the record it arrived
with. A line that arrives with no record to anchor it is stamped with the
receipt time, marked `(rx)`.

### Alerts

A line beginning `A,` is an alert rather than a position:

```
A,<priority>,<message>[,aid=<n>]
```

Priority follows Pushover's scale: `-1` quiet, `0` normal, `2` requires
acknowledgement. A message prefixed `google: ` or `tomtom: ` carries
`lat,lon` and is turned into a tappable navigation link.

The firmware holds an alert until the reply to the datagram that carried it
comes back, the same as a record, and sends it again if it does not. So an
alert whose reply was lost arrives twice. `aid=` is the alert's id,
consecutive within a boot from a random start, and a second copy with the same
id and message is dropped instead of being notified again. The server
remembers ids for a week, in memory, so a copy that arrives across a server
restart is notified twice. Firmware that sends no `aid=` does not resend
either, and every alert it sends is relayed.

Two rules are applied server-side. A device marked `garage` has priority-2
alerts downgraded, because a vehicle that is expected to be moved should not
demand acknowledgement every time it is. And a low-battery alert is suppressed
while the ignition is on: the device tests an instantaneous voltage with no
engine gate, and smart or regenerative charging swings the bus from roughly
11.8 V to 14.9 V by design, so a low reading mid-drive is a false alarm. A
genuine resting low reading still relays.

## Installation mode

For changing a unit's carrier board. Two board ids are kept for a device:
`device.board`, what the unit reports (`bd=`), and `device.board_config`, the
board configured for it. Ids are `<board>[+can][+kline][+aio]`, such as
`v5.0p2+can+kline`.

While `device.install_mode` is set, replies carry `im=<seq>:<board_config>`.
`seq` (`device.install_seq`) numbers the request: a new one each time the mode
is turned on or the configured board changes while it is on. The unit takes a
number up once. A unit in the mode acts on nothing in a reply but `im=`.

**On the unit.** Taking a request up, it stores it, switches off everything on
the board and the modem, says `wait` and sleeps for one hour with no wake
source: no ignition, no accelerometer, no timed report.

- If the hour runs out, it leaves the mode, restarts into normal operation and
  says `expired`. A watchdog, software, pin or debugger reset during the hour
  starts the hour again.
- A power-on reset while the mode is set is taken to be the carrier swap (a
  brown-out reads the same). From then on, across any reset, it touches no board
  GPIO, brings up only the modem and stays attached. Every minute it sends
  `check`; when the answer names a version it can install, it fetches the
  manifest with `&board=` (see Firmware updates), downloads, and restarts into
  the new image. After a failed download it fetches neither the manifest nor
  the image for that version again for 1, 2, 4, 8, 16, then every 30 minutes
  (the SIM's data allowance), while `check` stays every minute; another version
  in the answer, or another request, ends the backoff, and so does a reset. It
  does not expire. The first `check` that cannot install
  raises one alert (an `A,` line) for that request; later ones only repeat the
  status when it changes.
- An answer of `im=0` to any of its lines cancels: it says `cancelled` and
  restarts into normal operation on the image it has.

A unit asleep for the hour hears nothing: a cancellation or another board
reaches it only at a `check`. A new board is therefore picked up by the first
`check` after the power cycle.

The unit reports, each line a datagram of its own:

```
F,im,<seq>,<status>[,<version>]
```

| `status` | Meaning | Unit then |
|---|---|---|
| `wait` | entered the mode | sleeps for the hour |
| `check` | after the power cycle, once a minute: does the mode stand, and is there an image (not stored as a status) | looks |
| `update` | downloading `<version>` | downloads, sends `F,fota,staged,...`, restarts |
| `done` | already runs the configured board and nothing newer is published | restarts into normal operation |
| `noimage` | nothing published for the configured board | looks again in a minute |
| `blocked` | the published version failed to boot here, or is withheld | looks again in a minute |
| `failed` | the manifest or the download failed (a reverted image is `F,fota,failed`) | looks again in a minute; backs off a failed download (above) |
| `inhibit` | the build takes no updates | looks again in a minute |
| `error` | the unit could not store the mode; not entered | carries on as before |
| `expired` | the hour ran out; sent from normal operation | tracker |
| `cancelled` | heard `im=0` | restarts into normal operation |

`expired` is repeated, at most once a minute, whenever a reply still carries
that `seq`.

A line with another `seq` than the current one changes nothing. With the current
one:

- `expired` while the mode is on turns it off (`install_status` `expired`).
- `expired` or `cancelled` ends `cancelling` (`install_status` `cancelled`).
- `error` sets the status; the mode stays on and the unit stays a tracker.
- Any other, while the mode is on, sets `device.install_ack_at` and, other than
  `check`, `install_status` and `install_status_at`. A `noimage` for a board
  whose published version is withheld from the device is stored as `blocked`.
- Any other, arriving after a cancellation, sets `install_ack_at` and
  `cancelling`.

A device event is recorded when the status changes, so repeated looks that find
the same add nothing.

`install_ack_at` set means the unit is **in** the mode. The reply to a datagram
with an `F,im` line, and to any datagram from a unit in the mode, is only
`1,<interval>,<movement_alarm>,im=<seq>:<board>[:<version>]` or `...,im=0`.
`<version>` is the one published for the configured board, present only when it
can be installed (manifest `board=` equal to it, a `version=`, a `file=` that is
there, not withheld from the device). Queued commands are kept (they still
expire).

The mode ends on the server when a live record carries `bd=` equal to
`board_config`, and the unit either reported another board until then or had
said `update` or `done`: `install_mode` 0, `install_status` `done`, a device
event. Any other live record with `bd=` from a unit that was in the mode clears
`install_ack_at` (`cancelling` becomes `cancelled`): it is running as a tracker,
so it gets commands and settings again. If the mode is still on, it stays on
until `expired` arrives.

### API

`GET /api/1.0/config` and each device in `/api/1.0/devices`:

| Field | |
|---|---|
| `board` | the board the unit last reported, read only (null if never) |
| `board_config` | the configured board (null if never set) |
| `install_mode` | boolean |
| `install_status` | null (never used), `pending` (on, nothing heard for this request), `wait`, `update`, `noimage`, `blocked`, `failed`, `inhibit`, `error`, `done`, `expired`, `cancelling` (cancelled, the unit has not heard), `cancelled` |
| `install_status_at` | `YYYY-MM-DD HH:MM:SS`, server local, or null |
| `fota_inhibit` | true, false, or null (the unit has not said: old firmware) |
| `install_image` | read only: the version published to this device for `board_config`, as its manifest would serve it, whether or not the mode is on; null with no `board_config`, nothing usable published for that board, or that version withheld from the device |

`POST /api/1.0/config` accepts `board_config` (string, or null to clear) and
`install_mode` (boolean); the same as the commands `board_config=<id>|default`
and `install_mode=0|1` in `POST /api/1.0/command`, applied at once.

- A `board_config` that differs from the one in force (`board_config`, else
  `board`) turns installation mode on, unless it is the reported `board` or
  `fota_inhibit` is true. Sending `install_mode: false` in the same request is
  then refused; cancel separately.
- `install_mode: true` while the mode is off needs `board_config` (not null) in
  the same request, whatever is stored: it names the board the unit will be on
  after the power cycle, and any valid id will do, the reported one included
  (power cycled, same board). Without it the request is refused and nothing in
  it is saved. The reported board is never assumed. It is accepted for an
  inhibited unit.
- `install_mode: false` cancels: `install_status` `cancelled`, or `cancelling`
  if the unit is in the mode.
- Clearing `board_config` while the mode stays on is refused; send
  `install_mode: false` with it to cancel and clear.
- `board_config` can be changed to another board at any time.

A request that turns the mode on, or changes its board, for a board other than
`board` with nothing installable published is accepted, and the answer carries
`warning`: `nothing to install for <board> yet: <why>`.

For an app: show `warning`; `wait` means the carrier can be changed now (remove
all power within the hour); `cancelling` waits up to the rest of the hour.

Firmware that predates the mode ignores `im=` and stays `pending`.

## Response

```
1,<interval>,<movement_alarm>[,im=<seq>:<board>[:<version>]|0][,<commands>][,backup=<seconds>][,fota=<version>][,gb=<0|1>][,gw=<from>-<to>|off][,le=<0|1>][,tu=<code>:<value>[;<code>:<value>...]|-][,gx=<from>-<to>|off|def][,os=<0|1>]
```

`im=` (installation mode, above) comes straight after the movement alarm and is
sent only while the mode is on, and as `im=0` in the reply to an `F,im` line.
It is not one of the settings tokens, so it is in short replies too.

A reply is whole or short. The short one is the first three fields and any
commands queued for the unit, `1,<interval>,<movement_alarm>[,<commands>]`; the
whole one adds everything after them, from `backup=` to `os=`. The unit acts only
on the tokens a reply carries, so a short reply changes nothing it already has.
The whole reply goes out when it is news (`tracker/reply_policy.py`): to the
first datagram of a device since the server started, to a datagram carrying
`fw=` (the unit has just booted), when the tokens differ from those of the last
whole reply (a setting changed, a version was published), and as a safety net
once a minute, since UDP can lose a reply that carried a change. Where this
document says a token rides "every reply", it means every whole one.

Every datagram is answered, and the reply is the receipt: it is bound to the
request's nonce (see Transport), so the firmware knows exactly which datagram
it answers, and only then lets go of the records that datagram carried. The
firmware reads every reply — not only those it waits for — and applies the
settings and commands in each. It applies the settings only when a reply
carries both the interval and movement_alarm.

`backup=` is the reporting interval for a tracker running on the inline battery
backup module (`device`.`backup_int`; 0 means the interval above applies then
too). It is sent on every reply, so a device that rebooted or
missed a reply converges on it. The firmware applies it as it reads the reply
and takes it out of the commands, and uses it only while the module is carrying
the tracker; firmware from before 0.4.79 passes over it. Unlike the interval it
is never reported back, since nothing on the device changes it.

`gb=` is the GNSS receiver's backup supply (`device`.`gnss_backup`), sent once
known, on every reply. The unit follows it. The first after a boot is applied
silently; a later change alerts, is acked (`ak=gnssbk`) and, turned on, makes
the next wake search for a fresh fix. Off is held until the ignition comes on.
The API sets it (`gnssbk=<0|1>` in POST /api/1.0/command, not queued).

The interval in the reply is `device`.`int`, unless the device has a reporting
schedule (`device`.`interval_schedule`, JSON rules in server local time): then
it is the interval the schedule gives for the time the reply is built, cut
short when needed so the unit wakes at the start of a period with a shorter
one. Nothing on the wire changes; the unit simply sleeps for what it is told.
While a schedule is set the server does not copy the unit's reported `int=`
into `device`.`int`.

`gw=` is the GNSS backup off window (`device`.`gnss_off_window`,
`gnss_off_hour_from`, `gnss_off_hour_to`), sent on every reply straight after
`gb=`: `gw=<from>-<to>` in whole UTC hours, converted from the server's local
hours with the offset in force when the reply is built (local 00-07 in BST is
`gw=23-6`), the span possibly wrapping midnight; or `gw=off` when it is
disabled (switch off, or both hours equal).

`gx=` is what the GNSS backup supply does while the unit runs on the backup
module (`device`.`gnss_bk_window`, `gnss_bk_hour_from`, `gnss_bk_hour_to`), the
token of every reply after `tu=`: `gx=off` (the default) keeps the supply on, `gx=<from>-<to>`
drops it in its own window (whole UTC hours, converted like `gw=`, possibly
wrapping midnight) and ignores the regular window and the fixed daily cut-off,
`gx=def` follows the regular `gw=` window and cut-off exactly as on normal power.
On regular power it changes nothing. A unit that does not know it ignores it.

`le=` is whether the unit's status LEDs may light (`device`.`leds`), sent on
every reply straight after `gw=`: `le=1` (the default) lets them light, `le=0`
keeps them all dark. The API sets it (`leds=<0|1>` in POST /api/1.0/command,
not queued; `le` in /api/1.0/config).

While `device.disable_unit` is set, the reply is only `1,<interval>,<movement_alarm>,du=1`
(queued commands stay queued; installation mode takes precedence). The unit
sends the line `F,off`, waits for the answer (4 tries at most), switches
everything off and enters System OFF until it is reset. `F,off` clears the
column, so it runs normally after the reset. Firmware that does not know `du=`
ignores it. Set with `disable_unit=1` in POST /api/1.0/command (not queued) or
`du` in /api/1.0/config.

Two alerts are raised by the server when it stores a live record (never for
backlog behind a newer one), and are not part of the reply. A *dropout*: ignition
on in this record and the one before, and their `gsm_timestamp`s are
`device.alert_dropout_s` (default 30, 0 = off, else 5-3600) or more apart; at
most one Pushover alert per device per 10 minutes, but every one is a device event.
A *watchdog reset*: `rst=` names `wdt` or `lockup` (not plain `sw` or `pin`);
it carries the gap when the previous record was in the same drive, and such a
record raises no dropout alert. `device.alert_reset` (default 1) switches it;
`alert_dropout_priority` and `alert_reset_priority` (-2..2, default 0) are the
Pushover priorities. API names are the column names: `alert_dropout_s`,
`alert_dropout_priority`, `alert_reset`, `alert_reset_priority` in /api/1.0/config
and /api/1.0/devices, and as commands (not queued; `default` restores).

`os=` (always last) says whether a supported-PID scan is wanted: 1 while `device.obd_scan` is set. It is set by the app (`obd_scan`) and by the server on the first record with OBD values from a device with no scan on file, and cleared by the scan's `osp=`. The unit scans once per request, with the engine running (RPM > 0), and holds it only in RAM.

`tu=` carries the runtime tunables, the per-device overrides of values the
unit is built with, after `le=` on every reply: the non-NULL columns as
`<code>:<value>` pairs joined by `;`, in this order: `xtt` tow_tilt_deg,
`xpi` parked_impact_mg, `xii` impact_immediate_mg, `xap` accel_alert_priority,
`xab` accel_alert_backoff_s, `xoa` obd_alerts, `xop` obd_pids, `xis` ignition_on_sleep_s,
`xbw` battery_warning_mv, `xbp` battery_poweroff_mv, `xds` drive_stream, `xdi`
drive_stream_interval_s, `xim` drive_stream_accel_ms (0-5000, 0 = every record),
`xia` drive_stream_accel (0/1), `xic` drive_stream_impact (0/1, impact capture
while `xia` is 0), `xdd` databuf_drain_s, `xns`
network_search_s, `xrp` resp_poll_s, `xlw` led_accel_wake, `xwr` weak_hold_rsrp_dbm (-140..-100 dBm, 0 = off),
`xws` weak_hold_snr_db (-20..5), `xwm` weak_hold_max_s (5-600), `xsp`
smart_power (0/1, intelligent power saving), `xsr` smart_power_rsrp_dbm
(-140..-90, weak at or below, dBm; firmware default -116), `xsb`
smart_power_battery_mv (11000..13000, battery low at or below, mV; default
12400), `xsd` smart_power_battery_drop_mv (0..1000 mV, report once the battery
has dropped this far since the last report; 0 = off; default 40), `xsm`
smart_power_max_defer_s (0..86400, longest between parked reports, s; default
86400), `xlh` log_hold_rsrp_dbm (-140..-90: at or below this
RSRP captured warnings wait for a better signal and `L,` records carry only
errors; 0 = off, as is -89..-1), `xe1` extio1 and `xe2` extio2 (0/1: the
v5.0p2 board's low-side outputs EXTIO1 and EXTIO2, on while 1; a unit without
them ignores both, and one with them turns an unlisted output off); or `tu=-` when
every column is NULL. A NULL column is no override: the unit keeps its built
value, so the unit makes its overrides exactly the listed pairs and anything
not listed goes back to the built value. Values are integers except `xoa`, a
rule list whose commas are sent as `|` (the reply is comma-joined; the unit
turns them back), and `xop`, the selected OBD PIDs as concatenated 2-digit
hex (`xop:0C050B`, up to 12, no separators; unset = the unit's `APP_OBD_PIDS`). No value contains `;`, `,` or `|` otherwise. The server
holds each to its range (see docs/reference/device-settings.md) and the unit
clamps again. A reply without `tu=` (an older server) leaves the unit's
overrides as they are. The API sets them by column name in
POST /api/1.0/command (not queued, `<name>=default` clears) and by code in
/api/1.0/config (`null` clears). Example:
`1,3600,1,backup=0,gw=off,le=1,tu=xtt:8;xoa:coolant>=95|rpm>6500;xbw:11900`.

`tb=` is a record field (not a reply token), sent by the unit in the record
that carries `fw=` and `bd=`, once per boot until a reply lands: the values
the unit was BUILT with (the compiled-in defaults, not the current overrides),
in the `tu=` grammar - `<code>:<value>` pairs joined by `;` for each code it
knows, `xoa` commas sent as `|`, an empty `xoa` as `xoa:`. Because the pairs
contain `;` the server takes the field whole. It stores the text, normalised to
the pairs that parsed (unknown codes and non-integer values dropped), in
`device`.`tunables_built` (VARCHAR(400)); a field with nothing readable leaves
the row alone. GET /api/1.0/config and each GET /api/1.0/devices row then
carry two objects keyed by code: `tunables_built` (the reported values, null
where unknown) and `tunables` (the value in use: the override column if not
NULL, else the built value, else null). Example:
`tb=xtt:8;xpi:900;xoa:coolant>=95|rpm>6500;xds:0`.

`hw=` is a record field, sent by the unit beside `fw=`/`bd=` (first record after
each boot, settings-sync records) and again on any later record where it has
changed, and in a second alert (`hw=...`) after the `config` reply. It lists the
chips the board carries as `role:value` tokens joined by `/`, in the order
`pm` (battery monitor: `INA228`/`INA238`), `imu` (WHO_AM_I part: `ASM330LHHX`,
or `IMU<hex>`), `fl` (external flash JEDEC ID, six hex digits, v4.0p2/v5.0p2),
`gn` (GNSS: the receiver's `MOD=` name, e.g. `MAX-M10S`, or `int` for the
nRF9151's own), `io` (expander: `TCA6408A`, v5.0p2) and `mfw` (modem firmware
version). Values are `[A-Za-z0-9._+-]` only and the whole string is at most 120
characters; neither `/` nor `:` needs special handling, the field is split
like any other (on `,`, then `;`). A part the board does not have has no token;
one it has that did not answer is `none`; one whose answer was not in yet when
the record was written (the receiver's version reply, the flash behind a CAN
rail that was down at boot, `mfw`) is left out, so a record's string may lack
tokens that a later one has: take the latest. Example:
`hw=pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4`.

Commands are deleted as they are handed over, so delivery is at-most-once. A
command lost to a dropped reply is re-queued by whoever issued it, which is
safer than replaying a `reboot` after the operator has changed their mind.

## Transport

### UDP + ChaCha20-Poly1305 — port 65480

```
request:   [1] imei_len  [imei_len] IMEI ASCII  [12] nonce  [N] ciphertext  [16] tag
response:  [12] nonce  [N] ciphertext  [16] tag
```

AAD is the IMEI on both directions; the response additionally binds the
request's nonce, so a response captured from one exchange cannot be replayed
into another. The key is a 32-byte per-device PSK, stored as hex in
`device`.`psk`.

Replay protection keeps every nonce a device uses for 30 days in the `device_nonce`
table, so a replayed datagram is refused even after a server restart.

Every failure mode — malformed, unknown IMEI, missing key, bad tag, replay —
looks identical from outside, so responses cannot be used to enumerate which
IMEIs are enrolled.

The IMEI travels in the clear, because the server needs it to pick a key. An
observer on path learns which device is reporting, though not where it is.
That is the price of not paying for a handshake.

## Firmware updates

Every telemetry response carries `fota=<version>` while a build is published
for that unit and not withheld from it, newer or not. The device compares it
against its own running version locally and fetches nothing unless there is something newer — the
steady state costs no extra requests from the field.

Each unit gets its own image. Carrier board revision and fitted interfaces
(CAN vs K-line) differ between units, and an image for the wrong one installs
cleanly — MCUboot verifies the signature, not the hardware — and then
misbehaves in the field. So the publisher writes:

```
fw/l0destar-<version>-<imei>.bin
fw/manifest-<imei>.txt          version=<version>
                                file=<filename>
                                board=<board>
```

A device with no manifest is told about no update and gets a 404 on the
manifest, so it simply never updates. Failing to update is the safe direction.

### Downloads over TLS — port 65481

The device downloads manifests and images from the server's TLS listener on
port 65481. The modem terminates TLS itself, and trusts the server only if its
certificate was issued by the CA compiled into the firmware. The listener
serves firmware and AssistNow orbit data (below) and nothing else: a connection
that does not open with `GET` or `HEAD` is closed without a reply.

The server implements only what the nRF91 FOTA stack issues: `GET` and `HEAD`
under `/fw/`, HTTP/1.1 keep-alive, and `Range`. The modem decodes about 2 KB
per TLS record, so an image arrives as a long run of sequential 2048-byte
ranged GETs on one connection, each expecting `206` with `Content-Range`.

A unit in installation mode adds `&board=<id>` (with `+` as `%2B`) to the
manifest request: the image for the board configured for it. It is given the
manifest only while `install_mode` is set, `<id>` is `board_config` and the
manifest's `board=` is the same; otherwise 404 (a version withheld from the
unit is still answered `status=blocked`). The unit checks `board=` itself too: a
manifest that names no board, or another, is no image. For another board than
the one running any version is installed; for the same board only a newer one.

Three endpoints:

| Path | Purpose |
|---|---|
| `/fw/manifest.txt?imei=<imei>&v=<running>` | redirected to that unit's manifest |
| `/fw/<filename>` | the image, with `Range` support |
| `/fw/published.txt` | every version ever published, oldest first |

`published.txt` exists so the publisher can pick the next patch number without
shell access on the server — the fleet's own state is the counter. Image
filenames count as well as manifests: a manifest is overwritten on each
publish, an image file never is, so the filenames are the durable record of
what has actually gone out.

The handshake timeout is deliberately much longer than the read timeout. A
device on LTE-M in weak signal has to get the certificate chain across before
it can reply, and setting this too low shows up as repeated handshake timeouts
on firmware downloads that never reach the HTTP layer at all.

The download read timeout is much longer than the one for the first request,
because the device goes quiet between ranges for as long as the radio makes it. A single
RRC re-establishment in weak signal outlasts a short timeout, and the
downloader has no resume — so one timed-out read costs the whole transfer and
the next attempt restarts at byte zero.

## AssistNow orbit assistance

A device with an external u-blox GNSS receiver (the v4.0 board) that finds the
receiver holding fewer than five ephemerides after power-up asks the TLS
listener for orbits. Two more GETs, under `/assist/`, on the same connection
rules as the firmware's (HTTP/1.1, keep-alive). The server does the talking to
u-blox; see `tracker/assistnow.py` for why.

| Path | Purpose |
|---|---|
| `/assist/data.bin?imei=<imei>&gnss=<list>&max=<bytes>` | UBX-MGA messages, ready to be sent to the receiver |
| `/assist/register?imei=<imei>&uid=<hex>&ver=<hex>` | register the device's receiver |

`data.bin` answers `200` with `application/octet-stream`: a UBX-MGA-INI-POS_LLH
message for the device's last GNSS fix when it is under a week old (its
accuracy widens with age: 5 km under an hour, 50 km under a day, 200 km under
a week), then, for each constellation of `gnss` (comma separated, from `gps`,
`gal`, `bds`, `glo`, `qzss`; default as configured) in the order named, the
almanac messages followed by one UBX-MGA-ANO message per satellite, the one
stamped nearest today and not more than three days from it. Constellations are
whole or absent: the first that would take the total past `max` (default 8192,
at least 1024) ends it. The firmware passes it on as it is, after a
UBX-MGA-INI-TIME_UTC of its own from the modem's clock. `204` with no body:
registered, but nothing usable yet (a download is under way). `404`: unknown
IMEI or a receiver the server has not met, which is the device's cue to
register. `501`: AssistNow is not configured here.

**Write the reply in small TLS records.** The nRF91 modem decodes a TLS record
of about 2 KB at most (`NRF_SOCKET_TLS_MAX_MESSAGE_SIZE`) and fails the read of
a larger one with `EMSGSIZE` (`-122`, logged by the device as
`http_client_req() error: -122`). A single `sendall` of the 7 KB orbit reply is
a single 7 KB record, so the reference server writes any reply that does not fit
in 1,400 bytes in slices of that size, the first carrying the header
(`assistnow.send_response`), and sets `TCP_NODELAY` so each slice is not held
back for the ACK of the one before. The same limit is why a firmware image is
fetched as 2 KB ranges. A server of your own must do the equivalent; the 204
and 404 answers are small enough not to matter.

`register` carries the receiver's two replies, byte for byte as hex: the
UBX-SEC-UNIQID reply (18 bytes) in `uid` and the UBX-MON-VER reply (about 240)
in `ver`. They are checked to be those frames, passed to u-blox's
zero-touch-provisioning service with the server's token, and the credential
that comes back is kept against the device. The first download follows before
the reply, `200`. A device that has registered a receiver is refused another
(`403`) until an operator resets it; `400` for replies that are not what they
claim, `429` for a retry within a minute of a failure, `502` when u-blox
refused.

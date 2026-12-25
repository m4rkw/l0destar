# l0destar power profiler

A USB-controlled current meter and three-channel power switch for profiling the
tracker, from microamps asleep to short peaks of hundreds of milliamps.

One board design covers two supply ranges. Four MOSFETs and one resistor decide
which:

| | 12 V build | 3.3 V build |
|---|---|---|
| Use for | Tracker's 12 V input | Tracker's backup-cell input (CR123A) |
| Supply | 5-15 V | 2.5-3.6 V |
| Q1, Q3, Q5, Q7 | SQ2361ES | DMG3415U |
| R4 | 47k | 10k |

**Never connect 12 V to a 3.3 V build.** The DMG3415U's gate is rated to ±8 V
and its drain to -20 V. At 12 V the gates would see about 11 V and the MOSFETs
would fail. The silkscreen says "5-15V" on every board, so label a 3.3 V build
clearly.

## Changing the supply range

The schematic and PCB show the 12 V build.

To convert to 3.3 V, with the supply and USB disconnected:

1. Replace **Q1, Q3, Q5 and Q7** with **DMG3415U**. They are SOT-23 with the same
   pinout. Q1 bypasses the low-range shunt; Q3, Q5 and Q7 switch CH1, CH2 and CH3.
2. Replace **R4** (47k, 0402) with **10k**. 18.2k also works, with slightly less
   margin on a flat cell.
3. Label the board "3.3 V only".
4. [Calibrate](#calibration) it at the voltage you will test at.

To convert back to 12 V, refit SQ2361ES at all four positions **and** 47k at R4,
remove the label, and recalibrate at 12 V. Check all four MOSFETs before
applying 12 V.

Everything else stays the same, including the 2N7002s (Q2, Q4, Q6, Q8), which are
driven from USB-powered logic. D1 (SMAJ15A) and the 12 V gate zeners (D3-D5) do
not protect a 3.3 V build, because they conduct well above its limits.

### Why both parts change

Each P-MOSFET's gate is pulled down through a resistor divider, so its gate drive
is a fraction of the supply voltage:

| Gate drive | 12 V | 3.3 V | 2.5 V |
|---|---|---|---|
| Q1, R4 = 47k | 8.2 V | 2.2 V | 1.7 V |
| Q1, R4 = 10k | 10.9 V | 3.0 V | 2.3 V |
| Q3, Q5, Q7 (100k/10k) | 10.9 V | 3.0 V | 2.3 V |

The SQ2361ES may need up to about 2.5 V just to start conducting. On a 3 V supply
it barely turns on, so the tracker's current peaks drag the output down to about
2.2 V and it boot-loops. The DMG3415U is fully on from 1.8 V. With R4 at 47k, Q1
falls just short of that at 2.5 V, which is why R4 changes too.

## How it works

```
J8 IN -- F1 2A --+-- R2 50 mOhm --+-- R1 10 Ohm --+-- Q3 -- CH1
                 |     (U2)       |     (U1)      +-- Q5 -- CH2
              D1 TVS              +-- D2 clamp ---+-- Q7 -- CH3
                                  +-- Q1 bypass --+-- unswitched output
```

An MCP2221A USB bridge (U3) reads two INA228 current monitors and drives the
switches. USB powers the logic; the supply under test powers only the outputs.

| Range | Monitor | Shunt | Reads up to | Use for |
|---|---|---|---|---|
| Low | U1, 0x41 | R1, 10 Ohm | about 16 mA | Sleep current |
| High (`--hi 1`) | U2, 0x40 | R2, 50 mOhm | about 2 A (F1 is 2 A) | Boot, reports, anything active |

U2 always measures. `--hi 1` turns on Q1, which shorts out R1.

- **In the low range, larger currents drop voltage.** R1 drops 10 mV per mA until
  D2 clamps it at roughly 0.7-0.9 V. That is harmless at 12 V. On a 3.3 V build,
  use the high range for anything but sleep.
- **The high range's zero drifts by about 0.1 mA.** Don't use it for sleep
  current. The low range's zero holds to about 0.2 uA.
- **`vin` and `vout` are both the input voltage.** Both monitors sense it just
  after F1, so neither shows a sagging output. Use a meter or scope on the output
  for that.

### Connectors

| Connector | Pin | Function |
|---|---|---|
| J8 (input) | 1 | Supply + |
| | 2 | GND |
| J1 (output) | 1 | Not connected |
| | 2 | GND |
| | 3 | Measured supply, always on |
| | 4 | CH1 |
| | 5 | CH2 |
| | 6 | CH3 |
| J3 | USB-C | Control and data |

On the bench, a 12 V build uses CH1 for the tracker's 12 V and CH2 for its
ignition signal. A 3.3 V build uses CH1 for the backup-cell input. Ground is
common and never switched.

## Software

`pp.py` needs Python 3.12 and `uv`. Run it from this directory:

```sh
alias pp='uv run --python 3.12 --with EasyMCP2221 pp.py'

pp status                                    # channel state and one reading
pp run 600 --ch1 1 --csv out.csv --off       # log CH1 for 10 minutes, then switch off
pp run 60 --ch1 1 --hi 1                     # high range
pp set --ch1 0                               # switch a channel and exit
```

`pp.py` uses `calibration.json`, the 12 V build's file. It has no option for
another file, so for a 3.3 V build use this alias instead:

```sh
alias pp33='uv run --python 3.12 --with EasyMCP2221 python -c "import pp; pp.CAL_FILE=\"calibration_battery.json\"; pp.main()"'
```

It can't tell two profilers apart, so connect only one by USB at a time.

- `run` stays in the range you give it. To switch ranges during a test, use
  `pp.Logger` and `Profiler.set()` from a script.
- Keep a whole test in one process. Channels have been found switched off when a
  new process opens the profiler, which cuts power to the tracker.
- `run` samples about 20 times a second, so its peak figure misses short spikes.
  Its mean and charge come from the INA228 charge counters, which miss nothing.
  `pp.Logger` catches peaks to within about 5 %.

`page_runs.py` runs the full 12 V sequence behind the website's power page.

## Calibration

Calibrate after building or converting a board, and at the voltage you will test
at. **Disconnect everything from the outputs first**; the supply stays on.

```sh
pp calibrate        # 12 V build
pp33 calibrate      # 3.3 V build
```

It takes about a minute and briefly turns each channel on. It records the zero
offsets and the current each channel's gate divider draws (about 110 uA at 12 V,
28 uA at 3.1 V), which `pp.py` then subtracts from every reading.

Each board needs its own file. The calibration files are ignored by git, so back
them up or recalibrate on a new machine.

Calibration can't show whether Q3, Q5 and Q7 pass current. After a conversion,
check each channel's output with a meter under load.

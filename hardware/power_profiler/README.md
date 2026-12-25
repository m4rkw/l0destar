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

## Bill of materials

This is the 12 V build. For a 3.3 V build, swap in the parts listed under
[3.3 V build](#bill-of-materials---33-v-build). TP1-TP7 are bare pads with nothing
to fit.

| Item | Description | Specification | Example | Notes |
|------|-------------|---------------|---------|-------|
| J1 | Output connector | 43045-0600 | [43045-0600](https://uk.farnell.com/molex/43045-0600/conn-r-a-pcb-hdr-6pos-2row-3mm/dp/1012252) | |
| J3 | USB-C connector | USB4105-GF-A, 16-pin USB 2.0 | [USB4105-GF-A](https://uk.farnell.com/gct-global-connector-technology/usb4105-gf-a/usb-conn-2-0-type-c-rcpt-16pos/dp/3588205) | Control, data and logic power |
| J8 | Supply input connector | 43650-0200 | [43650-0200](https://uk.farnell.com/molex/43650-0200/connector-header-2pos-1row-3mm/dp/2324861) | |
| U1 | Low-range current monitor | INA228 10-VSSOP | [INA228AIDGSR](https://www.digikey.co.uk/en/products/detail/texas-instruments/INA228AIDGSR/13691042) | I2C address 0x41 |
| U2 | High-range current monitor | INA228 10-VSSOP | [INA228AIDGSR](https://www.digikey.co.uk/en/products/detail/texas-instruments/INA228AIDGSR/13691042) | I2C address 0x40 |
| U3 | USB to I2C and GPIO bridge | MCP2221A SOIC-14 | [MCP2221A-I/SL](https://uk.farnell.com/microchip/mcp2221a-i-sl/interface-bridge-usb-to-i2c-uart/dp/2678460) | |
| U4 | USB ESD protector | USBLC6-2SC6 SOT-23-6 | [USBLC6-2SC6](https://uk.farnell.com/stmicroelectronics/usblc6-2sc6/esd-protection-3-5pf-17v-sot23/dp/2473979) | |
| Q1 | Low-range shunt bypass MOSFET | SQ2361ES SOT-23 | [SQ2361ES-T1_GE3](https://uk.farnell.com/vishay/sq2361es-t1-ge3/mosfet-aec-q101-p-ch-60v-sot-23/dp/2889711) | DMG3415U on a 3.3 V build |
| Q2 | Q1 gate driver MOSFET | 2N7002 SOT-23 | [2N7002](https://uk.farnell.com/multicomp-pro/2n7002/mosfet-n-ch-60v-0-115a-sot-23/dp/4295174) | |
| Q3 | CH1 switch MOSFET | SQ2361ES SOT-23 | [SQ2361ES-T1_GE3](https://uk.farnell.com/vishay/sq2361es-t1-ge3/mosfet-aec-q101-p-ch-60v-sot-23/dp/2889711) | DMG3415U on a 3.3 V build |
| Q4 | Q3 gate driver MOSFET | 2N7002 SOT-23 | [2N7002](https://uk.farnell.com/multicomp-pro/2n7002/mosfet-n-ch-60v-0-115a-sot-23/dp/4295174) | |
| Q5 | CH2 switch MOSFET | SQ2361ES SOT-23 | [SQ2361ES-T1_GE3](https://uk.farnell.com/vishay/sq2361es-t1-ge3/mosfet-aec-q101-p-ch-60v-sot-23/dp/2889711) | DMG3415U on a 3.3 V build |
| Q6 | Q5 gate driver MOSFET | 2N7002 SOT-23 | [2N7002](https://uk.farnell.com/multicomp-pro/2n7002/mosfet-n-ch-60v-0-115a-sot-23/dp/4295174) | |
| Q7 | CH3 switch MOSFET | SQ2361ES SOT-23 | [SQ2361ES-T1_GE3](https://uk.farnell.com/vishay/sq2361es-t1-ge3/mosfet-aec-q101-p-ch-60v-sot-23/dp/2889711) | DMG3415U on a 3.3 V build |
| Q8 | Q7 gate driver MOSFET | 2N7002 SOT-23 | [2N7002](https://uk.farnell.com/multicomp-pro/2n7002/mosfet-n-ch-60v-0-115a-sot-23/dp/4295174) | |
| D1 | Input TVS diode | SMAJ15A SMA, unidirectional | [SMAJ15A](https://uk.farnell.com/littelfuse/smaj15a/diode-tvs-15v-400w-uni-5-sma/dp/1886343) | |
| D2 | Low-range shunt clamp diode | S1G SMA, 400V 1A silicon | [S1G-E3/61T](https://uk.farnell.com/vishay/s1g-e3-61t/diode-standard-1a-400v-smd/dp/9550240) | Silicon, not Schottky |
| D3 | Q3 gate clamp Zener diode | BZX84C12 SOT-23 | [BZX84-C12,215](https://uk.farnell.com/nexperia/bzx84-c12-215/diode-zener-12v-0-25w/dp/1081407) | |
| D4 | Q5 gate clamp Zener diode | BZX84C12 SOT-23 | [BZX84-C12,215](https://uk.farnell.com/nexperia/bzx84-c12-215/diode-zener-12v-0-25w/dp/1081407) | |
| D5 | Q7 gate clamp Zener diode | BZX84C12 SOT-23 | [BZX84-C12,215](https://uk.farnell.com/nexperia/bzx84-c12-215/diode-zener-12v-0-25w/dp/1081407) | |
| F1 | 2A input fuse | 1206 2A slow blow | [0407002.WRA](https://www.ebay.co.uk/itm/178539955750) | |
| F2 | USB resettable fuse | 1206 0.5A hold 15V PTC | [1206L050/15YR](https://uk.farnell.com/littelfuse/1206l050-15yr/fuse-resettable-ptc-15vdc-0-5a/dp/2752736) | |
| FB1 | USB supply ferrite bead | 0402 600R @ 100MHz | [BLM15PX601SZ1D](https://uk.farnell.com/murata/blm15px601sz1d/ferrite-bead-0-9a-0-23ohm-0402/dp/3678458) | |
| C1 | 10uF capacitor | 0805 >= 25V 10% X5R | [GRM21BR61E106KA73L](https://uk.farnell.com/murata/grm21br61e106ka73l/cap-10-f-25v-10-x5r-0805/dp/1735530) | |
| C2 | 100nF capacitor | 0402 >= 50V 10% X7R | [GRM155R71H104KE14D](https://uk.farnell.com/murata/grm155r71h104ke14d/cap-0-1-f-50v-10-x7r-0402/dp/2611912) | |
| C3 | 100nF capacitor | 0402 >= 50V 10% X7R | [GRM155R71H104KE14D](https://uk.farnell.com/murata/grm155r71h104ke14d/cap-0-1-f-50v-10-x7r-0402/dp/2611912) | |
| C4 | 100nF capacitor | 0402 >= 50V 10% X7R | [GRM155R71H104KE14D](https://uk.farnell.com/murata/grm155r71h104ke14d/cap-0-1-f-50v-10-x7r-0402/dp/2611912) | |
| C5 | 2.2uF capacitor | 0603 >= 25V 10% X7R | [GRM188Z71E225KE43D](https://uk.farnell.com/murata/grm188z71e225ke43d/cap-mlcc-2-2uf-x7r-25v-0603/dp/4335731) | |
| C6 | 470nF U3 VUSB capacitor | 0603 >= 16V 10% X7R | [GRM188R71E474KA12D](https://uk.farnell.com/murata/grm188r71e474ka12d/cap-0-47-f-25v-10-x7r-0603/dp/1828901) | |
| R1 | Low-range shunt resistor | 0805 10R 0.1% 25ppm | TNPW080510R0BEEA (Vishay) | Sets low-range accuracy, keep 0.1% 25ppm |
| R2 | High-range shunt resistor | 2512 50 mOhm 1% 2W | FRM252WFR050TN (FOJAN, LCSC C7420008) | Sets high-range accuracy |
| R3 | Q1 gate pull-up resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R4 | Q1 gate divider resistor | 0402 47K 1% | [ERJ2RKF4702X](https://uk.farnell.com/panasonic/erj2rkf4702x/res-47k-1-0-1w-0402-thick-film/dp/2302806) | 10K on a 3.3 V build |
| R5 | Q2 gate resistor | 0402 1K 1% | [CRCW04021K00FKED](https://uk.farnell.com/vishay/crcw04021k00fked/res-1k-1-0-063w-0402-thick-film/dp/1469662) | |
| R6 | Q2 gate pulldown resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R7 | I2C SDA pull-up resistor | 0402 4.7K 1% | [MP003476](https://uk.farnell.com/multicomp-pro/mp003476/res-4k7-1-0-0625w-0402-thick-film/dp/3392645) | |
| R8 | I2C SCL pull-up resistor | 0402 4.7K 1% | [MP003476](https://uk.farnell.com/multicomp-pro/mp003476/res-4k7-1-0-0625w-0402-thick-film/dp/3392645) | |
| R9 | U3 reset pull-up resistor | 0402 10K 1% | [CRCW040210K0FKED](https://uk.farnell.com/vishay/crcw040210k0fked/res-10k-1-0-063w-0402-thick-film/dp/1469669) | |
| R10 | USB-C CC1 pulldown resistor | 0402 5.1K 1% | [RC0402FR-075K1L](https://uk.farnell.com/yageo/rc0402fr-075k1l/res-5k1-1-0-063w-thick-film-0402/dp/4150861) | |
| R11 | USB-C CC2 pulldown resistor | 0402 5.1K 1% | [RC0402FR-075K1L](https://uk.farnell.com/yageo/rc0402fr-075k1l/res-5k1-1-0-063w-thick-film-0402/dp/4150861) | |
| R12 | Q3 gate pull-up resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R13 | Q3 gate divider resistor | 0402 10K 1% | [CRCW040210K0FKED](https://uk.farnell.com/vishay/crcw040210k0fked/res-10k-1-0-063w-0402-thick-film/dp/1469669) | |
| R14 | Q4 gate resistor | 0402 1K 1% | [CRCW04021K00FKED](https://uk.farnell.com/vishay/crcw04021k00fked/res-1k-1-0-063w-0402-thick-film/dp/1469662) | |
| R15 | Q4 gate pulldown resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R16 | Q5 gate pull-up resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R17 | Q5 gate divider resistor | 0402 10K 1% | [CRCW040210K0FKED](https://uk.farnell.com/vishay/crcw040210k0fked/res-10k-1-0-063w-0402-thick-film/dp/1469669) | |
| R18 | Q6 gate resistor | 0402 1K 1% | [CRCW04021K00FKED](https://uk.farnell.com/vishay/crcw04021k00fked/res-1k-1-0-063w-0402-thick-film/dp/1469662) | |
| R19 | Q6 gate pulldown resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R20 | Q7 gate pull-up resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| R21 | Q7 gate divider resistor | 0402 10K 1% | [CRCW040210K0FKED](https://uk.farnell.com/vishay/crcw040210k0fked/res-10k-1-0-063w-0402-thick-film/dp/1469669) | |
| R22 | Q8 gate resistor | 0402 1K 1% | [CRCW04021K00FKED](https://uk.farnell.com/vishay/crcw04021k00fked/res-1k-1-0-063w-0402-thick-film/dp/1469662) | |
| R23 | Q8 gate pulldown resistor | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |

## Bill of materials - 3.3 V build

These replace the same items in the table above. See
[Changing the supply range](#changing-the-supply-range).

| Item | Description | Specification | Example | Notes |
|------|-------------|---------------|---------|-------|
| Q1 | Low-range shunt bypass MOSFET | DMG3415U SOT-23 | [DMG3415UQ-7](https://uk.farnell.com/diodes-inc/dmg3415uq-7/mosfet-p-ch-20v-4a-sot-23/dp/3943490) | **Never connect 12 V** |
| Q3 | CH1 switch MOSFET | DMG3415U SOT-23 | [DMG3415UQ-7](https://uk.farnell.com/diodes-inc/dmg3415uq-7/mosfet-p-ch-20v-4a-sot-23/dp/3943490) | **Never connect 12 V** |
| Q5 | CH2 switch MOSFET | DMG3415U SOT-23 | [DMG3415UQ-7](https://uk.farnell.com/diodes-inc/dmg3415uq-7/mosfet-p-ch-20v-4a-sot-23/dp/3943490) | **Never connect 12 V** |
| Q7 | CH3 switch MOSFET | DMG3415U SOT-23 | [DMG3415UQ-7](https://uk.farnell.com/diodes-inc/dmg3415uq-7/mosfet-p-ch-20v-4a-sot-23/dp/3943490) | **Never connect 12 V** |
| R4 | Q1 gate divider resistor | 0402 10K 1% | [CRCW040210K0FKED](https://uk.farnell.com/vishay/crcw040210k0fked/res-10k-1-0-063w-0402-thick-film/dp/1469669) | 18.2K also works |

## Parts list

Aggregated from the bill of materials above. Quantities are per board, for the
12 V build.

| Item | Quantity | Specification | Example | Notes |
|------|----------|---------------|---------|-------|
| Molex Micro-Fit 3.0 1x02 PCB connector | 1 | 43650-0200 | [43650-0200](https://uk.farnell.com/molex/43650-0200/connector-header-2pos-1row-3mm/dp/2324861) | |
| Molex Micro-Fit 3.0 2x03 PCB connector | 1 | 43045-0600 | [43045-0600](https://uk.farnell.com/molex/43045-0600/conn-r-a-pcb-hdr-6pos-2row-3mm/dp/1012252) | |
| USB-C receptacle | 1 | USB4105-GF-A, 16-pin USB 2.0 | [USB4105-GF-A](https://uk.farnell.com/gct-global-connector-technology/usb4105-gf-a/usb-conn-2-0-type-c-rcpt-16pos/dp/3588205) | |
| INA228 current monitor | 2 | INA228 10-VSSOP | [INA228AIDGSR](https://www.digikey.co.uk/en/products/detail/texas-instruments/INA228AIDGSR/13691042) | |
| USB to I2C bridge | 1 | MCP2221A SOIC-14 | [MCP2221A-I/SL](https://uk.farnell.com/microchip/mcp2221a-i-sl/interface-bridge-usb-to-i2c-uart/dp/2678460) | |
| USB ESD protector | 1 | USBLC6-2SC6 SOT-23-6 | [USBLC6-2SC6](https://uk.farnell.com/stmicroelectronics/usblc6-2sc6/esd-protection-3-5pf-17v-sot23/dp/2473979) | |
| P-channel MOSFET (12 V build) | 4 | SQ2361ES SOT-23 | [SQ2361ES-T1_GE3](https://uk.farnell.com/vishay/sq2361es-t1-ge3/mosfet-aec-q101-p-ch-60v-sot-23/dp/2889711) | 3.3 V build: 4x DMG3415U instead |
| 2N7002 MOSFET | 4 | 2N7002 SOT-23 | [2N7002](https://uk.farnell.com/multicomp-pro/2n7002/mosfet-n-ch-60v-0-115a-sot-23/dp/4295174) | |
| 15V TVS diode | 1 | SMAJ15A SMA, unidirectional | [SMAJ15A](https://uk.farnell.com/littelfuse/smaj15a/diode-tvs-15v-400w-uni-5-sma/dp/1886343) | |
| S1G rectifier | 1 | S1G SMA, 400V 1A silicon | [S1G-E3/61T](https://uk.farnell.com/vishay/s1g-e3-61t/diode-standard-1a-400v-smd/dp/9550240) | |
| 12V Zener diode | 3 | BZX84C12 SOT-23 | [BZX84-C12,215](https://uk.farnell.com/nexperia/bzx84-c12-215/diode-zener-12v-0-25w/dp/1081407) | |
| 2A fuse | 1 | 1206 2A slow blow | [0407002.WRA](https://www.ebay.co.uk/itm/178539955750) | |
| 0.5A resettable fuse | 1 | 1206 0.5A hold 15V PTC | [1206L050/15YR](https://uk.farnell.com/littelfuse/1206l050-15yr/fuse-resettable-ptc-15vdc-0-5a/dp/2752736) | |
| Ferrite bead | 1 | 0402 600R @ 100MHz | [BLM15PX601SZ1D](https://uk.farnell.com/murata/blm15px601sz1d/ferrite-bead-0-9a-0-23ohm-0402/dp/3678458) | |
| 10uF 0805 capacitor | 1 | 0805 >= 25V 10% X5R | [GRM21BR61E106KA73L](https://uk.farnell.com/murata/grm21br61e106ka73l/cap-10-f-25v-10-x5r-0805/dp/1735530) | |
| 2.2uF 0603 capacitor | 1 | 0603 >= 25V 10% X7R | [GRM188Z71E225KE43D](https://uk.farnell.com/murata/grm188z71e225ke43d/cap-mlcc-2-2uf-x7r-25v-0603/dp/4335731) | |
| 470nF 0603 capacitor | 1 | 0603 >= 16V 10% X7R | [GRM188R71E474KA12D](https://uk.farnell.com/murata/grm188r71e474ka12d/cap-0-47-f-25v-10-x7r-0603/dp/1828901) | |
| 100nF 0402 capacitor | 3 | 0402 >= 50V 10% X7R | [GRM155R71H104KE14D](https://uk.farnell.com/murata/grm155r71h104ke14d/cap-0-1-f-50v-10-x7r-0402/dp/2611912) | |
| 10R 0805 precision resistor | 1 | 0805 10R 0.1% 25ppm | TNPW080510R0BEEA (Vishay) | |
| 50 mOhm 2512 shunt resistor | 1 | 2512 50 mOhm 1% 2W | FRM252WFR050TN (FOJAN, LCSC C7420008) | |
| 100K 0402 resistor | 8 | 0402 100K 1% | [MCPWR02FTEP1003A](https://uk.farnell.com/multicomp-pro/mcpwr02ftep1003a/res-100k-1-thick-film-0402/dp/4538624) | |
| 47K 0402 resistor (12 V build) | 1 | 0402 47K 1% | [ERJ2RKF4702X](https://uk.farnell.com/panasonic/erj2rkf4702x/res-47k-1-0-1w-0402-thick-film/dp/2302806) | 3.3 V build: one more 10K instead |
| 10K 0402 resistor | 4 | 0402 10K 1% | [CRCW040210K0FKED](https://uk.farnell.com/vishay/crcw040210k0fked/res-10k-1-0-063w-0402-thick-film/dp/1469669) | |
| 5.1K 0402 resistor | 2 | 0402 5.1K 1% | [RC0402FR-075K1L](https://uk.farnell.com/yageo/rc0402fr-075k1l/res-5k1-1-0-063w-thick-film-0402/dp/4150861) | |
| 4.7K 0402 resistor | 2 | 0402 4.7K 1% | [MP003476](https://uk.farnell.com/multicomp-pro/mp003476/res-4k7-1-0-0625w-0402-thick-film/dp/3392645) | |
| 1K 0402 resistor | 4 | 0402 1K 1% | [CRCW04021K00FKED](https://uk.farnell.com/vishay/crcw04021k00fked/res-1k-1-0-063w-0402-thick-film/dp/1469662) | |

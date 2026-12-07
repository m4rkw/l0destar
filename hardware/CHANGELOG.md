# l0destar hardware changelog

Changes to the PCB designs over time, newest first. Boards no longer in the
tree are noted where they were removed.

## 06/12/2026

- added v5.0p2 and v5.0p3 prototypes

## 04/10/2026

- Added battery backup v1.1 to address the problems found in v1.0

## 26/09/2026

- Swap INA228 for INA238, cheaper part with identical functionality for this
  use-case.

## 25/09/2026

- Removed the ESD diodes from the SMA connectors, these are unnecessary and
  detrimental to signal performance.

## 12/09/2026

- Swapped MAX33041EASA+ for TCAN3414DR in v3.4. Identical footprint/pinout
  but is fully rated for CAN-FD at 1/3 the price of the ADI chip.
- Cleaned up all unreferenced symbols and footprints

## 08/09/2026

- Fixed the ASM330LHHXTR accelerometer symbol in v3.4. Pins 10 and 11 are NC
  per the datasheet, but the symbol had them as hidden passive pins stacked on
  the GND pin, so the layout tied both pads to the ground pour on every board
  from v3.0 to v3.3. With those pins grounded the part never enters its
  low-power state, so it kept drawing current the whole time the board was
  asleep. In v3.4 pins 10 and 11 are proper no-connect pins and the pads are
  left unconnected.
- Tested on a v3.2 board by scraping pads 10 and 11 off the board under S8U1:
  sleep current dropped from ~140.8 µA to ~35.5 µA at 12V. v3.4 is expected
  to land slightly above that because of the LT8609 enable divider added in
  v3.3 (~9 µA), so roughly ~45 µA. The same rework applies to any existing
  v3.0-v3.3 board.

## 05/09/2026

- Renamed the OBD serial interface from "ISO-9141" to **K-wire** throughout the
  hardware tree. ISO-9141 was the wrong name for it: the K wire is a physical
  layer (ISO 14230-1) and ISO 9141-2 is only one of the protocols that runs
  over it, alongside KWP2000 (ISO 14230-4) and manufacturer-specific pre-OBD
  protocols such as VAG KW1281. This matches the firmware, which made the same
  correction.
- In v3.1, v3.2 and v3.3 this renames design data as well as prose:
  `iso-9141_interface.kicad_sch` -> `k-wire_interface.kicad_sch`, the sheet
  name to "K-wire interface", and the nets `ISO9141_K`/`ISO9141_L` (and
  `CAN_H_ISO9141_K`/`CAN_L_ISO9141_L`) to `KLINE_K`/`KLINE_L` (and
  `CAN_H_KLINE_K`/`CAN_L_KLINE_L`). No electrical change - schematics, PCB and
  netclass patterns were all updated together, so any board already built is
  unaffected.
- Archived board designs keep their original net and sheet names; only their
  READMEs use the corrected terminology.

## 01/09/2026

- VNA measured signal attenuation on a v3.1 board at -1.4dB which isn't great.
  Suspect it's because the SMA connectors are through-hole. in v3.3 I edited the
  footprint for the SMA and set the centre pins to connect to F.cu and B.cu only
  and put a keepout around them excluding In.1 and In.2.
- Increased width for the LTE RF trace to 0.36mm (was previously 0.292mm,
  incorrect)
- Increased width for the GPS TF trace to 0.306mm (was 0.292mm, incorrect)

Noting here for future reference:

Board: Rigid, 4 layers, 1.6 mm, inner 0.5 oz, outer 1 oz, unit mil. Stack-up:
JLC04161H-7628 (the "Standard" entry, what you get with "no requirement"):
L1 1 oz (0.035 mm), prepreg 7628 RC49% 0.2104 mm, L2 0.5 oz. Target 50 Ω,
signal layer L1, bottom ref L2, solder mask on.

GNSS feed (coplanar, top GND pour at 0.2 mm clearance)

Type: Coplanar Single Ended. Impedance trace to copper: 8 mil (0.2 mm). Result: trace width 12.04 mil = 0.306 mm.

LTE feed (plain microstrip, no top pour)

Type: Single Ended (Non coplanar). Result: trace width 14.12 mil = 0.359 mm.

## 01/09/2026

- Fixed the 0508 footprint in v3.3 to actually match the part dimensions
  properly, saving precious microns of board real estate.

## 31/08/2026

- Fixed decoupling and other cap discrepencies between the v3.1+ schematics and
  the associated BOMs/parts lists and changed the cap specs to match what v3.1
  was actually tested with. I made a silly mistake here thinking that the base
  spec for 100nF caps was fine even though I was testing with higher rated ones
  but turns out this was not the case. Builds are now standardised on a single
  50V 100nF X7R cap everywhere these are needed.
- Fixed various minor discrepencies between the schematics and README's for
  v3.1+

## 28/08/2026

- Added v3.3 with a fix for an L-line defect that could brick the MCU on earlier
  boards if L_SEND was used while the external L wire had been shorted to 12V.
  Also added a sensing capability for the L wire so this condition can be
  detected and also tuned the buck to turn off cleanly below ~4.3V and turn on
  again only above ~5.6V.

## 23/08/2026

- Updated sheet annotations for all boards v2.6+

## 23/08/2026

- v3.2 board prototype added with MCU over-voltage protection and I2C bus
  hardening

## 16/08/2026

- Added v3.1 board with more robust input protection, auxiliary power rail
  sensing/fault detection and a hardened antenna feed with 15R series resistance
  and ESD protection.
- Fixed bias tee cap placement order on all v2.5, v2.6 and v3.0 boards.

## 10/08/2026

- Fixed a few discrepencies in the BOM / parts lists

## 09/08/2026

- Added missing 510R pullup resistor to the L line on v2.5k and v2.6k
- Added v2.5k test results

## 08/08/2026

- Removed excessive stitching vias and optimised placements
- Removed unnecessary ENABLE resistor
- Other minor PCB layout tweaks

## 07/08/2026

- Fixed voltage spec of the buck output caps

## 05/08/2026

- Annotated the v3.0 schematics with specific part requirements
- Updated the v3.0 parts lists with the specific part requirements
- Relaxed tolerances where they don't matter

## 05/08/2026

- Added **l0destar v3.0** - the CAN and K-line variants consolidated onto a
  single PCB. Changes from v2.6:
  - Both the CAN and K-wire (ISO 14230-1 K-line) circuits are on the one board; either,
    neither or both can be populated, with the external connector pins and OBD
    power rails selected by shorting jumper pads (which double as power rail
    test points to save board space)
  - The L9637D was replaced with a TJA1027T LIN transceiver, dramatically
    simplifying the K-line circuit - the separate 5V buck converter and level
    shifter are gone
  - CAN transceiver swapped for a MAX33041EASA+ for more robust transient
    protection, with a pulldown added to STBY so the transceiver defaults to
    normal mode instead of floating
  - Auxiliary power MOSFETs and several ideal diodes replaced with load
    switches to simplify the system and reduce board footprint
  - OBD power rails are switched separately from the GPS power rail to cut
    power use during engine-off telemetry wakes
  - S2R2 increased to 10M and S4R2 to 100K for lower quiescent draw and more
    resilient ignition sensing at low system voltage

## 03/08/2026

- Minor PCB layout tweaks

## 02/08/2026

- Added **l0destar v2.6 micro (v2.6M)**. Changes from v2.5 micro:
  - Added stacked 47uF ceramic bulk capacitance (2220, 50V X7R,
    CKG57NX7R1H476M500JH) on the 12V input for additional resilience against
    automotive transient spikes
- Added **lodestar v2.6 K-line (v2.6K)**. Changes from v2.5 K-line:
  - Added stacked 47uF ceramic bulk capacitance (2220, 50V X7R,
    CKG57NX7R1H476M500JH) on the 12V input for additional resilience against
    automotive transient spikes
- Added **lodestar v2.6 CAN (v2.6C)**. Changes from v2.5 CAN:
  - Added stacked 47uF ceramic bulk capacitance (2220, 50V X7R,
    CKG57NX7R1H476M500JH) on the 12V input for additional resilience against
    automotive transient spikes

## 01/08/2026

- Added **l0destar v2.5 micro (v2.5M)** - a major redesign of the mini
  prototype:
  - Dramatically smaller PCB footprint
  - Switched to a 4-layer stackup for simpler routing
  - Default passive size reduced from 0805 to 0402, bumped to 0603/0805 only
    where required by specification
  - Removed the large aluminium polymer caps; buck output cap replaced with
    2x 1210 ceramic 220uF for much lower ESR
  - Sleep-mode power consumption optimised - estimated quiescent draw with the
    accelerometer armed is ~370 µA
  - Removed the relay power control circuit; with quiescent current this low
    it's unnecessary (the 12V rail can be fed directly from ignition if
    ignition-only power is wanted)
  - Component specifications reviewed for automotive use and indicated in the
    BOM; input stage MOSFETs and TVS tuned for smaller footprint and more
    appropriate ratings
  - Component vias dogleg-routed deliberately to keep fabrication cost down
- Fixed the input TVS part on v2.5 micro: PTVS30VS1UTR → PTVS33VS1UTR
- Fixed reference designators in the v2.5 micro schematics
- Added **l0destar v2.5K** - K-wire variant of v2.5 with the K-line
  interface (L9637D), a second LT8609 providing a switchable 5V rail, a
  switchable auxiliary 12V rail on the k-enable signal, and L-line pulldown
- Added **l0destar v2.5C** - CAN-bus variant of v2.5 with a CAN interface
  including standby control via the XSTBY signal

## 20/07/2026

- v2.1 mini: fixed the status LED footprint and mounted 5 LEDs vertically

## 19/07/2026

- Added **l0destar v2.1** and **l0destar v2.1 mini** (developed from
  prototype v2.0):
  - v2.1: CAN + K-wire interfaces, dual buck converters, switchable
    auxiliary 3.3V/5V/12V rails, six general-purpose 0-30V AIO pins
  - v2.1 mini: same board with the CAN, K-wire and AIO circuitry removed
    for a smaller footprint and simpler construction; later bench-tested with
    ~1 mA sleep current
- Removed earlier prototypes that were either failed or non-viable:
  **prototype v1.0**, **v1.1 K-wire handsolder**, **v1.1 CAN handsolder**
  and **prototype v2.0**

## 15/07/2026

- Added **prototype v2.0** - first fully integrated standalone design (no
  breakout modules): onboard GPS antenna bias tee with SMA/u.FL connectors,
  AIO pins, integrated CAN and K-wire circuits, status LED and test points.
  Superseded by v2.1 four days later.

## 25/06/2026

- Documented known issues found while testing the v1.1 K-wire handsolder
  board:
  - With AUX_SW low the +5V_AUX rail reads ~2.8V due to 12V backfeeding
    through the L9637D into the rail
  - Trace clearance too low in several places, making the board very hard to
    hand-assemble without bridging nets

## 13/06/2026

- Added **prototype v1.1 CAN handsolder** - CAN version of the hand-solderable
  tracker (MCP2518FD-based CAN interface in place of the K-line circuit)

## 12/06/2026

- Added **bench_test_iso9141** - bench development board for the nRF9151 Dev
  Kit with dual L9637D transceivers and level shifters; a 3V relay gates all
  power rails behind the DK's 3.3V supply so nothing is live when the DK is
  off
- Added **bench_test_can** - CAN version of the bench board with MikroBUS
  headers for the MIKROE-2379 CAN-FD Click
- Added **prototype v1.1 K-wire handsolder** - first standalone
  hand-buildable tracker using the Makerdiary nRF9151 Connect Kit: 4.2V buck
  into the battery connector (USB-C usable without removing power), 12V
  live/ignition inputs with TVS and reverse polarity protection, relay-based
  power source switching, INA228 voltage monitoring, L9637D with 5V buck,
  switchable auxiliary rails, ASM330LHHXG1TR IMU, 2200uF bulk cap for
  cranking

## 09/06/2026

- v1.0: replaced the voltage divider that derives the ignition signal with a
  MOSFET gating the 3.3V rail. Previously the divider produced ~9V clamped by
  a 3.3V zener - a failed-open zener would have put 9V straight onto the MCU
  pin. The MOSFET inverts the signal (high when ignition is off), which is
  acceptable and matches similar devices

## 07/06/2026

- v1.0: fixed the ignition sense divider to give a solid 3.3V/0V signal - the
  nRF9151 docs warn against leaving signal pins floating between logic levels
- v1.0: added a 4.2V buck converter with an LM66100 ideal diode to power the
  Makerdiary ConnectKit via its battery connector, so the device can be
  hardwired to vehicle power while still allowing USB connection for
  programming (powering VBUS and USB simultaneously is explicitly
  disallowed)

## 30/05/2026

- Added **l0destar v1.0 prototype** - initial schematics and board design

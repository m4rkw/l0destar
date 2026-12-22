#!/usr/bin/env python3
"""Re-run the power-page measurements at the tracker's 12 V input.

One unattended sequence on the bench unit, logged with pp.Logger to one CSV
(phase column), plus a JSON summary per phase:

  sweep            14.8 V at power-up selects the sweep image's part-by-part
                   sequence (CONFIG_APP_POWER_SWEEP), two passes, ignition off
  coldstart_keyon  12.3 V, 12 V + ignition switched on together: boot, attach,
                   GNSS, then key-on/engine-off reports once a minute
  engine_on        13.8 V (above the 13.0 V engine-running threshold): streaming
  parked_bk_on     12.6 V (above smart power's 12.4 V deferral threshold), ignition off, 2-minute reports, GNSS backup on
  parked_bk_off    the same with the GNSS backup supply off (gnssbk=0 is queued
                   at the start; it takes effect at the next report)
  restore          int=3600 gnssbk=1 queued; one more report delivers them

Needs: RD6006 on USB, the profiler, ssh t (bench server commands).
Usage: uv run --python 3.12 --with EasyMCP2221 --with minimalmodbus page_runs.py OUTDIR [sweep,tracker]
"""
import json
import os
import subprocess
import sys
import time

import minimalmodbus
from serial.tools import list_ports

import pp

IMEI = '357082630696430'          # bench unit only (module swapped 2026-12-20)
KEYON_V, PARKED_V, ENGINE_V, SWEEP_V = 12.30, 12.60, 13.80, 14.80


class PSU:
    def __init__(self):
        port = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (0x1A86, 0x7523)]
        if len(port) != 1:
            sys.exit('RD6006 not found')
        self.i = minimalmodbus.Instrument(port[0], 1)
        self.i.serial.baudrate = 115200
        self.i.serial.timeout = 0.5

    def _w(self, reg, val):
        for k in range(3):
            try:
                return self.i.write_register(reg, val)
            except Exception:
                if k == 2:
                    raise
                time.sleep(0.2)

    def _r(self, reg, n):
        for k in range(3):
            try:
                return self.i.read_registers(reg, n)
            except Exception:
                if k == 2:
                    raise
                time.sleep(0.2)

    def volts(self, v):
        self._w(8, round(v * 100))

    def output(self, on):
        self._w(18, 1 if on else 0)

    def state(self):
        r = self._r(8, 11)
        return {'set_v': r[0] / 100, 'set_a': r[1] / 1000, 'out_v': r[2] / 100, 'on': bool(r[10])}


def command(*cmds):
    py = ('import sys,command; command.SERVER="http://127.0.0.1:5007"; '
          'sys.argv=["c","%s"] + sys.argv[1:]; command.main()' % IMEI)
    r = subprocess.run(['ssh', 't', 'cd /var/www/tracker && .venv/bin/python -c \'%s\' %s' % (py, ' '.join(cmds))],
                       capture_output=True, text=True, timeout=60)
    print('server:', (r.stdout + r.stderr).strip().splitlines()[-1:], flush=True)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    psu = PSU()
    found = psu.state()
    print('psu as found', found, flush=True)
    p = pp.Profiler()
    cal = pp.load_cal()
    summary = {'started': time.strftime('%Y-%m-%d %H:%M:%S'), 'psu_found': found, 'phases': []}
    off = dict(ch1=0, ch2=0, ch3=0)
    if os.environ.get('RESTORE_V'):
        found['set_v'] = float(os.environ['RESTORE_V'])
    ch = p.set(hi=0, **off)
    psu.volts(KEYON_V)
    psu.output(True)
    # A board on USB draws nothing from 12 V: wait until a power-up shows
    # boot current (> 1 mA) before measuring anything.
    while True:
        time.sleep(15)
        p.set(ch1=1)
        time.sleep(10)
        r = pp.settle_mean(p, 10)
        c = p.channels()
        best = pp.correct(cal, c, r['vin'], r['vout'], r['ihi'], r['ilo'])[2]
        p.set(**off)
        # A board drawing tens of mA saturates the low range (reads ~0):
        # the high-range shunt then shows it.
        print('usb check: %.3f mA (hi shunt %.1f)' % (best, r['ihi']), flush=True)
        if best > 0.3 or r['ihi'] > 5:
            break
        time.sleep(45)
    time.sleep(15)                                  # board fully discharged
    L = pp.Logger(p, cal, os.path.join(out, 'page_runs.csv'))

    def phase(name, secs, v, **chans):
        psu.volts(v)
        c = p.set(**chans)
        t = time.time() - L.t0
        mean, q, peak = L.run(secs, c, name, every=30)
        rec = {'phase': name, 't_start': round(t, 1), 'secs': secs, 'volts': v, 'chans': c,
               'mean_mA': round(mean, 5), 'charge_mC': round(q, 2), 'peak_mA_ge': round(peak, 1)}
        summary['phases'].append(rec)
        print(json.dumps(rec), flush=True)
        json.dump(summary, open(os.path.join(out, 'summary.json'), 'w'), indent=1)

    want = sys.argv[2].split(',') if len(sys.argv) > 2 else ['sweep', 'tracker']
    try:
        if 'sweep' in want:
            # Sweep image mode: power up at >= 14.5 V, ignition off.  Two passes.
            # The input's 15 V zener clamp leaks mA at 14.8 V: drop to the
            # parked voltage once the image has chosen the sweep (~1 s in).
            psu.volts(SWEEP_V)
            time.sleep(2)
            p.set(ch1=1)
            time.sleep(4)
            phase('sweep', 1500, PARKED_V, ch1=1, ch2=0)
            p.set(**off)
            psu.volts(KEYON_V)
            # At an ~11 uA floor the board's capacitors keep it running for
            # minutes with 12 V cut: 20 s let the sweep carry on into the
            # tracker phases (2026-12-20).
            time.sleep(600)
        if 'tracker' in want:
            command('int=120', 'gnssbk=1')
            phase('coldstart_keyon', 480, KEYON_V, ch1=1, ch2=1)
            phase('engine_on', 300, ENGINE_V, ch1=1, ch2=1)
            phase('parked_bk_on', 900, PARKED_V, ch1=1, ch2=0)
            command('gnssbk=0')
            phase('parked_bk_off', 900, PARKED_V, ch1=1, ch2=0)
            command('int=3600', 'gnssbk=1')
            phase('restore', 180, PARKED_V, ch1=1, ch2=0)
    finally:
        p.set(**off)
        psu.volts(found['set_v'])
        psu.output(found['on'])
        summary['ended'] = time.strftime('%Y-%m-%d %H:%M:%S')
        json.dump(summary, open(os.path.join(out, 'summary.json'), 'w'), indent=1)
        print('channels off, psu restored', psu.state(), flush=True)


if __name__ == '__main__':
    main()

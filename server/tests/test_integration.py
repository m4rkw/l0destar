"""End-to-end against a real database.

Skipped unless ``TRACKER_TEST_DB`` is set; see conftest.py.  These are
destructive — they truncate every table they touch.
"""

import os
import re

import pytest

from conftest import needs_db, record

from tracker import db, interval_schedule, logs, telemetry

pytestmark = needs_db


def send(device, *lines):
    return telemetry.process_lines(device, list(lines), '203.0.113.7',
                                   db.web, logs.udp)


def last_log(database):
    return database.one('SELECT * FROM `log` ORDER BY `id` DESC LIMIT 1')


def last_journey(database):
    return database.one('SELECT * FROM `journey` ORDER BY `id` DESC LIMIT 1')


# -- storage -----------------------------------------------------------------

def test_wake_figure_lands_on_the_record_it_names(device, database):
    # A wake cannot measure itself, so the figure arrives on a later record
    # and names the one it belongs to.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    first = last_log(database)
    assert first['rec_id'] == 100
    assert first['wake_ms'] is None

    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,wt=100:73412'))
    second = last_log(database)

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert updated['wake_ms'] == 73412
    # ...and never on the record carrying it, whose own wake is still running.
    assert second['wake_ms'] is None
    # The uptime column of the same-ish name is untouched.
    assert updated['waketime'] == first['waketime']


def test_wake_figure_skips_over_an_intervening_record(device, database):
    # The named record is not always the one before: anything the device sent
    # in between — a backlog flush, an ignition change — must not absorb it.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    target = last_log(database)
    send(device, record(30, 51.5, -0.1, 1, extras=',rid=101'))
    between = last_log(database)
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=102,wt=100:73412'))

    assert database.one('SELECT * FROM `log` WHERE `id` = %s',
                        (target['id'],))['wake_ms'] == 73412
    assert database.one('SELECT * FROM `log` WHERE `id` = %s',
                        (between['id'],))['wake_ms'] is None


def test_wake_figure_waits_for_a_record_that_has_not_arrived(device, database):
    # The case the tag exists for: the wake's own send failed, so its record
    # is in the device's backlog and is flushed BEHIND the record describing
    # it.  The figure is held until that record lands.
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,wt=100:73412'))
    held = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert held['wake_pending_rec_id'] == 100
    assert held['wake_pending_ms'] == 73412

    # ...and the backlogged record arrives.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    late = last_log(database)
    assert late['rec_id'] == 100
    assert late['wake_ms'] == 73412

    cleared = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert cleared['wake_pending_rec_id'] is None
    assert cleared['wake_pending_ms'] is None


def test_held_wake_figure_goes_only_to_its_own_record(device, database):
    # Another record arriving first must not absorb a held figure.
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,wt=100:73412'))
    send(device, record(70, 51.5, -0.1, 0, extras=',rid=102'))
    assert last_log(database)['wake_ms'] is None
    still_held = database.one('SELECT * FROM `device` WHERE `id` = %s',
                              (device['id'],))
    assert still_held['wake_pending_rec_id'] == 100


def test_wake_figure_does_not_overwrite(device, database):
    # A duplicate datagram must not replace a figure already stored.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    first = last_log(database)
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,wt=100:73412'))
    send(device, record(61, 51.5, -0.1, 0, extras=',rid=102,wt=100:999'))

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert updated['wake_ms'] == 73412


def test_wake_figure_implausible_is_dropped(device, database):
    # Two days awake is a corrupt field, and storing it would skew every
    # average taken over the column.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    first = last_log(database)
    send(device, record(60, 51.5, -0.1, 0,
                        extras=',rid=101,wt=100:%d' % (telemetry.WAKE_MS_MAX + 1)))

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert updated['wake_ms'] is None
    assert database.one('SELECT * FROM `device` WHERE `id` = %s',
                        (device['id'],))['wake_pending_rec_id'] is None


def test_wake_figure_naming_its_own_record_is_dropped(device, database):
    # A record cannot describe the wake that sent it.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100,wt=100:73412'))
    assert last_log(database)['wake_ms'] is None
    assert database.one('SELECT * FROM `device` WHERE `id` = %s',
                        (device['id'],))['wake_pending_rec_id'] is None


def test_attach_split_lands_with_the_wake(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    first = last_log(database)
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,wt=100:44620:41180'))

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert updated['wake_ms'] == 44620
    assert updated['attach_ms'] == 41180


def test_attach_split_survives_being_held(device, database):
    # Out of order, as a failed wake's record always is: both parts wait.
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=100,wt=99:44620:41180'))
    held = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert held['wake_pending_ms'] == 44620
    assert held['wake_pending_attach_ms'] == 41180

    send(device, record(0, 51.5, -0.1, 0, extras=',rid=99'))
    late = last_log(database)
    assert late['wake_ms'] == 44620
    assert late['attach_ms'] == 41180


def test_attach_longer_than_the_wake_is_dropped(device, database):
    # The attach is part of the wake, so it cannot exceed it; the total is
    # still worth keeping.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    first = last_log(database)
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,wt=100:4893:9999'))

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert updated['wake_ms'] == 4893
    assert updated['attach_ms'] is None


def test_wake_signal_lands_on_the_record_it_names(device, database):
    # A wake from PSM builds its record before the radio is up, so the record
    # goes out without a reading; the one taken after the send follows on the
    # next record and fills the gap on the record it names.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    first = last_log(database)
    assert first['rsrp'] is None
    send(device, record(60, 51.5, -0.1, 0,
                        extras=',rid=101,wt=100:1009:0,ws=100:-108:-2:20'))
    second = last_log(database)

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert (updated['rsrp'], updated['snr'], updated['band']) == (-108, -2, 20)
    # ...and never on the record carrying it.
    assert second['rsrp'] is None


def test_wake_signal_does_not_replace_a_records_own_reading(device, database):
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',rsrp=-87;snr=7;band=20,rid=100'))
    first = last_log(database)
    send(device, record(60, 51.5, -0.1, 0,
                        extras=',rid=101,wt=100:1009:0,ws=100:-108:-2:20'))

    updated = database.one('SELECT * FROM `log` WHERE `id` = %s', (first['id'],))
    assert (updated['rsrp'], updated['snr'], updated['band']) == (-87, 7, 20)


def test_wake_signal_for_a_missing_record_is_dropped(device, database):
    # Unlike a wake figure it is not held: the device only reads it after a
    # send the server answered, so a record that is not here is not coming.
    send(device, record(60, 51.5, -0.1, 0, extras=',rid=101,ws=100:-108:-2:20'))
    assert last_log(database)['rsrp'] is None
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    assert last_log(database)['rsrp'] is None


def test_signal_quality_is_stored(device, database):
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',mcc=234;mnc=10;lac=1a;cid=ff;rat=CATM1'
                               ';rsrp=-87;snr=7;band=20'))
    row = last_log(database)
    assert row['rsrp'] == -87
    assert row['snr'] == 7
    assert row['band'] == 20


def test_connection_evaluation_is_stored(device, database):
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',rsrp=-111;snr=-5;band=20'
                               ';pathloss=128;rsrq=-145;ce=1;txrep=4'))
    row = last_log(database)
    assert row['pathloss'] == 128
    assert float(row['rsrq']) == -14.5
    assert row['ce_level'] == 1
    assert row['tx_rep'] == 4


def test_evaluation_fields_are_not_carried_forward(device, database):
    # They are measurements of a moment, and the modem often cannot run one.
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',rsrp=-111;snr=-5;band=20'
                               ';pathloss=128;rsrq=-145;ce=1;txrep=4'))
    send(device, record(1, 51.5, -0.1, 0, extras=',rsrp=-109;snr=-3;band=20'))
    row = last_log(database)
    assert row['rsrp'] == -109          # the free reading still lands
    assert row['pathloss'] is None      # the evaluation did not run
    assert row['rsrq'] is None


def test_signal_quality_is_not_carried_forward(device, database):
    # Unlike the cell identity it rides with: signal moves continuously, so a
    # copied value would read as a measurement that was never taken.
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',mcc=234;mnc=10;lac=1a;cid=ff;rat=CATM1'
                               ';rsrp=-87;snr=7;band=20'))
    send(device, record(1, 51.5, -0.1, 0))
    row = last_log(database)
    assert row['rsrp'] is None and row['snr'] is None and row['band'] is None
    assert row['rat'] == 'CATM1'      # the cell identity still carries


def test_record_without_an_id_still_stores(device, database):
    # rid= is new; a record built before it existed must not be rejected.
    send(device, record(0, 51.5, -0.1, 0))
    row = last_log(database)
    assert row['rec_id'] is None
    assert row['wake_ms'] is None


def test_record_is_stored(device, database):
    response = send(device, record(
        0, 51.5, -0.1, 0,
        extras=',mcc=234;mnc=10;lac=1a;cid=ff;rat=CATM1,fw=0.4.12,vs=4.54;it=30.2'))
    assert response.startswith('1,3600,')

    row = last_log(database)
    assert str(row['latitude']) == '51.5000000'
    assert row['rat'] == 'CATM1'
    assert row['fw'] == '0.4.12'
    assert str(row['vsys']) == '4.54'
    assert str(row['imu_temp']) == '30.20'
    assert row['gsm_timestamp_offset'] == 1


def test_speed_is_converted_to_mph(device, database):
    send(device, record(0, 51.5, -0.1, 1, speed=48.0))
    assert str(last_log(database)['speed']) == '29.83'


def test_hdop_arrives_in_tenths(device, database):
    # The firmware sends HDOP x 10: 12 on the wire is an HDOP of 1.2.
    send(device, record(0, 51.5, -0.1, 0, hdop=12))
    assert str(last_log(database)['hdop']) == '1.20'


def test_obd_fields_are_stored_scaled(device, database):
    send(device, record(0, 51.5, -0.1, 1, speed=40.0,
                        extras=',orpm=850;ospd=48;ocl=87;old=235;omaf=1234'))
    row = last_log(database)
    assert row['obd_rpm'] == 850
    assert str(row['obd_speed']) == '29.83'
    assert row['obd_coolant'] == 87
    assert str(row['obd_load']) == '23.5'
    assert str(row['obd_maf']) == '12.34'
    assert str(row['combined_speed']) == '29.83'   # the ECU's figure, not GNSS


def test_obd_fields_do_not_carry_forward(device, database):
    send(device, record(0, 51.5, -0.1, 1, extras=',orpm=850'))
    send(device, record(1, 51.5, -0.1, 1))
    row = last_log(database)
    assert row['obd_rpm'] is None
    assert str(row['combined_speed']) == str(row['speed'])


# -- fault codes -------------------------------------------------------------

def active_codes(database):
    return sorted(r['code'] for r in database.all(
        'SELECT `code` FROM `dtc` WHERE `active` = 1'))


def test_dtc_report_raises_and_clears(device, database):
    send(device, 'D,P0133,P0420')
    assert active_codes(database) == ['P0133', 'P0420']

    # The report is the complete set, so a missing code has cleared.
    send(device, 'D,P0420')
    assert active_codes(database) == ['P0420']
    cleared = database.one("SELECT * FROM `dtc` WHERE `code` = 'P0133'")
    assert cleared['active'] == 0 and cleared['cleared_at'] is not None

    # "D," alone means no stored codes.  Rows are kept as history.
    send(device, 'D,')
    assert active_codes(database) == []
    assert database.one('SELECT COUNT(*) AS n FROM `dtc`')['n'] == 2


def test_dtc_report_drops_junk_codes(device, database):
    send(device, 'D,P0133,bogus,X9999')
    assert active_codes(database) == ['P0133']


def test_sticky_fields_carry_forward(device, database):
    # The device sends these only when they change; every row still has to be
    # self-describing or a query over history is full of holes.
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',mcc=234;mnc=10;lac=1a;cid=ff;rat=CATM1,fw=0.4.12'))
    send(device, record(1, 51.5, -0.1, 0))

    row = last_log(database)
    assert row['mcc'] == '234'
    assert row['cid'] == 'ff'
    assert row['rat'] == 'CATM1'
    assert row['fw'] == '0.4.12'


def test_board_is_stored_beside_the_version(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,bd=v4.0p1+kline'))

    row = last_log(database)
    assert (row['fw'], row['board']) == ('0.4.97', 'v4.0p1+kline')


def test_board_carries_forward_while_the_version_is_the_same(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,bd=v4.0p1+kline'))
    send(device, record(1, 51.5, -0.1, 0))

    row = last_log(database)
    assert (row['fw'], row['board']) == ('0.4.97', 'v4.0p1+kline')


def test_board_is_not_carried_onto_another_version(device, database):
    # A build too old to report a board must leave its rows empty, not
    # wearing the one before it: the unit may have changed boards.
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,bd=v4.0p1+kline'))
    send(device, record(1, 51.5, -0.1, 0, extras=',fw=0.4.98'))
    send(device, record(2, 51.5, -0.1, 0))

    row = last_log(database)
    assert (row['fw'], row['board']) == ('0.4.98', None)


def test_board_comes_from_the_published_image_when_the_firmware_sends_none(device, database, fw_dir):
    # 0.4.97 predates bd=: the image says which board it was made for.
    with open(os.path.join(fw_dir, 'l0destar-0.4.97-%s.bin' % device['imei']), 'wb') as f:
        f.write(b'\x00v4.3\x00v4.0p1+kline\x00')
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97'))
    send(device, record(1, 51.5, -0.1, 0))

    rows = database.all('SELECT `board` FROM `log` ORDER BY `id`')
    assert [r['board'] for r in rows] == ['v4.0p1+kline'] * 2


def test_a_board_the_device_reports_wins_over_the_image(device, database, fw_dir):
    with open(os.path.join(fw_dir, 'l0destar-0.4.97-%s.bin' % device['imei']), 'wb') as f:
        f.write(b'\x00v4.0+kline\x00')
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,bd=v4.0p1+kline'))

    assert last_log(database)['board'] == 'v4.0p1+kline'


def test_unusable_board_is_dropped_and_the_record_still_stores(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,bd=v4.0p1+kline'))
    send(device, record(1, 51.5, -0.1, 0, extras=',bd=' + 'x' * 40))

    rows = database.all('SELECT `fw`, `board` FROM `log` ORDER BY `id`')
    assert [(r['fw'], r['board']) for r in rows] == [('0.4.97', 'v4.0p1+kline')] * 2


# -- the built tunable values (tb=) ----------------------------------------------

def test_built_tunables_are_stored_on_the_device(device, database):
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',fw=0.4.97,bd=v4.0p1,tb=xtt:8;xoa:a>1|b<2;xds:0'))

    assert (db.lookup_device(imei=device['imei'])['tunables_built']
            == 'xtt:8;xoa:a>1|b<2;xds:0')


def test_unparseable_built_tunables_leave_the_row_alone(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',tb=xtt:8'))
    send(device, record(1, 51.5, -0.1, 0, extras=',tb=junk;zzz:1;xtt:x'))

    assert db.lookup_device(imei=device['imei'])['tunables_built'] == 'xtt:8'
    assert last_log(database) is not None


def test_a_record_with_deferred_wakes_is_stored(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',pd=5'))

    assert last_log(database) is not None


def test_power_saving_tunables_reach_the_reply(client, device, database, bearer):
    posted = client.post('/api/1.0/config', headers=bearer, json={
        'imei': device['imei'], 'xsp': 1, 'xsr': -140, 'xsb': 13000,
        'xsd': 1000, 'xsm': 86400, 'xlh': -140})
    assert posted.get_json()['status'] == 'ok'

    row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert (',tu=xsp:1;xsr:-140;xsb:13000;xsd:1000;xsm:86400;xlh:-140,'
            in telemetry.build_response(row, db.web, logs.udp))


# -- the version on the device row -------------------------------------------

def fresh(device):
    """The device as the next request reads it, not the dict the last one
    left behind."""
    return db.lookup_device(imei=device['imei'])


def stored(device):
    row = fresh(device)
    return row['fw'], row['board']


@pytest.fixture
def version_writes(monkeypatch):
    """The UPDATEs of the device row's version, as they are issued."""
    issued = []
    real = db.web.query

    def spy(sql, *args, **kwargs):
        if sql.startswith('UPDATE `device` SET `fw`'):
            issued.append(args[0] if args else None)
        return real(sql, *args, **kwargs)

    monkeypatch.setattr(db.web, 'query', spy)
    return issued


def test_the_device_row_takes_the_version_a_record_reports(device, database):
    assert stored(device) == (None, None)
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.98,bd=v4.0p1+kline'))
    assert stored(device) == ('0.4.98', 'v4.0p1+kline')


def test_the_device_row_follows_the_unit_to_a_new_version(device, database):
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0+kline'))
    send(fresh(device), record(1, 51.5, -0.1, 0, extras=',fw=0.4.98,bd=v4.0p1+kline'))
    assert stored(device) == ('0.4.98', 'v4.0p1+kline')


def test_the_device_row_follows_the_board_alone_changing(device, database):
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0+kline'))
    send(fresh(device), record(1, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0p1+kline'))
    assert stored(device) == ('0.4.96', 'v4.0p1+kline')


def test_the_device_row_is_written_only_when_the_version_changes(device, database, version_writes):
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0p1+kline'))
    assert len(version_writes) == 1

    # Carried forward on the rows after it, and repeated by a settings sync.
    send(fresh(device), record(1, 51.5, -0.1, 0), record(2, 51.5, -0.1, 0))
    send(fresh(device), record(3, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0p1+kline'))
    assert len(version_writes) == 1

    send(fresh(device), record(4, 51.5, -0.1, 0, extras=',fw=0.4.98,bd=v4.0p1+kline'))
    assert len(version_writes) == 2
    assert stored(device) == ('0.4.98', 'v4.0p1+kline')


def test_a_batch_writes_the_device_row_once(device, database, version_writes):
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0p1+kline'),
         record(1, 51.5, -0.1, 0), record(2, 51.5, -0.1, 0))
    assert len(version_writes) == 1


def test_a_version_with_no_known_board_keeps_the_last_board(device, database, fw_dir):
    # The device row holds the last board the unit named; it is the log row,
    # kept per record, that is left empty for a build that names none.
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.96,bd=v4.0p1+kline'))
    send(fresh(device), record(1, 51.5, -0.1, 0, extras=',fw=0.4.97'))

    assert stored(device) == ('0.4.97', 'v4.0p1+kline')
    assert last_log(database)['board'] is None


def test_a_board_set_by_hand_survives_a_unit_that_reports_none(device, database, fw_dir, version_writes):
    database.query("UPDATE `device` SET `board` = 'v4.0+kline' WHERE `id` = %s", (device['id'],))
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.0'))
    send(fresh(device), record(1, 51.5, -0.1, 0), record(2, 51.5, -0.1, 0))

    assert stored(device) == ('0.4.0', 'v4.0+kline')
    assert len(version_writes) == 1         # not rewritten for want of a board to compare


def test_the_device_row_takes_the_board_from_the_published_image(device, database, fw_dir):
    with open(os.path.join(fw_dir, 'l0destar-0.4.97-%s.bin' % device['imei']), 'wb') as f:
        f.write(b'\x00v4.3\x00v4.0p1+kline\x00')
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.97'))
    assert stored(device) == ('0.4.97', 'v4.0p1+kline')


def test_a_unit_that_reports_no_version_leaves_the_row_empty(device, database, version_writes):
    send(fresh(device), record(0, 51.5, -0.1, 0), record(1, 51.5, -0.1, 0))
    assert stored(device) == (None, None)
    assert version_writes == []


def test_a_late_record_does_not_move_the_device_row(device, database):
    # A backlog flushed behind the live record can carry the version from
    # before an update.  The row it makes is still the one that ran then.
    send(fresh(device), record(1, 51.5, -0.1, 0, extras=',rid=101,fw=0.4.98,bd=v4.0p1+kline'))
    send(fresh(device), record(0, 51.5, -0.1, 0, extras=',rid=100,fw=0.4.96,bd=v4.0+kline,age=35'))

    assert stored(device) == ('0.4.98', 'v4.0p1+kline')
    late = database.one('SELECT `fw`, `board` FROM `log` WHERE `rec_id` = 100')
    assert (late['fw'], late['board']) == ('0.4.96', 'v4.0+kline')


def test_a_record_with_no_version_never_blanks_the_row(device, database):
    # Nothing to carry forward from, as after the log was emptied.
    database.query("UPDATE `device` SET `fw` = '0.4.98', `board` = 'v4.0p1+kline' WHERE `id` = %s",
                   (device['id'],))
    send(fresh(device), record(0, 51.5, -0.1, 0))
    assert stored(device) == ('0.4.98', 'v4.0p1+kline')


def test_a_failed_version_write_does_not_stop_the_update_being_confirmed(device, database, monkeypatch):
    # The write is bookkeeping: what comes after the record, here the update
    # being seen running, must still happen.
    database.query("UPDATE `device` SET `fw_staged` = '0.4.98', `fw_staged_at` = NOW() WHERE `id` = %s",
                   (device['id'],))
    real = db.web.query

    def refuse(sql, *args, **kwargs):
        if sql.startswith('UPDATE `device` SET `fw`'):
            raise RuntimeError('database went away')
        return real(sql, *args, **kwargs)

    monkeypatch.setattr(db.web, 'query', refuse)
    response = send(fresh(device), record(0, 51.5, -0.1, 0, extras=',fw=0.4.98,bd=v4.0p1+kline'))

    assert response.startswith('1,')
    assert last_log(database)['fw'] == '0.4.98'
    assert fresh(device)['fw_staged'] is None


def test_per_packet_fields_do_not_carry_forward(device, database):
    # A stale accelerometer reading copied onto a later row would be
    # indistinguishable from a real one.
    send(device, record(0, 51.5, -0.1, 0, extras=',vs=4.54;it=30.2;ax=100'))
    send(device, record(1, 51.5, -0.1, 0))

    row = last_log(database)
    assert row['vsys'] is None
    assert row['imu_temp'] is None
    assert row['accel_x'] is None


def test_malformed_record_does_not_lose_the_batch(device, database):
    # The device already spent the radio time; dropping good fixes because one
    # neighbour was malformed is the worse outcome.
    before = database.one('SELECT COUNT(*) c FROM `log`')['c']
    send(device, 'garbage', record(0, 51.5, -0.1, 0), 'also,bad')
    assert database.one('SELECT COUNT(*) c FROM `log`')['c'] == before + 1


# -- copies and late records ------------------------------------------------
# The device holds a datagram's records until the reply to it comes back and
# sends them again if it never does, marking anything sent long after it was
# built with age=<seconds>.

def rows(database):
    return database.all('SELECT * FROM `log` ORDER BY `id`')


def restamp(database, rec_id, seconds_ago):
    """Put a stored row back in time, the way a drive's rows are spread out
    in reality rather than a few milliseconds apart as in a test."""
    database.query(
        'UPDATE `log` SET `timestamp` = NOW(6) - INTERVAL %s SECOND '
        'WHERE `rec_id` = %s', (seconds_ago, rec_id))


def test_copy_of_a_record_is_dropped(device, database):
    # The first datagram arrived; its reply did not, so the device sent the
    # record again.  Answered, stored once.
    line = record(0, 51.5, -0.1, 1, extras=',rid=100')
    send(device, line)
    response = send(device, line + ',age=40')
    assert len(rows(database)) == 1
    assert response.startswith('1,')


def test_record_without_an_id_is_never_a_copy(device, database):
    line = record(0, 51.5, -0.1, 1)
    send(device, line)
    send(device, line)
    assert len(rows(database)) == 2


def test_same_id_at_another_time_is_not_a_copy(device, database):
    # ids restart at a random seed each boot, so an id alone can repeat.
    send(device, record(0, 51.5, -0.1, 1, extras=',rid=100'))
    send(device, record(1, 51.5, -0.1, 1, extras=',rid=100'))
    assert len(rows(database)) == 2


def test_late_record_is_filed_at_its_build_time(device, database):
    send(device, record(1, 51.5, -0.1, 1, extras=',rid=101'))
    send(device, record(0, 51.5, -0.1, 1, extras=',rid=100,age=35'))
    late = database.one('SELECT * FROM `log` WHERE `rec_id` = 100')
    now = database.one('SELECT NOW(6) AS n')['n']
    assert 33 <= (now - late['timestamp']).total_seconds() <= 40


def test_late_ignition_on_raises_no_alert_or_journey(device, database, monkeypatch):
    # 11:50 on 2026-09-27: the last position went missing, the ignition-off
    # record behind it arrived, and the position was sent again after it.
    alerts = []
    monkeypatch.setattr(telemetry.notify, 'send',
                        lambda message, **kw: alerts.append(message))
    database.query('UPDATE `device` SET `alarm` = 1, `alert_dropout_s` = 0 WHERE `id` = %s', (device['id'],))
    device = db.lookup_device(imei=device['imei'])

    send(device, record(0, 51.50, -0.1, 0, extras=',rid=1'))
    send(device, record(1, 51.50, -0.1, 1, extras=',rid=2'))
    send(device, record(2, 51.51, -0.1, 1, extras=',rid=3'))
    send(device, record(4, 51.52, -0.1, 0, extras=',rid=5'))
    assert len(alerts) == 1                      # the real ignition-on
    assert last_journey(database)['end_time'] is not None

    send(device, record(3, 51.515, -0.1, 1, extras=',rid=4,age=20'))
    late = database.one('SELECT * FROM `log` WHERE `rec_id` = 4')
    assert not late['powered_on']
    assert len(alerts) == 1
    journey = last_journey(database)
    assert journey['end_time'] is not None
    assert database.one('SELECT COUNT(*) c FROM `journey`')['c'] == 1


def test_held_ignition_off_closes_the_journey_when_it_happened(device, database):
    # An ignition-off recorded during an outage and sent when the network
    # came back is still the latest state: the journey ends at its time.
    send(device, record(0, 51.50, -0.1, 1, extras=',rid=1'))
    send(device, record(1, 51.51, -0.1, 1, extras=',rid=2'))
    restamp(database, 1, 200)
    restamp(database, 2, 190)
    send(device, record(2, 51.52, -0.1, 0, extras=',rid=3,age=120'))

    journey = last_journey(database)
    now = database.one('SELECT NOW(6) AS n')['n']
    assert journey['end_time'] is not None
    assert 115 <= (now - journey['end_time']).total_seconds() <= 125


def test_journey_miles_follow_time_not_arrival(device, database):
    # A record sent again mid-drive arrives after later ones; summed in
    # arrival order it would add a detour back to where the car had been.
    send(device, record(0, 51.50, -0.1, 1, extras=',rid=1'))
    send(device, record(1, 51.51, -0.1, 1, extras=',rid=2'))
    send(device, record(3, 51.53, -0.1, 1, extras=',rid=4'))
    restamp(database, 1, 50)
    restamp(database, 2, 40)
    restamp(database, 4, 20)
    send(device, record(2, 51.52, -0.1, 1, extras=',rid=3,age=30'))
    send(device, record(4, 51.54, -0.1, 0, extras=',rid=5'))

    # 51.50 to 51.54 is about 4.45 km, 2.77 miles; in arrival order it
    # would read 4.1.
    assert 2.6 <= float(last_journey(database)['miles']) <= 2.9


def test_late_record_leaves_settings_alone(device, database):
    send(device, record(1, 51.5, -0.1, 1, extras=',rid=11'))
    send(device, record(0, 51.5, -0.1, 1, extras=',rid=10,int=60,age=60'))
    assert db.lookup_device(imei=device['imei'])['int'] == 3600


# -- journeys ----------------------------------------------------------------

def test_journey_opens_on_ignition(device, database):
    send(device, record(0, 51.5, -0.1, 0))
    send(device, record(1, 51.5, -0.1, 1))

    row = last_log(database)
    assert row['powered_on'] == 1
    journey = last_journey(database)
    assert journey['end_time'] is None
    assert journey['start_log_id'] == row['id']


def test_journey_closes_with_distance(device, database):
    send(device, record(0, 51.50, -0.1, 0))
    send(device, record(1, 51.50, -0.1, 1))
    send(device, record(2, 51.51, -0.1, 1, speed=48.0))
    send(device, record(3, 51.52, -0.1, 1, speed=48.0))
    send(device, record(4, 51.53, -0.1, 0))

    journey = last_journey(database)
    assert journey['end_time'] is not None
    assert journey['end_log_id'] is not None
    # 51.50 to 51.53 is about 3.34 km, roughly 2.07 miles.
    assert 1.9 <= float(journey['miles']) <= 2.2


def test_restart_within_window_continues_the_journey(device, database):
    # A fuel stop or a stop-start engine cycle should not fragment history.
    send(device, record(0, 51.50, -0.1, 0))
    send(device, record(1, 51.50, -0.1, 1))
    send(device, record(2, 51.52, -0.1, 0))
    send(device, record(3, 51.52, -0.1, 1))

    assert database.one('SELECT COUNT(*) c FROM `journey`')['c'] == 1
    assert last_journey(database)['end_time'] is None


# -- settings and commands ---------------------------------------------------

def test_device_settings_are_mirrored(device, database):
    response = send(device, record(0, 51.5, -0.1, 0,
                                   extras=',ri=1;int=900;ao=1;ma=0'))
    updated = db.lookup_device(imei=device['imei'])
    assert (updated['int'], updated['movement_alarm']) == (900, 0)
    assert response.startswith('1,900,0')


def keyed(response):
    """The name=value fields of a reply, after its interval and movement alarm."""
    return dict(field.split('=', 1) for field in response.split(',')[3:] if '=' in field)


def test_backup_interval_rides_every_reply(device, database):
    # Zero is sent too, so that clearing it reaches a device holding the old one.
    assert keyed(send(device, record(0, 51.5, -0.1, 0)))['backup'] == '0'

    database.query('UPDATE `device` SET `backup_int` = 1800 WHERE `id` = %s',
                   (device['id'],))
    for minute in (1, 2):
        response = send(device, record(minute, 51.5, -0.1, 0))
        assert keyed(response)['backup'] == '1800'
        assert 'track=' not in response        # the track-mode switch is gone

    # The device does not report it back, so nothing it sends can change it.
    send(device, record(3, 51.5, -0.1, 0, extras=',int=900;ma=1;backup=60'))
    updated = db.lookup_device(imei=device['imei'])
    assert (updated['int'], updated['backup_int']) == (900, 1800)


NIGHTS = [{'days': [0, 1, 2, 3, 4, 5, 6], 'from': '22:00', 'to': '06:00', 'int': 7200}]


@pytest.fixture
def london_at(monkeypatch):
    import datetime
    import zoneinfo

    def set_time(*when):
        moment = datetime.datetime(*when, tzinfo=zoneinfo.ZoneInfo('Europe/London'))
        monkeypatch.setattr(interval_schedule, 'local_now', lambda: moment)
    return set_time


def test_the_reply_interval_follows_the_schedule(device, database, london_at):
    database.query('UPDATE `device` SET `int` = 900, `interval_schedule` = %s '
                   'WHERE `id` = %s',
                   (interval_schedule.dumps(NIGHTS), device['id']))
    london_at(2026, 11, 10, 12, 0)
    assert send(device, record(0, 51.5, -0.1, 0)).startswith('1,900,')
    london_at(2026, 11, 10, 23, 0)
    assert send(device, record(1, 51.5, -0.1, 0)).startswith('1,7200,')
    # Cut short at the start of the 900 s period.
    london_at(2026, 11, 10, 5, 45)
    assert send(device, record(2, 51.5, -0.1, 0)).startswith('1,%d,'
                                                              % (15 * 60 + interval_schedule.SLACK_S))
    # What was sent is filed as applied.
    assert db.lookup_device(imei=device['imei'])['ap_int'] == 15 * 60 + interval_schedule.SLACK_S


def test_a_reported_interval_does_not_overwrite_the_base_of_a_schedule(
        device, database, london_at):
    database.query('UPDATE `device` SET `int` = 900, `interval_schedule` = %s '
                   'WHERE `id` = %s',
                   (interval_schedule.dumps(NIGHTS), device['id']))
    london_at(2026, 11, 10, 23, 0)
    send(device, record(0, 51.5, -0.1, 0, extras=',ri=1;int=7200'))
    assert db.lookup_device(imei=device['imei'])['int'] == 900


def test_schedule_config_round_trip(client, device, database, bearer):
    url = '/api/1.0/config?imei=%s' % device['imei']
    first = client.get(url, headers=bearer).get_json()
    assert first['isch'] is None
    assert first['interval_now'] == first['int'] == 3600

    posted = client.post('/api/1.0/config', headers=bearer,
                         json={'imei': device['imei'], 'isch': NIGHTS})
    assert posted.get_json()['status'] == 'ok'
    again = client.get(url, headers=bearer).get_json()
    assert again['isch'] == NIGHTS
    assert again['int'] == 3600           # the plain interval is untouched
    events = database.all('SELECT `text` FROM `device_event` ORDER BY `id`')
    assert events[-1]['text'] == 'Report schedule set (1 rule)'

    client.post('/api/1.0/config', headers=bearer,
                json={'imei': device['imei'], 'isch': None})
    assert client.get(url, headers=bearer).get_json()['isch'] is None
    assert db.lookup_device(imei=device['imei'])['interval_schedule'] is None
    events = database.all('SELECT `text` FROM `device_event` ORDER BY `id`')
    assert events[-1]['text'] == 'Report schedule cleared'

    client.post('/api/1.0/config', headers=bearer,
                json={'imei': device['imei'], 'isch': NIGHTS})
    client.post('/api/1.0/config', headers=bearer,
                json={'imei': device['imei'], 'isch': []})
    assert db.lookup_device(imei=device['imei'])['interval_schedule'] is None


@pytest.mark.parametrize('bad', [
    'nonsense', [{'days': [7], 'from': '00:00', 'to': '01:00', 'int': 60}],
    [{'days': [0], 'from': '00:00', 'to': '01:00', 'int': 5}],
    [{'days': [0], 'from': '0:00', 'to': '01:00', 'int': 60}],
    NIGHTS * 9,
])
def test_a_bad_schedule_is_refused_with_a_message(client, device, bad, bearer):
    response = client.post('/api/1.0/config', headers=bearer,
                           json={'imei': device['imei'], 'isch': bad})
    assert response.status_code == 400
    assert 'interval schedule' in response.get_json()['message']
    assert db.lookup_device(imei=device['imei'])['interval_schedule'] is None


def test_schedule_command_sets_the_column_and_is_not_queued(client, device, database, bearer):
    import json
    text = json.dumps(NIGHTS, separators=(',', ':')).replace(',', '|')
    response = client.post('/api/1.0/command', headers=bearer,
                           json={'imei': device['imei'],
                                 'command': 'interval_schedule=%s,locate' % text})
    assert response.get_json()['status'] == 'ok'
    assert interval_schedule.loads(
        db.lookup_device(imei=device['imei'])['interval_schedule']) == NIGHTS
    assert [r['command'] for r in database.all('SELECT `command` FROM `command`')] == ['locate']

    refused = client.post('/api/1.0/command', headers=bearer,
                          json={'imei': device['imei'],
                                'command': 'interval_schedule=[{"days":[9]}]'})
    assert refused.status_code == 400
    client.post('/api/1.0/command', headers=bearer,
                json={'imei': device['imei'], 'command': 'interval_schedule=default'})
    assert db.lookup_device(imei=device['imei'])['interval_schedule'] is None


def test_commands_are_delivered_once(device, database):
    # At-most-once by design: re-queueing is safer than replaying a poweroff.
    for command in ('locate', 'reboot'):
        database.query(
            'INSERT INTO `command` (`device_id`, `timestamp`, `command`) '
            'VALUES (%s, NOW(6), %s)', (device['id'], command))

    response = send(device, record(0, 51.5, -0.1, 0))
    assert 'locate' in response and 'reboot' in response
    assert database.one('SELECT COUNT(*) c FROM `command`')['c'] == 0

    assert 'locate' not in send(device, record(1, 51.5, -0.1, 0))


def test_fota_indication(device, database, published_for_device):
    assert ',fota=0.4.12' in send(device, record(0, 51.5, -0.1, 0))


# -- API ---------------------------------------------------------------------

def test_endpoints_require_auth(client, device):
    assert client.get('/').status_code == 302
    assert client.get('/track').status_code == 302
    assert client.get('/api/1.0/carpos').status_code == 302
    assert client.post('/api/1.0/command', json={}).status_code == 401
    assert client.get('/api/1.0/config').status_code == 401
    assert client.get('/api/1.0/config',
                      headers={'Authorization': 'Bearer wrong'}).status_code == 401


def test_config_round_trip(client, device, database, bearer):
    response = client.get('/api/1.0/config?imei=%s' % device['imei'], headers=bearer)
    assert response.get_json()['int'] == 3600

    client.post('/api/1.0/config',
                json={'imei': device['imei'], 'int': 1800}, headers=bearer)
    assert db.lookup_device(imei=device['imei'])['int'] == 1800


def test_backup_interval_config_round_trip(client, device, database, bearer):
    response = client.get('/api/1.0/config?imei=%s' % device['imei'], headers=bearer)
    assert response.get_json()['backup'] == 0

    posted = client.post('/api/1.0/config',
                         json={'imei': device['imei'], 'backup': 900}, headers=bearer)
    assert posted.get_json()['status'] == 'ok'
    row = db.lookup_device(imei=device['imei'])
    assert (row['backup_int'], row['int']) == (900, 3600)

    response = client.get('/api/1.0/config?imei=%s' % device['imei'], headers=bearer)
    assert response.get_json()['backup'] == 900


def test_backup_interval_command_sets_the_column_and_is_not_queued(
        client, device, database, bearer):
    # Every reply carries it, so a queued copy would only be undone by the next.
    response = client.post('/api/1.0/command', headers=bearer,
                           json={'imei': device['imei'],
                                 'command': 'backup_interval=1200,locate'})
    assert response.get_json()['status'] == 'ok'
    assert db.lookup_device(imei=device['imei'])['backup_int'] == 1200
    queued = database.all('SELECT `command` FROM `command`')
    assert [row['command'] for row in queued] == ['locate']

    client.post('/api/1.0/command', headers=bearer,
                json={'imei': device['imei'], 'command': 'backup_interval=0'})
    assert db.lookup_device(imei=device['imei'])['backup_int'] == 0
    assert database.one('SELECT COUNT(*) c FROM `command`')['c'] == 1


def test_conflicting_commands_are_deduped(client, device, database, bearer):
    # Queuing locate twice should not make the device send two positions.
    client.post('/api/1.0/command',
                json={'imei': device['imei'], 'command': 'locate'}, headers=bearer)
    client.post('/api/1.0/command',
                json={'imei': device['imei'], 'command': 'locatenow'}, headers=bearer)
    assert database.one('SELECT COUNT(*) c FROM `command`')['c'] == 1


def test_server_side_settings_are_not_queued(client, device, database, bearer):
    # Alerting on ignition is the server's job; queuing it would spend radio
    # time to no purpose.
    client.post('/api/1.0/command',
                json={'imei': device['imei'], 'command': 'alarm=1'}, headers=bearer)
    assert db.lookup_device(imei=device['imei'])['alarm'] == 1
    assert database.one('SELECT COUNT(*) c FROM `command`')['c'] == 0


def test_unknown_device_rejected(client, bearer, device):
    response = client.post('/api/1.0/command',
                           json={'imei': '999999999999999', 'command': 'locate'},
                           headers=bearer)
    assert response.get_json()['status'] == 'error'


def test_browser_endpoints(client, device, database, logged_in):
    send(device, record(0, 51.50, -0.1, 0, extras=',mcc=234;mnc=10;fw=0.4.12'))
    send(device, record(1, 51.50, -0.1, 1))
    send(device, record(2, 51.53, -0.1, 0))

    position = client.get('/api/1.0/carpos').get_json()['position']
    assert position['latitude'] == 51.53
    assert position['operator'] == 'Test Network'

    journeys = client.get('/api/1.0/journeys').get_json()['journeys']
    assert len(journeys) == 1

    points = client.get('/api/1.0/journey/%d/points' % journeys[0]['id']).get_json()['points']
    assert len(points) >= 2
    assert points[0]['operator'] == 'Test Network'

    status = client.get('/api/1.0/status?imei=%s' % device['imei']).get_json()
    assert status['firmware'] == '0.4.12'


def test_gap_is_filled_from_the_motion_through_it(client, device, database, logged_in):
    # Two fixes 12.4 s apart either side of a right turn, the second carrying
    # the motion between them: the replay gets the turn, dashed, between
    # them, rather than a straight line across the corner.
    from test_deadreckon import drive, encode, latlon, right_turn

    gap = 12.4
    _, truth = drive(gap, lambda t: 30.0, right_turn)
    raw = encode(gap, [30.0] * 13 + [30.0], [h - truth[0][2] for _, _, h, _ in truth])
    (ax, ay, ah, _), (bx, by, bh, _) = truth[0], truth[-1]

    def line(stamp, x, y, heading, ign, extras):
        lat, lon = latlon(x, y)
        return ('03/10/26,%s+00,%.6f,%.6f,30.00,40.00,%.2f,9,9,13.90,%d,500,0%s'
                % (stamp, lat, lon, heading % 360, ign, extras))

    send(device, line('21:30:00.000000', ax, ay, ah, 0, ',rid=10,mcc=234;mnc=10'))
    send(device, line('21:30:04.000000', ax, ay, ah, 1, ',rid=11,ospd=0'))
    send(device, line('21:30:05.000000', ax, ay, ah, 1, ',rid=12,ospd=30'))
    send(device, line('21:30:17.400000', bx, by, bh, 1, ',rid=13,ospd=30,mv=' + raw))
    send(device, line('21:30:30.000000', bx, by, bh, 0, ',rid=14'))

    assert last_log(database)['ignition_state'] == 0
    stored = database.one('SELECT `motion` FROM `log` WHERE `rec_id` = 13')
    assert stored['motion'] == raw

    journeys = client.get('/api/1.0/journeys').get_json()['journeys']
    points = client.get('/api/1.0/journey/%d/points' % journeys[0]['id']).get_json()['points']
    filled = [p for p in points if p.get('dr')]
    assert len(filled) == 12
    # Between the two fixes, in order, and through the corner rather than
    # along the chord: the turn is 90 degrees, so its middle is well off it.
    first = next(i for i, p in enumerate(points) if p.get('dr'))
    assert points[first - 1]['latitude'] == round(latlon(ax, ay)[0], 6)
    assert not points[first + 12].get('dr')
    headings = [p['heading'] for p in filled]
    assert headings[0] == pytest.approx(ah % 360, abs=3)
    assert headings[-1] == pytest.approx(bh % 360, abs=3)


def test_map_page_renders(client, device, database, logged_in):
    send(device, record(0, 51.5, -0.1, 0, extras=',mcc=234;mnc=10'))
    response = client.get('/track')
    assert response.status_code == 200
    assert b'AB12CDE' in response.data


def test_map_page_runs_no_inline_script(client, device, database, logged_in):
    # deploy/nginx.conf.example allows scripts only from files, so an inline
    # <script> would silently never run.
    page = client.get('/track').get_data(as_text=True)
    assert re.search(r'<script(?![^>]*\bsrc=)[^>]*>', page) is None
    assert 'data-maps="0"' in page      # no key configured in the tests


def test_map_page_survives_a_device_with_no_records(client, device, database, logged_in):
    # This is the first thing a new deployment sees.
    database.query("INSERT INTO `device` (`imei`, `name`) VALUES ('350000000000001', 'New')")
    assert client.get('/track?imei=350000000000001').status_code == 200


# -- GNSS backup supply changes (bk=) -----------------------------------------

def backup_state(database, device):
    return database.one('SELECT `gnss_backup`, `gnss_backup_at` FROM `device` '
                        'WHERE `id` = %s', (device['id'],))


def test_newest_backup_change_is_kept_on_the_device(device, database):
    # A midnight cut-off is reported by the key-on hours later: the newest
    # change wins, dated by the record's own time minus the age.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100,bk=0:30600|1:5'))
    row = backup_state(database, device)
    assert row['gnss_backup'] == 1 and row['gnss_backup_at']


def test_the_reply_carries_the_backup_state_once_known(device, database):
    from tracker import db, logs, telemetry

    reply = telemetry.process_lines(device, [record(0, 51.5, -0.1, 0)],
                                    '203.0.113.7', db.web, logs.udp)
    assert 'gb=' not in reply
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100,bk=0:5'))
    row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert telemetry.build_response(row, db.web, logs.udp).endswith(',gb=0,gw=off')


def test_gnss_off_window_api_round_trip(client, device, database, bearer):
    base = '/api/1.0/config?imei=%s' % device['imei']
    got = client.get(base, headers=bearer).get_json()
    assert (got['gw'], got['gwf'], got['gwt']) == (0, 0, 7)

    posted = client.post('/api/1.0/config', headers=bearer,
                         json={'imei': device['imei'], 'gw': 1, 'gwf': 22, 'gwt': 6})
    assert posted.get_json()['status'] == 'ok'
    row = db.lookup_device(imei=device['imei'])
    assert (row['gnss_off_window'], row['gnss_off_hour_from'],
            row['gnss_off_hour_to']) == (1, 22, 6)
    got = client.get(base, headers=bearer).get_json()
    assert (got['gw'], got['gwf'], got['gwt']) == (1, 22, 6)
    events = [r['text'] for r in database.all('SELECT `text` FROM `device_event`')]
    assert 'GNSS backup off window on' in events
    assert 'GNSS backup off window starts at 22:00' in events
    assert 'GNSS backup off window ends at 06:00' in events

    listed = client.get('/api/1.0/devices', headers=bearer)
    if listed.status_code == 200:
        mine = [d for d in listed.get_json()['devices'] if d['imei'] == device['imei']]
        assert mine[0]['gnss_off_hour_from'] == 22


def test_gnss_off_window_command_sets_columns_and_is_not_queued(
        client, device, database, bearer):
    response = client.post('/api/1.0/command', headers=bearer, json={
        'imei': device['imei'],
        'command': 'gnss_off_window=1,gnss_off_hour_from=1,gnss_off_hour_to=5,locate'})
    assert response.get_json()['status'] == 'ok'
    row = db.lookup_device(imei=device['imei'])
    assert (row['gnss_off_window'], row['gnss_off_hour_from'],
            row['gnss_off_hour_to']) == (1, 1, 5)
    assert [r['command'] for r in database.all('SELECT `command` FROM `command`')] == ['locate']


@pytest.mark.parametrize('body, message', [
    ({'gw': 2}, 'gw must be a whole number from 0 to 1'),
    ({'gwf': 24}, 'gwf must be a whole number from 0 to 23'),
    ({'gwt': -1}, 'gwt must be a whole number from 0 to 23'),
])
def test_gnss_off_window_config_range_errors(client, device, bearer, body, message):
    response = client.post('/api/1.0/config', headers=bearer,
                           json=dict(body, imei=device['imei']))
    assert response.status_code == 400
    assert response.get_json()['message'] == message


def test_gnss_off_window_command_range_error(client, device, bearer):
    response = client.post('/api/1.0/command', headers=bearer, json={
        'imei': device['imei'], 'command': 'gnss_off_hour_to=24'})
    assert response.status_code == 400


def test_the_reply_carries_the_off_window_after_gb(device, database):
    database.query('UPDATE `device` SET `gnss_backup` = 1, `gnss_off_window` = 1, '
                   '`gnss_off_hour_from` = 3, `gnss_off_hour_to` = 5 WHERE `id` = %s',
                   (device['id'],))
    row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    reply = telemetry.build_response(row, db.web, logs.udp)
    assert reply.endswith(',gb=1,gw=%s' % telemetry.gnss_off_window_token(row))


def test_unusable_backup_change_is_skipped_on_its_own(device, database):
    send(device, record(0, 51.5, -0.1, 0,
                        extras=',rid=100,bk=2:5|x:y|1:-3|0:60'))
    assert backup_state(database, device)['gnss_backup'] == 0
    assert last_log(database)['rec_id'] == 100


def test_applied_settings_and_acks_are_kept_on_the_device_row(device, database):
    from tracker import db, logs, telemetry

    line = record(0, 51.5, -0.1, 0) + ',ap=3600:1:900:0,ak=locatenow'
    telemetry.process_lines(device, [line], '203.0.113.7', db.web, logs.udp)
    row = database.one('SELECT `ap_int`, `ap_ma`, `ap_backup`, `ap_track`, `ap_at`, '
                       '`ack_cmd`, `ack_at` FROM `device` WHERE `id` = %s', (device['id'],))
    # The fourth field (the removed track mode) is read and dropped.
    assert (row['ap_int'], row['ap_ma'], row['ap_backup'], row['ap_track']) == (3600, 1, 900, None)
    assert row['ap_at'] and row['ack_at']
    assert row['ack_cmd'] == 'locatenow'

    # A unit without the track field reports three.
    line = record(1, 51.5, -0.1, 0) + ',ap=600:0:300'
    telemetry.process_lines(device, [line], '203.0.113.7', db.web, logs.udp)
    row = database.one('SELECT `ap_int`, `ap_ma`, `ap_backup` FROM `device` WHERE `id` = %s',
                       (device['id'],))
    assert (row['ap_int'], row['ap_ma'], row['ap_backup']) == (600, 0, 300)


def test_a_command_queued_too_long_ago_is_not_delivered(device, database):
    from tracker import db, logs, telemetry

    database.query('INSERT INTO `command` (`device_id`, `timestamp`, `command`) VALUES '
                   '(%s, NOW(6) - INTERVAL 7 HOUR, %s), (%s, NOW(6), %s)',
                   (device['id'], 'locatenow', device['id'], 'fota'))
    reply = telemetry.process_lines(device, [record(0, 51.5, -0.1, 0)], '203.0.113.7', db.web, logs.udp)
    assert 'fota' in reply and 'locatenow' not in reply


# -- the device event log --------------------------------------------------------

def events(database, device, kind=None):
    """(type, text) of the device's events, oldest first."""
    rows = database.all('SELECT `type`, `text` FROM `device_event` WHERE `device_id` = %s '
                        'ORDER BY `at`, `id`', (device['id'],))
    return [(r['type'], r['text']) for r in rows if kind in (None, r['type'])]


def test_ignition_changes_are_events(device, database):
    # Minutes apart is a dropout by default; this is about ignition.
    database.query('UPDATE `device` SET `alert_dropout_s` = 0 WHERE `id` = %s',
                   (device['id'],))
    device = db.lookup_device(imei=device['imei'])
    send(device, record(0, 51.5, -0.1, 0), record(1, 51.5, -0.1, 1),
         record(2, 51.5, -0.1, 1), record(3, 51.5, -0.1, 0))
    assert events(database, device) == [('ignition', 'Ignition on'), ('ignition', 'Ignition off')]


def test_a_late_ignition_record_moves_the_event_back_rather_than_adding_one(device, database):
    # The live record says on; the backlog then delivers the record, built
    # earlier, where it actually came on.
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100'))
    send(device, record(2, 51.5, -0.1, 1, extras=',rid=102'))
    send(device, record(1, 51.5, -0.1, 1, extras=',rid=101,age=30'))
    assert events(database, device, 'ignition') == [('ignition', 'Ignition on')]


def test_a_reboot_is_an_event_once(device, database):
    line = record(0, 51.5, -0.1, 0, extras=',rid=100,rst=pin+sw')
    send(device, line)
    send(device, line)                                    # the reply was lost: sent again
    assert events(database, device) == [('reboot', 'Rebooted (software)')]


def test_a_new_version_is_an_applied_event(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.96'))
    assert events(database, device) == []
    send(device, record(1, 51.5, -0.1, 0, extras=',fw=0.4.97'))
    assert events(database, device) == [('firmware', 'Firmware 0.4.97 applied')]
    send(device, record(2, 51.5, -0.1, 0, extras=',fw=0.4.96'))
    assert events(database, device)[-1] == ('firmware', 'Firmware 0.4.96 restored')


def test_staged_and_failed_updates_are_events_once(device, database):
    for _ in range(2):
        send(device, 'F,fota,staged,0.4.13,0.4.12')
    for _ in range(2):
        send(device, 'F,fota,failed,0.4.13,0.4.12')
    assert events(database, device) == [('firmware', 'Firmware 0.4.13 staged'),
                                        ('firmware', 'Firmware 0.4.13 failed, still on 0.4.12')]


def test_alerts_results_and_faults_are_events(device, database):
    send(device, 'A,0,tilt 12deg - possible tow/jack', 'A,0,google: 51.50,-0.12',
         'F,scan,0,', 'F,rep,status,ok', 'D,P0301', 'D,')
    assert events(database, device) == [
        ('other', 'Alert: tilt 12deg - possible tow/jack'), ('result', 'Location received'),
        ('result', 'Network scan result received'), ('result', 'Status result received'),
        ('other', 'Fault code P0301 raised'), ('other', 'Fault code P0301 cleared')]


def test_a_copy_of_an_alert_is_one_event(device, database):
    telemetry._alert_seen.clear()
    send(device, 'A,1,backup power: 9.03V,aid=8627')
    send(device, 'A,1,backup power: 9.03V,aid=8627')
    assert events(database, device) == [('other', 'Alert: backup power: 9.03V')]


def test_commands_collected_expired_and_acknowledged_are_events(device, database):
    database.query('INSERT INTO `command` (`device_id`, `timestamp`, `command`) VALUES '
                   '(%s, NOW(6) - INTERVAL 7 HOUR, %s), (%s, NOW(6), %s)',
                   (device['id'], 'locatenow', device['id'], 'status,fota'))
    send(device, record(0, 51.5, -0.1, 0, extras=',ak=locatenow'))
    assert sorted(events(database, device)) == sorted([
        ('command', 'Command expired: locatenow'), ('command', 'Command collected: status'),
        ('command', 'Command collected: fota'), ('command', 'Command acknowledged: locatenow')])


def test_backup_supply_changes_are_events_in_the_order_they_happened(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',rid=100,bk=0:30|1:60'))
    assert events(database, device) == [('setting', 'GNSS backup supply on'),
                                        ('setting', 'GNSS backup supply off')]
    device = db.lookup_device(imei=device['imei'])             # as the next datagram finds it
    send(device, record(1, 51.5, -0.1, 0, extras=',rid=101,bk=0:30|1:60'))      # nothing new
    assert len(events(database, device)) == 2


def test_the_api_writes_events_and_the_endpoint_reads_them(client, device, database, bearer, logged_in):
    base = '/api/1.0'
    client.post(base + '/command', headers=bearer, json={'imei': device['imei'], 'command': 'locate'})
    client.post(base + '/command', headers=bearer, json={'imei': device['imei'], 'command': 'locatenow'})
    client.post(base + '/command', headers=bearer,
                json={'imei': device['imei'], 'command': 'alarm=1,garage=0,gnssbk=1'})
    client.post(base + '/command/cancel', headers=bearer,
                json={'imei': device['imei'], 'command': 'locatenow'})
    client.post(base + '/config', headers=bearer,
                json={'imei': device['imei'], 'int': 900, 'ma': 1})
    assert events(database, device) == [
        ('command', 'Command queued: locate'), ('command', 'Command replaced: locate'),
        ('command', 'Command queued: locatenow'), ('setting', 'GNSS backup supply set to on'),
        ('setting', 'Ignition alarm on'), ('command', 'Command cancelled: locatenow'),
        ('setting', 'Report interval set to 900 s')]

    response = client.get(base + '/devices/events?device_id=%d&limit=3' % device['id'])
    body = response.get_json()
    assert response.status_code == 200 and body['status'] == 'ok'
    assert [e['text'] for e in body['events']] == [
        'Report interval set to 900 s', 'Command cancelled: locatenow',
        'Ignition alarm on']
    assert set(body['events'][0]) == {'id', 'at', 'type', 'text'}

    older = client.get(base + '/devices/events?device_id=%d&limit=2&before=%d'
                       % (device['id'], body['events'][-1]['id'])).get_json()
    assert [e['text'] for e in older['events']] == [
        'GNSS backup supply set to on', 'Command queued: locatenow']


def test_old_track_mode_flag_is_left_alone_by_an_ignition_off(device, database):
    database.query('UPDATE `device` SET `track_mode` = 1 WHERE `id` = %s', (device['id'],))
    device = db.lookup_device(imei=device['imei'])
    send(device, record(0, 51.5, -0.1, 0))
    assert events(database, device, 'setting') == []


def test_the_event_endpoint_refuses_what_it_cannot_use(client, device, logged_in):
    assert client.get('/api/1.0/devices/events?device_id=%d&limit=0' % device['id']).status_code == 400
    assert client.get('/api/1.0/devices/events?device_id=999999').get_json()['message'] == 'device not found'


def test_leds_api_round_trip(client, device, database, bearer):
    base = '/api/1.0/config?imei=%s' % device['imei']
    assert client.get(base, headers=bearer).get_json()['le'] == 1

    posted = client.post('/api/1.0/config', headers=bearer,
                         json={'imei': device['imei'], 'le': 0})
    assert posted.get_json()['status'] == 'ok'
    assert db.lookup_device(imei=device['imei'])['leds'] == 0
    assert client.get(base, headers=bearer).get_json()['le'] == 0
    events = [r['text'] for r in database.all('SELECT `text` FROM `device_event`')]
    assert 'LEDs off' in events

    row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert telemetry.build_response(row, db.web, logs.udp).endswith(',gw=off,le=0,tu=-')

    listed = client.get('/api/1.0/devices', headers=bearer)
    if listed.status_code == 200:
        mine = [d for d in listed.get_json()['devices'] if d['imei'] == device['imei']]
        assert mine[0]['leds'] == 0


def test_leds_command_sets_column_and_is_not_queued(client, device, database, bearer):
    response = client.post('/api/1.0/command', headers=bearer, json={
        'imei': device['imei'], 'command': 'leds=0,locate'})
    assert response.get_json()['status'] == 'ok'
    assert db.lookup_device(imei=device['imei'])['leds'] == 0
    assert [r['command'] for r in database.all('SELECT `command` FROM `command`')] == ['locate']


def test_leds_range_errors(client, device, bearer):
    response = client.post('/api/1.0/config', headers=bearer,
                           json={'imei': device['imei'], 'le': 2})
    assert response.status_code == 400
    assert response.get_json()['message'] == 'le must be a whole number from 0 to 1'
    response = client.post('/api/1.0/command', headers=bearer, json={
        'imei': device['imei'], 'command': 'leds=2'})
    assert response.status_code == 400


def test_tunables_api_round_trip(client, device, database, bearer):
    base = '/api/1.0/config?imei=%s' % device['imei']
    assert client.get(base, headers=bearer).get_json()['xtt'] is None

    posted = client.post('/api/1.0/config', headers=bearer, json={
        'imei': device['imei'], 'xtt': 8, 'xoa': 'coolant>=95,rpm>6500', 'xbw': 11900})
    assert posted.get_json()['status'] == 'ok'
    got = client.get(base, headers=bearer).get_json()
    assert (got['xtt'], got['xoa'], got['xbw'], got['xlw']) == (8, 'coolant>=95,rpm>6500', 11900, None)

    row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert telemetry.build_response(row, db.web, logs.udp).endswith(
        ',gw=off,le=1,tu=xtt:8;xoa:coolant>=95|rpm>6500;xbw:11900')

    cleared = client.post('/api/1.0/config', headers=bearer, json={
        'imei': device['imei'], 'xtt': None, 'xoa': None, 'xbw': None})
    assert cleared.get_json()['status'] == 'ok'
    row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
    assert telemetry.build_response(row, db.web, logs.udp).endswith(',le=1,tu=-')
    events = [r['text'] for r in database.all('SELECT `text` FROM `device_event`')]
    assert 'Tow tilt alarm set to 8 deg' in events
    assert 'Tow tilt alarm back to the built value' in events

    listed = client.get('/api/1.0/devices', headers=bearer)
    if listed.status_code == 200:
        mine = [d for d in listed.get_json()['devices'] if d['imei'] == device['imei']]
        assert mine[0]['tow_tilt_deg'] is None and 'obd_alerts' in mine[0]


def test_outputs_round_trip(client, device, database, bearer):
    """extio1/extio2 (v5.0p2): set by /command and /config, carried in tu=."""
    def reply():
        row = database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))
        return telemetry.build_response(row, db.web, logs.udp)

    posted = client.post('/api/1.0/command', headers=bearer, json={
        'imei': device['imei'], 'command': 'extio1=1'})
    assert posted.get_json()['status'] == 'ok'
    assert ',tu=xe1:1,' in reply()

    posted = client.post('/api/1.0/config', headers=bearer, json={
        'imei': device['imei'], 'xe1': None, 'xe2': 1})
    assert posted.get_json()['status'] == 'ok'
    assert ',tu=xe2:1,' in reply()
    got = client.get('/api/1.0/config?imei=%s' % device['imei'], headers=bearer).get_json()
    assert (got['xe1'], got['xe2']) == (None, 1)
    events = [r['text'] for r in database.all('SELECT `text` FROM `device_event`')]
    assert 'Output EXTIO1 on' in events and 'Output EXTIO1 cleared (off)' in events


# -- dropout and watchdog-reset alerts ---------------------------------------

def test_alert_settings_api_round_trip(client, device, database, bearer):
    base = '/api/1.0/config?imei=%s' % device['imei']
    got = client.get(base, headers=bearer).get_json()
    assert (got['alert_dropout_s'], got['alert_dropout_priority'],
            got['alert_reset'], got['alert_reset_priority']) == (30, 0, 1, 0)

    posted = client.post('/api/1.0/config', headers=bearer, json={
        'imei': device['imei'], 'alert_dropout_s': 60,
        'alert_dropout_priority': 1, 'alert_reset': 0,
        'alert_reset_priority': -1})
    assert posted.get_json()['status'] == 'ok'
    got = client.get(base, headers=bearer).get_json()
    assert (got['alert_dropout_s'], got['alert_dropout_priority'],
            got['alert_reset'], got['alert_reset_priority']) == (60, 1, 0, -1)
    texts = [r['text'] for r in database.all('SELECT `text` FROM `device_event`')]
    assert 'Dropout alert threshold set to 60 s' in texts
    assert 'Watchdog reset alerts disabled' in texts

    response = client.post('/api/1.0/command', headers=bearer, json={
        'imei': device['imei'], 'command': 'alert_dropout_s=default,alert_reset=1,locate'})
    assert response.get_json()['status'] == 'ok'
    assert db.lookup_device(imei=device['imei'])['alert_dropout_s'] == 30
    assert [r['command'] for r in database.all('SELECT `command` FROM `command`')] == ['locate']

    for body in ({'alert_dropout_s': 3}, {'alert_reset': 5},
                 {'alert_reset_priority': 3}):
        bad = client.post('/api/1.0/config', headers=bearer,
                          json=dict(body, imei=device['imei']))
        assert bad.status_code == 400

    listed = client.get('/api/1.0/devices', headers=bearer)
    if listed.status_code == 200:
        mine = [d for d in listed.get_json()['devices'] if d['imei'] == device['imei']]
        assert mine[0]['alert_dropout_s'] == 30 and mine[0]['alert_reset'] == 1


def test_dropout_alert_raised_once_stored(device, database, monkeypatch):
    alerts = []
    monkeypatch.setattr(telemetry.notify, 'send',
                        lambda message, **kw: alerts.append(message))
    telemetry._last_dropout_alert.clear()
    send(device, record(0, 51.50, -0.1, 1, extras=',rid=1'))
    send(device, record(1, 51.51, -0.1, 1, extras=',rid=2'))
    assert alerts == ['Car dropout: 60 s without data (00:00:00-00:01:00)']
    events = [r['text'] for r in database.all('SELECT `text` FROM `device_event`')]
    assert 'Dropout: 60 s without data' in events


def test_watchdog_reset_alert_once_stored(device, database, monkeypatch):
    alerts = []
    monkeypatch.setattr(telemetry.notify, 'send',
                        lambda message, **kw: alerts.append(message))
    send(device, record(0, 51.50, -0.1, 1, extras=',rid=1'))
    send(device, record(1, 51.51, -0.1, 1, extras=',rid=2,rst=wdt+isr:352'))
    assert alerts == ['Car reset: watchdog, 60 s without data']


HW = 'pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4'


def hw_events(database, device):
    return [r['text'] for r in database.all(
        "SELECT `text` FROM `device_event` WHERE `device_id` = %s AND `text` LIKE 'Hardware%%' "
        "ORDER BY `id`", (device['id'],))]


def device_hw(database, device):
    return database.one('SELECT `hw` FROM `device` WHERE `id` = %s', (device['id'],))['hw']


def test_hw_is_kept_on_the_device_row_and_never_blanked(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,bd=v4.0p1+kline,hw=' + HW))
    send(device, record(1, 51.5, -0.1, 0))

    assert device_hw(database, device) == HW
    assert hw_events(database, device) == [
        'Hardware: pm INA238, imu ASM330LHHX, fl C22817, gn MAX-M10S, mfw 2.0.4']


def test_a_changed_part_is_one_event_and_a_replay_adds_none(device, database):
    changed = HW.replace('INA238', 'INA228')
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,hw=' + HW))
    send(device, record(5, 51.5, -0.1, 0, extras=',fw=0.4.97,hw=' + changed))

    assert device_hw(database, device) == changed
    assert hw_events(database, device)[1:] == ['Hardware changed: pm INA238 -> INA228']

    # The same record handled again with the row as it was before it (the
    # event's key is the value and the record's time): no second event.
    entry = {'hw': changed, 'timestamp': '2026-12-03 12:00:00.000000',
             'gsm_timestamp': '2026-12-03 12:00:00.000000'}
    for _ in range(2):
        telemetry._note_hardware(database, {'id': device['id'], 'hw': HW}, entry)
    assert len(hw_events(database, device)) == 3
    assert hw_events(database, device)[1:] == ['Hardware changed: pm INA238 -> INA228'] * 2


def test_an_invalid_hw_is_not_stored(device, database):
    send(device, record(0, 51.5, -0.1, 0, extras=',fw=0.4.97,hw=pm:INA 238'))

    assert device_hw(database, device) is None and hw_events(database, device) == []

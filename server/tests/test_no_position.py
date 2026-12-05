"""A boot check-in carries latitude/longitude 0,0 (no saved position, before
any fix).  It must not be shown as the vehicle's position, but it still counts
as the newest record for everything else.

The helper tests need no database; the last ones are skipped without
``TRACKER_TEST_DB`` (see conftest.py).
"""

import datetime

from conftest import needs_db, record

from tracker import db, logs, telemetry
from tracker.web import devices

DEVICE = {'id': 7}


class FakeDB:
    def __init__(self, donor):
        self.donor = donor
        self.queries = []

    def one(self, sql, params=()):
        self.queries.append(sql)
        return self.donor


def checkin(**extra):
    row = {'latitude': 0, 'longitude': 0, 'altitude': 0, 'heading': 0, 'hdop': 99,
           'satellites': 0, 'cell_location': 1, 'battery_level': 12.4,
           'timestamp': datetime.datetime(2026, 12, 3, 9, 0, 0)}
    row.update(extra)
    return row


DONOR = {'latitude': 51.5, 'longitude': -0.1, 'altitude': 30, 'heading': 90,
         'hdop': 0.9, 'satellites': 12, 'cell_location': 0}


def test_exact_zero_zero_is_no_position():
    assert devices.has_no_position(checkin())
    assert devices.has_no_position(checkin(latitude='0.000000', longitude='0.000000'))
    assert devices.has_no_position(checkin(cell_location=0))   # coordinates alone decide


def test_real_and_missing_coordinates_are_not_no_position():
    assert not devices.has_no_position(checkin(latitude=51.5, longitude=-0.1))
    assert not devices.has_no_position(checkin(latitude=0, longitude=-0.1))   # on the meridian
    assert not devices.has_no_position(checkin(latitude=None, longitude=None))
    assert not devices.has_no_position({})


def test_a_positioned_row_is_returned_untouched_without_a_query():
    row = checkin(latitude=51.5, longitude=-0.1)
    fake = FakeDB(DONOR)
    assert devices.with_position(row, DEVICE, fake) is row
    assert fake.queries == []


def test_a_check_in_takes_the_last_position_and_keeps_its_own_status():
    row = checkin()
    merged = devices.with_position(row, DEVICE, FakeDB(DONOR))
    for column in devices.POSITION_COLUMNS:
        assert merged[column] == DONOR[column]
    assert merged['battery_level'] == 12.4
    assert merged['timestamp'] == row['timestamp']
    assert row['latitude'] == 0                       # the input is not changed


def test_the_donor_query_excludes_zero_zero():
    fake = FakeDB(DONOR)
    devices.with_position(checkin(), DEVICE, fake)
    assert 'NOT ' + devices.NO_POSITION_SQL in fake.queries[0]


def test_with_no_positioned_row_the_check_in_stands():
    row = checkin()
    assert devices.with_position(row, DEVICE, FakeDB(None)) is row
    assert devices.with_position(None, DEVICE, FakeDB(DONOR)) is None


# -- against the database ------------------------------------------------------

@needs_db
def test_the_map_skips_a_check_in_but_the_device_stays_live(client, logged_in, device):
    telemetry.process_lines(device, [record(10, 51.5, -0.1, 0)], '203.0.113.7',
                            db.web, logs.udp)
    telemetry.process_lines(device, [record(0, 0.0, 0.0, 0)], '203.0.113.7',
                            db.web, logs.udp)

    row = devices.latest_log(device)
    assert float(row['latitude']) == 51.5 and float(row['longitude']) == -0.1
    position = client.get('/api/1.0/carpos').get_json()['position']
    assert position['latitude'] == 51.5
    newest = db.web.one('SELECT `gsm_timestamp` FROM `log` WHERE `device_id` = %s '
                        'ORDER BY `id` DESC LIMIT 1', (device['id'],))
    assert row['gsm_timestamp'] == newest['gsm_timestamp']   # still the check-in's time
    listed = client.get('/api/1.0/devices').get_json()['devices']
    assert listed[0]['latitude'] == 51.5


@needs_db
def test_a_device_that_has_only_a_check_in_behaves_as_before(device):
    telemetry.process_lines(device, [record(0, 0.0, 0.0, 0)], '203.0.113.7',
                            db.web, logs.udp)
    row = devices.latest_log(device)
    assert float(row['latitude']) == 0.0


# -- journeys ------------------------------------------------------------------

class JourneyDB:
    def __init__(self, journey, donor=None):
        self.journey, self.donor, self.calls = journey, donor, []

    def one(self, sql, params=()):
        self.calls.append(('one', sql, params))
        return self.journey if 'FROM `journey`' in sql else self.donor

    def all(self, sql, params=()):
        return []

    def query(self, sql, params=()):
        self.calls.append(('query', sql, params))


def _writes(fake):
    return [c for c in fake.calls if c[0] == 'query']


def test_journey_opened_by_a_check_in_starts_from_the_last_position(monkeypatch):
    monkeypatch.setattr(telemetry.config, 'JOURNEY_ENABLED', True)
    fake = JourneyDB(None, {'latitude': 51.5, 'longitude': -0.1})
    telemetry._update_journey(fake, DEVICE, checkin(ignition_state=1), 9, False)
    sql, params = _writes(fake)[0][1:]
    assert 'INSERT INTO `journey`' in sql
    assert params[2:4] == (51.5, -0.1)
    assert 'NOT (`latitude` = 0 AND `longitude` = 0)' in fake.calls[1][1]


def test_journey_opened_by_a_check_in_with_no_donor_has_no_from(monkeypatch):
    monkeypatch.setattr(telemetry.config, 'JOURNEY_ENABLED', True)
    fake = JourneyDB(None, None)
    telemetry._update_journey(fake, DEVICE, checkin(ignition_state=1), 9, False)
    assert _writes(fake)[0][2][2:4] == (None, None)


def test_a_positioned_journey_start_is_unchanged(monkeypatch):
    monkeypatch.setattr(telemetry.config, 'JOURNEY_ENABLED', True)
    fake = JourneyDB(None)
    telemetry._update_journey(
        fake, DEVICE, checkin(latitude=51.4, longitude=-0.2, ignition_state=1), 9, False)
    assert _writes(fake)[0][2][2:4] == (51.4, -0.2)
    assert len(fake.calls) == 2   # no donor query


def test_closing_on_a_check_in_never_writes_zero_zero_to(monkeypatch):
    monkeypatch.setattr(telemetry.config, 'JOURNEY_ENABLED', True)
    journey = {'id': 3, 'end_time': None, 'start_log_id': 1}
    fake = JourneyDB(journey)
    telemetry._update_journey(fake, DEVICE, checkin(ignition_state=0), 9, False)
    sql, params = _writes(fake)[0][1:]
    assert 'to_latitude' not in sql and 'to_longitude' not in sql
    assert 0 not in params[1:2]


def test_closing_on_a_real_fix_sets_to(monkeypatch):
    monkeypatch.setattr(telemetry.config, 'JOURNEY_ENABLED', True)
    journey = {'id': 3, 'end_time': None, 'start_log_id': 1}
    fake = JourneyDB(journey)
    telemetry._update_journey(
        fake, DEVICE, checkin(latitude=51.4, longitude=-0.2, ignition_state=0), 9, False)
    sql, params = _writes(fake)[0][1:]
    assert '`to_latitude` = %s' in sql and params[1:3] == (51.4, -0.2)

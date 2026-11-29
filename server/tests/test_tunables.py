"""The runtime tunables: the tu= reply token, the /config and /command API for
them, the rule grammar and the event wording.

No database: the API half runs against the fake handle of
test_device_event_hooks.py.
"""

import pytest

from test_device_event_hooks import (  # noqa: F401  (fixtures)
    IMEI, Quiet, bearer, client, post, texts, web)

from tracker import device_events as ev, telemetry

EVERY = {
    'tow_tilt_deg': 8, 'parked_impact_mg': 900, 'impact_immediate_mg': 700,
    'accel_alert_priority': -1, 'accel_alert_backoff_s': 86400,
    'obd_alerts': 'coolant>=95,rpm>6500,stft<-12.5/2', 'obd_pids': '0C050B',
    'ignition_on_sleep_s': 30, 'battery_warning_mv': 11900,
    'battery_poweroff_mv': 11000, 'drive_stream': 1, 'drive_stream_interval_s': 900,
    'drive_stream_accel_ms': 0, 'drive_stream_accel': 1, 'drive_stream_impact': 1,
    'databuf_drain_s': 60, 'network_search_s': 3600,
    'resp_poll_s': 20, 'led_accel_wake': 0,
    'weak_hold_rsrp_dbm': -115, 'weak_hold_snr_db': -6, 'weak_hold_max_s': 60,
    'smart_power': 1, 'smart_power_rsrp_dbm': -116, 'smart_power_battery_mv': 12400,
    'smart_power_battery_drop_mv': 40, 'smart_power_max_defer_s': 86400,
    'log_hold_rsrp_dbm': -116,
    'extio1': 1, 'extio2': 1,
}
CODES = {'tow_tilt_deg': 'xtt', 'parked_impact_mg': 'xpi', 'impact_immediate_mg': 'xii',
         'accel_alert_priority': 'xap', 'accel_alert_backoff_s': 'xab',
         'obd_alerts': 'xoa', 'obd_pids': 'xop', 'ignition_on_sleep_s': 'xis', 'battery_warning_mv': 'xbw',
         'battery_poweroff_mv': 'xbp', 'drive_stream': 'xds', 'drive_stream_interval_s': 'xdi',
         'drive_stream_accel_ms': 'xim', 'drive_stream_accel': 'xia', 'drive_stream_impact': 'xic',
         'databuf_drain_s': 'xdd', 'network_search_s': 'xns',
         'resp_poll_s': 'xrp', 'led_accel_wake': 'xlw',
         'weak_hold_rsrp_dbm': 'xwr', 'weak_hold_snr_db': 'xws', 'weak_hold_max_s': 'xwm',
         'smart_power': 'xsp', 'smart_power_rsrp_dbm': 'xsr', 'smart_power_battery_mv': 'xsb',
         'smart_power_battery_drop_mv': 'xsd', 'smart_power_max_defer_s': 'xsm',
         'log_hold_rsrp_dbm': 'xlh', 'extio1': 'xe1', 'extio2': 'xe2'}


class Bare:
    def one(self, *a, **k):
        return None

    def all(self, *a, **k):
        return []

    def query(self, *a, **k):
        return 1


def reply(**tunables):
    row = {'id': 1, 'imei': 'x', 'int': 60, 'movement_alarm': 1}
    row.update(tunables)
    return telemetry.build_response(row, Bare(), Quiet())


# -- the token -------------------------------------------------------------------

def test_the_table_matches_the_contract():
    assert {c: code for code, c, _, _ in telemetry.TUNABLES} == CODES
    assert [code for code, *_ in telemetry.TUNABLES] == list(CODES.values())


def test_no_tunable_set_is_tu_dash_after_le():
    assert reply().endswith(',gw=off,le=1,tu=-,im=0,gx=off,os=0')
    assert telemetry.tunables_token({'tow_tilt_deg': None, 'obd_alerts': ''}) == '-'


def test_some_set_are_listed_in_table_order():
    assert reply(battery_warning_mv=11900, tow_tilt_deg=8, accel_alert_priority=0).endswith(
        ',le=1,tu=xtt:8;xap:0;xbw:11900,im=0,gx=off,os=0')
    # Zero is a value, not "unset".
    assert telemetry.tunables_token({'drive_stream': 0}) == 'xds:0'


def test_all_set_and_the_obd_commas_become_pipes():
    token = telemetry.tunables_token(EVERY)
    assert token == ('xtt:8;xpi:900;xii:700;xap:-1;xab:86400;'
                     'xoa:coolant>=95|rpm>6500|stft<-12.5/2;xop:0C050B;xis:30;xbw:11900;xbp:11000;'
                     'xds:1;xdi:900;xim:0;xia:1;xic:1;xdd:60;xns:3600;xrp:20;xlw:0;xwr:-115;xws:-6;xwm:60;'
                     'xsp:1;xsr:-116;xsb:12400;xsd:40;xsm:86400;xlh:-116;xe1:1;xe2:1')
    assert ',' not in token
    assert reply(**EVERY).endswith(',le=1,tu=' + token + ',im=0,gx=off,os=0')


def test_the_reply_stays_small_with_every_tunable_at_its_largest():
    rules = ','.join(['rpm>6500'] * 13) + ',a>1'
    assert len(rules) == 120 and telemetry.valid_obd_alerts(rules)
    text = reply(**dict(EVERY, obd_alerts=rules))
    # The firmware decrypts a reply into 512 bytes and loses a longer one.
    assert len(text.encode()) < 512


def test_command_sets_the_power_saving_tunables(client, web, bearer):
    response = post(client, '/command', bearer,
                    command='smart_power=1,smart_power_battery_drop_mv=0,log_hold_rsrp_dbm=-110')
    assert response.get_json()['status'] == 'ok'
    assert updates(web)[-1][1] == [1, 0, -110, 1]
    assert not [w for w in web.writes if w[0].startswith('INSERT INTO `command`')]


def test_command_switches_an_output_and_the_reply_carries_it(client, web, bearer):
    response = post(client, '/command', bearer, command='extio1=1,extio2=0')
    assert response.get_json()['status'] == 'ok'
    assert updates(web)[-1][1] == [1, 0, 1]
    assert not [w for w in web.writes if w[0].startswith('INSERT INTO `command`')]
    assert texts(web) == ['Output EXTIO1 on', 'Output EXTIO2 off']
    assert reply(extio1=1, extio2=0).endswith(',le=1,tu=xe1:1;xe2:0,im=0,gx=off,os=0')


@pytest.mark.parametrize('command', ['extio1=2', 'extio1=-1', 'extio2=on'])
def test_command_refuses_a_bad_output_value(client, web, bearer, command):
    assert post(client, '/command', bearer, command=command).status_code == 400
    assert updates(web) == []


def test_config_takes_and_clears_an_output(client, web, bearer):
    assert post(client, '/config', bearer, xe1=1).status_code == 200
    assert updates(web)[-1][1] == [1, 1]
    assert post(client, '/config', bearer, xe1=None).status_code == 200
    assert updates(web)[-1][1] == [None, 1]
    assert post(client, '/config', bearer, xe2=True).status_code == 400


# -- the rule grammar --------------------------------------------------------------

@pytest.mark.parametrize('text', [
    'coolant>=90', 'coolant>=90,rpm>6500,stft<-12.5/2', 'mil=1', 'ocl>100',
    'throttle<=5.5/0.5', 'a_b1>0'])
def test_valid_rules(text):
    assert telemetry.valid_obd_alerts(text)


@pytest.mark.parametrize('text', [
    '', 'coolant', 'coolant>=', '>=90', 'Coolant>=90', 'coolant==90', 'coolant>=90,',
    ',coolant>=90', 'coolant>=90,,rpm>1', 'coolant >= 90', 'coolant>=9;0',
    'coolant>=90|rpm>1', 'coolant>=90/', 'coolant>=.5', 'rpm>1é', 'rpm>1\n',
    ','.join(['rpm>6500'] * 13) + ',a>10', None, 5, ['rpm>1']])
def test_invalid_rules(text):
    assert not telemetry.valid_obd_alerts(text)


# -- the API -----------------------------------------------------------------------

def config(client, bearer):
    return client.get('/api/1.0/config?imei=%s' % IMEI, headers=bearer).get_json()


def updates(web):
    return [w for w in web.writes if w[0].startswith('UPDATE `device`')]


def test_config_shows_null_for_every_unset_tunable(client, web, bearer):
    got = config(client, bearer)
    assert {got[code] for code in CODES.values()} == {None}
    web.device.update(EVERY)
    got = config(client, bearer)
    assert {code: got[code] for code in CODES.values()} == {
        code: EVERY[column] for column, code in CODES.items()}


def test_config_post_sets_and_clears_with_null(client, web, bearer):
    response = post(client, '/config', bearer, xtt=8, xoa='coolant>=95,rpm>6500', xbw=11900)
    assert response.get_json()['status'] == 'ok'
    sql, params = updates(web)[-1]
    assert '`tow_tilt_deg` = %s' in sql and '`obd_alerts` = %s' in sql
    assert params == [8, 'coolant>=95,rpm>6500', 11900, 1]
    assert texts(web) == ['Tow tilt alarm set to 8 deg',
                          'OBD alert rules set to coolant>=95,rpm>6500',
                          'Battery warning set to 11900 mV']

    web.device.update(tow_tilt_deg=8, obd_alerts='rpm>1')
    web.events.clear()
    assert post(client, '/config', bearer, xtt=None, xoa=None).get_json()['status'] == 'ok'
    assert updates(web)[-1][1] == [None, None, 1]
    assert texts(web) == ['Tow tilt alarm back to the built value',
                          'OBD alert rules back to the built value']
    # An empty rule list means no override as well.
    assert post(client, '/config', bearer, xoa='').get_json()['status'] == 'ok'
    assert updates(web)[-1][1] == [None, 1]


@pytest.mark.parametrize('field, value', [
    ('xtt', 31), ('xtt', -1), ('xpi', 299), ('xpi', 2501), ('xii', 1201), ('xap', 3),
    ('xap', -3), ('xab', 86401), ('xis', 9), ('xis', 601), ('xbw', 10999), ('xbw', 12501),
    ('xbp', 10499), ('xbp', 12201), ('xds', 2), ('xdi', 901), ('xim', -1), ('xim', 5001), ('xia', 2), ('xic', 2),
    ('xdd', 0), ('xns', 59), ('xrp', 4), ('xlw', 2),
    ('xwr', -141), ('xwr', 1), ('xws', -21), ('xws', 6), ('xwm', 4), ('xwm', 601),
    ('xsp', -1), ('xsp', 2), ('xsr', -141), ('xsr', -89), ('xsb', 10999), ('xsb', 13001),
    ('xsd', -1), ('xsd', 1001), ('xsm', -1), ('xsm', 86401), ('xlh', -141), ('xlh', 1),
    ('xtt', 'abc'), ('xtt', 1.5), ('xtt', True), ('xtt', ''), ('xtt', 'default'),
    ('xoa', 7), ('xoa', 'coolant'), ('xoa', 'a>1;b>2'), ('xoa', 'a>1|b>2'),
    ('xoa', 'a>1,'), ('xoa', 'a>1,b>' + '9' * 120), ('xoa', 'rpm>1é'),
])
def test_config_post_refuses_what_is_out_of_range_or_the_wrong_type(client, web, bearer,
                                                                      field, value):
    response = post(client, '/config', bearer, **{field: value})
    assert response.status_code == 400
    assert field in response.get_json()['message']
    assert updates(web) == []


def test_the_range_edges_are_accepted(client, web, bearer):
    for field, _, low, high in [t for t in telemetry.TUNABLES if t[2] is not None]:
        for value in (low, high):
            assert post(client, '/config', bearer, **{field: value}).status_code == 200


def test_battery_poweroff_must_sit_below_the_warning(client, web, bearer):
    response = post(client, '/config', bearer, xbw=11500, xbp=11500)
    assert response.status_code == 400 and 'below' in response.get_json()['message']
    assert post(client, '/config', bearer, xbw=11500, xbp=11499).status_code == 200
    # One alone is checked against the other as stored.
    web.device.update(battery_warning_mv=11500)
    assert post(client, '/config', bearer, xbp=11600).status_code == 400
    assert post(client, '/config', bearer, xbp=11000).status_code == 200
    web.device.update(battery_poweroff_mv=11400)
    assert post(client, '/config', bearer, xbw=11300).status_code == 400
    # Clearing one is always fine.
    assert post(client, '/config', bearer, xbw=None).status_code == 200


def test_command_sets_a_tunable_and_never_queues_it(client, web, bearer):
    response = post(client, '/command', bearer,
                    command='tow_tilt_deg=8,obd_alerts=coolant>=95|rpm>6500,locate')
    assert response.get_json()['status'] == 'ok'
    assert updates(web)[-1][1] == [8, 'coolant>=95,rpm>6500', 1]
    queued = [w for w in web.writes if w[0].startswith('INSERT INTO `command`')]
    assert [w[1][1] for w in queued] == ['locate']


def test_command_clears_with_default_or_nothing(client, web, bearer):
    web.device.update(tow_tilt_deg=8, obd_alerts='rpm>1', drive_stream=1)
    assert post(client, '/command', bearer,
                command='tow_tilt_deg=default,obd_alerts=default,drive_stream=').status_code == 200
    assert updates(web)[-1][1] == [None, None, None, 1]
    assert texts(web) == ['Tow tilt alarm back to the built value',
                          'OBD alert rules back to the built value',
                          'Drive stream back to the built value']
    assert post(client, '/command', bearer, command='obd_alerts=').status_code == 200


@pytest.mark.parametrize('command', [
    'tow_tilt_deg=31', 'tow_tilt_deg=x', 'battery_warning_mv=1', 'obd_alerts=nonsense',
    'obd_alerts=a>1;b>2', 'accel_alert_priority=3'])
def test_command_refuses_bad_values(client, web, bearer, command):
    assert post(client, '/command', bearer, command=command).status_code == 400
    assert updates(web) == []


def test_command_checks_the_battery_pair(client, web, bearer):
    assert post(client, '/command', bearer,
                command='battery_warning_mv=11000,battery_poweroff_mv=11000').status_code == 400
    assert updates(web) == []


# -- the words ----------------------------------------------------------------------

@pytest.mark.parametrize('column, value, text', [
    ('tow_tilt_deg', 8, 'Tow tilt alarm set to 8 deg'),
    ('tow_tilt_deg', None, 'Tow tilt alarm back to the built value'),
    ('parked_impact_mg', 900, 'Parked impact threshold set to 900 mg'),
    ('impact_immediate_mg', 0, 'Immediate impact report threshold set to 0 mg'),
    ('accel_alert_priority', -1, 'Motion alert priority set to -1'),
    ('accel_alert_backoff_s', 600, 'Motion alert backoff set to 600 s'),
    ('obd_alerts', 'coolant>=95', 'OBD alert rules set to coolant>=95'),
    ('obd_alerts', None, 'OBD alert rules back to the built value'),
    ('ignition_on_sleep_s', 30, 'Ignition-on sleep interval set to 30 s'),
    ('battery_warning_mv', 11900, 'Battery warning set to 11900 mV'),
    ('battery_poweroff_mv', 11000, 'Battery power-off set to 11000 mV'),
    ('drive_stream', 1, 'Drive stream on'),
    ('drive_stream', 0, 'Drive stream off'),
    ('drive_stream', None, 'Drive stream back to the built value'),
    ('drive_stream_interval_s', 5, 'Drive stream limited to one record every 5 s'),
    ('drive_stream_interval_s', 0, 'Drive stream not limited'),
    ('drive_stream_interval_s', None, 'Drive stream limit back to the built value'),
    ('drive_stream_accel_ms', 0, 'Drive-stream accelerometer interval set to 0 ms'),
    ('drive_stream_accel_ms', 250, 'Drive-stream accelerometer interval set to 250 ms'),
    ('drive_stream_accel_ms', None, 'Drive-stream accelerometer interval back to the built value'),
    ('drive_stream_accel', 1, 'Drive-stream accelerometer enabled'),
    ('drive_stream_accel', 0, 'Drive-stream accelerometer disabled'),
    ('drive_stream_accel', None, 'Drive-stream accelerometer back to the built value'),
    ('drive_stream_impact', 1, 'Impact capture while the accelerometer is off enabled'),
    ('drive_stream_impact', 0, 'Impact capture while the accelerometer is off disabled'),
    ('drive_stream_impact', None,
     'Impact capture while the accelerometer is off back to the built value'),
    ('databuf_drain_s', 60, 'Data buffer drain set to 60 s'),
    ('network_search_s', 3600, 'Network search timeout set to 3600 s'),
    ('resp_poll_s', 20, 'Response poll set to 20 s'),
    ('led_accel_wake', 1, 'Wake-on-motion LED on'),
    ('led_accel_wake', None, 'Wake-on-motion LED back to the built value'),
    ('weak_hold_rsrp_dbm', -115, 'Weak-signal send hold at RSRP -115 dBm or below'),
    ('weak_hold_rsrp_dbm', 0, 'Weak-signal send hold off'),
    ('weak_hold_rsrp_dbm', None, 'Weak-signal send hold back to the built value'),
    ('weak_hold_snr_db', -6, 'Weak-signal hold SNR threshold set to -6 dB'),
    ('weak_hold_snr_db', None, 'Weak-signal hold SNR threshold back to the built value'),
    ('weak_hold_max_s', 60, 'Weak-signal hold limit set to 60 s'),
    ('weak_hold_max_s', None, 'Weak-signal hold limit back to the built value'),
    ('smart_power', 1, 'Intelligent power saving on'),
    ('smart_power', 0, 'Intelligent power saving off'),
    ('smart_power', None, 'Intelligent power saving back to the built value'),
    ('smart_power_rsrp_dbm', -116, 'Power saving signal threshold set to -116 dBm'),
    ('smart_power_battery_mv', 12400, 'Power saving battery threshold set to 12400 mV'),
    ('smart_power_max_defer_s', 0, 'Power saving longest report gap set to 0 s'),
    ('smart_power_battery_drop_mv', 40, 'Power saving battery drop report set to 40 mV'),
    ('smart_power_battery_drop_mv', 0, 'Power saving battery drop report off'),
    ('smart_power_battery_drop_mv', None, 'Power saving battery drop report back to the built value'),
    ('log_hold_rsrp_dbm', -116, 'Weak-signal log hold at RSRP -116 dBm or below'),
    ('log_hold_rsrp_dbm', 0, 'Weak-signal log hold off'),
    ('log_hold_rsrp_dbm', None, 'Weak-signal log hold back to the built value'),
    ('extio1', 1, 'Output EXTIO1 on'),
    ('extio2', 0, 'Output EXTIO2 off'),
    ('extio1', None, 'Output EXTIO1 cleared (off)'),
])
def test_setting_text(column, value, text):
    assert ev.setting_text(column, value) == text


def test_every_tunable_has_wording():
    assert set(ev.TUNABLE_TEXT) == set(telemetry.TUNABLE_COLUMNS)


# -- tb=: the values the unit was built with ----------------------------------------

TB = ('xtt:8;xpi:900;xii:700;xap:-1;xab:86400;xoa:coolant>=95|rpm>6500;xop:0C05;xis:30;'
      'xbw:11900;xbp:11000;xds:1;xdi:900;xim:0;xia:1;xic:1;xdd:60;xns:3600;xrp:20;xlw:0;xwr:-115;xws:-6;xwm:60;'
      'xsp:0;xsr:-116;xsb:12400;xsd:40;xsm:86400;xlh:0;xe1:0;xe2:0')


def test_tb_parses_every_code_and_turns_pipes_into_commas():
    built = telemetry.parse_tunables_built(TB)
    assert built['xoa'] == 'coolant>=95,rpm>6500'
    assert built['xap'] == -1 and built['xlw'] == 0
    assert set(built) == set(CODES.values())
    assert telemetry.tunables_built_text(built) == TB


def test_tb_empty_xoa_is_an_empty_string():
    assert telemetry.parse_tunables_built('xoa:;xtt:5') == {'xoa': '', 'xtt': 5}


def test_tb_ignores_unknown_codes_and_bad_values():
    got = telemetry.parse_tunables_built('zzz:1;xtt:abc;xpi:900;xii:;xab:1.5;nonsense;xtt:7;xoa:a b')
    assert got == {'xpi': 900, 'xtt': 7}
    assert telemetry.parse_tunables_built('garbage') == {}
    assert telemetry.tunables_built_text({}) is None


def test_tb_partial_is_kept_as_far_as_it_goes():
    assert telemetry.parse_tunables_built('xtt:8;xpi:9') == {'xtt': 8, 'xpi': 9}


def test_effective_value_is_override_then_built_then_null():
    device = {'tunables_built': 'xtt:8;xpi:900;xoa:a>1|b<2', 'tow_tilt_deg': 12,
              'obd_alerts': None}
    built = telemetry.tunables_built(device)
    assert built['xtt'] == 8 and built['xpi'] == 900 and built['xii'] is None
    assert built['xoa'] == 'a>1,b<2'
    now = telemetry.tunables_effective(device)
    assert now['xtt'] == 12          # override wins
    assert now['xpi'] == 900         # built used when no override
    assert now['xoa'] == 'a>1,b<2'
    assert now['xii'] is None        # neither
    assert set(now) == set(built) == set(CODES.values())


def test_a_zero_override_still_wins():
    device = {'tunables_built': 'xds:1', 'drive_stream': 0}
    assert telemetry.tunables_effective(device)['xds'] == 0


def test_config_has_the_built_and_effective_objects(client, web, bearer):
    got = config(client, bearer)
    assert set(got['tunables_built']) == set(got['tunables']) == set(CODES.values())
    assert set(got['tunables_built'].values()) == {None} == set(got['tunables'].values())
    web.device.update(tunables_built=TB, tow_tilt_deg=12, obd_alerts='rpm>1')
    got = config(client, bearer)
    assert got['tunables']['xtt'] == 12 and got['tunables_built']['xtt'] == 8
    assert got['tunables']['xoa'] == 'rpm>1'
    assert got['tunables_built']['xoa'] == 'coolant>=95,rpm>6500'
    assert got['tunables']['xpi'] == 900
    assert got['xtt'] == 12 and got['xpi'] is None   # raw fields unchanged


def test_devices_summary_has_the_same_objects():
    from tracker.web import devices
    row = {'id': 1, 'imei': 'x', 'tunables_built': 'xtt:8;xds:1', 'drive_stream': 0}
    got = devices.summary(row, Bare())
    assert got['tunables']['xtt'] == 8 and got['tunables']['xds'] == 0
    assert got['tunables_built']['xds'] == 1 and got['tunables_built']['xii'] is None
    assert got['tunables']['xii'] is None
    assert got['drive_stream'] == 0 and got['tow_tilt_deg'] is None

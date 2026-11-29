"""Installation mode: the configured board, the im= token, F,im lines, the
manifest for the configured board and how the mode ends."""
import os

import pytest

from conftest import needs_db, record
from test_firmware import Session

from tracker import db, device_events, firmware, install, logs, telemetry

OLD = 'v3.4+kline'
NEW = 'v5.0p2+can+kline'
NOW = 1_800_000_000


def dev(**fields):
    base = {'id': 1, 'imei': '350000000000000', 'board': OLD,
            'board_config': None, 'install_mode': 0, 'install_seq': None,
            'install_status': None, 'install_ack_at': None,
            'fota_inhibit': 0}
    base.update(fields)
    return base


def change(device, **request):
    updates, problem = install.changes(device, now=NOW, **request)
    return (None if updates is None else dict(updates)), problem


def on(**fields):
    return dev(**{'board_config': NEW, 'install_mode': 1, 'install_seq': 7,
                  **fields})


# -- board ids ----------------------------------------------------------------

@pytest.mark.parametrize('board', [OLD, NEW, 'v4.0', 'v4.0p1+can', 'bench',
                                   'v2.1+can+kline+aio', 'v2.5c+can'])
def test_board_ids(board):
    assert install.valid_board(board)


@pytest.mark.parametrize('board', ['', 'v5', 'V3.4', 'v3.4 ', 'v3.4+foo',
                                   'v3.4,im=0', '../x', None, 34,
                                   'v3.4' + '+kline' * 6])
def test_junk_is_no_board_id(board):
    assert not install.valid_board(board)


# -- changing the settings ----------------------------------------------------

@pytest.mark.parametrize('inhibit', [0, None])
def test_another_board_turns_the_mode_on(inhibit):
    updates, problem = change(dev(fota_inhibit=inhibit), board_config=NEW)
    assert problem is None
    assert updates == {'board_config': NEW, 'install_mode': 1,
                       'install_seq': NOW, 'install_status': None,
                       'install_status_at': None}


def test_an_inhibited_unit_is_not_forced():
    updates, problem = change(dev(fota_inhibit=1), board_config=NEW)
    assert (updates, problem) == ({'board_config': NEW}, None)


def test_an_inhibited_unit_can_be_put_in_by_hand():
    updates, _ = change(dev(fota_inhibit=1), install_mode=True,
                        board_config=NEW)
    assert updates['install_mode'] == 1 and updates['board_config'] == NEW


@pytest.mark.parametrize('device_', [
    dev(), dev(board_config=NEW), dev(board=None),
    dev(board_config=NEW, install_status='cancelled', install_seq=7)])
@pytest.mark.parametrize('request_', [{}, {'board_config': None}])
def test_turning_the_mode_on_needs_a_board_in_the_request(device_, request_):
    """Neither the stored nor the reported board is assumed."""
    updates, problem = change(device_, install_mode=True, **request_)
    assert updates is None and 'needs board_config' in problem


@pytest.mark.parametrize('stored', [None, OLD, NEW])
@pytest.mark.parametrize('board', [OLD, NEW])
def test_turning_the_mode_on_for_any_named_board(stored, board):
    """The current board included: power cycled, same board."""
    updates, problem = change(dev(board_config=stored), install_mode=True,
                              board_config=board)
    assert problem is None
    assert (updates['install_mode'], updates['install_seq']) == (1, NOW)
    assert updates.get('board_config', stored) == board


def test_setting_the_reported_board_turns_nothing_on():
    assert change(dev(), board_config=OLD) == ({'board_config': OLD}, None)
    assert change(dev(board_config=NEW), board_config=OLD) == (
        {'board_config': OLD}, None)


def test_the_same_board_again_changes_nothing():
    assert change(on(), board_config=NEW) == ({}, None)
    assert change(on(), install_mode=True) == ({}, None)


@pytest.mark.parametrize('board', ['v4.0p2', OLD])
@pytest.mark.parametrize('held', [None, 'x'])
def test_a_new_board_while_on_is_a_new_request(board, held):
    """Taken whether or not the unit is in the mode: it applies at the look
    after the power cycle."""
    updates, problem = change(on(install_seq=NOW + 5, install_ack_at=held),
                              board_config=board)
    assert problem is None
    assert updates['install_seq'] == NOW + 6     # never the same or older
    assert updates['install_mode'] == 1 and 'install_ack_at' not in updates


def test_cancel():
    updates, problem = change(on(), install_mode=False)
    assert problem is None
    assert updates['install_mode'] == 0
    assert updates['install_status'] == 'cancelled'
    assert 'board_config' not in updates and 'install_seq' not in updates


def test_cancel_of_a_unit_in_the_mode_waits_for_it():
    updates, _ = change(on(install_ack_at='x'), install_mode=False)
    assert updates['install_status'] == 'cancelling'
    assert 'install_ack_at' not in updates       # until the unit is heard out


def test_on_again_after_a_cancellation_is_a_new_request():
    held = dev(board_config=NEW, install_seq=7, install_ack_at='x',
               install_status='cancelling')
    updates, problem = change(held, install_mode=True, board_config=NEW)
    assert problem is None and updates['install_seq'] == NOW


def test_a_board_change_cannot_say_off_as_well():
    updates, problem = change(dev(), board_config=NEW, install_mode=False)
    assert updates is None and 'installation mode' in problem


def test_clearing_the_board():
    assert change(dev(board_config=NEW), board_config=None) == (
        {'board_config': None}, None)


@pytest.mark.parametrize('request_', [{}, {'install_mode': True}])
def test_the_board_cannot_be_cleared_while_on(request_):
    updates, problem = change(on(), board_config=None, **request_)
    assert updates is None and 'cannot be cleared' in problem


def test_cancel_and_clear_together():
    updates, problem = change(on(), board_config=None, install_mode=False)
    assert problem is None
    assert (updates['board_config'], updates['install_mode']) == (None, 0)


@pytest.mark.parametrize('request_', [{'board_config': 'nonsense'},
                                      {'install_mode': 'yes'},
                                      {'install_mode': 2}])
def test_bad_values(request_):
    assert change(dev(), **request_)[0] is None


def test_state():
    assert install.state({}) == {
        'board_config': None, 'install_mode': False, 'install_status': None,
        'install_status_at': None, 'fota_inhibit': None}
    assert install.state(on())['install_status'] == 'pending'
    assert install.state(on(install_status='noimage'))['install_status'] == 'noimage'
    assert install.state(dev(fota_inhibit=1))['fota_inhibit'] is True


# -- the warning for a board with nothing published ----------------------------

def unpublished(device, board):
    return 'no firmware is published for this device'


def warned(device, image_problem=unpublished, **request):
    updates, problem = install.changes(device, now=NOW, **request)
    assert problem is None
    return install.warning(device, updates, image_problem=image_problem)


@pytest.mark.parametrize('device_, request_', [
    (dev(), {'board_config': NEW}),
    (dev(board_config=NEW), {'install_mode': True, 'board_config': NEW}),
    (on(), {'board_config': 'v4.0p2'}),
    (dev(board=None), {'board_config': NEW, 'install_mode': True}),
])
def test_warned_but_not_refused_without_an_image(device_, request_):
    assert 'no firmware is published' in warned(device_, **request_)
    assert warned(device_, image_problem=lambda d, b: None, **request_) is None


@pytest.mark.parametrize('device_, request_', [
    (dev(), {'install_mode': True, 'board_config': OLD}),  # the reported board
    (on(), {'board_config': OLD}),
    (on(), {'install_mode': False}),
    (on(), {'install_mode': True}),                     # nothing new asked
    (dev(), {'board_config': OLD}),
    (dev(fota_inhibit=1), {'board_config': NEW}),       # the mode stays off
])
def test_nothing_to_warn_about(device_, request_):
    assert warned(device_, **request_) is None


def publish(fw_dir, imei, board, version='0.4.9', image=True, manifest=None):
    os.makedirs(fw_dir, exist_ok=True)
    name = 'l0destar-%s-%s.bin' % (version, imei)
    if image:
        with open(os.path.join(fw_dir, name), 'wb') as handle:
            handle.write(b'image')
    with open(os.path.join(fw_dir, 'manifest-%s.txt' % imei), 'w') as handle:
        handle.write(manifest if manifest is not None else
                     'version=%s\nfile=fw/%s\nboard=%s\n' % (version, name, board))


def test_image_problem(fw_dir):
    unit = dev()
    imei = unit['imei']
    assert 'no firmware' in firmware.install_image_problem(unit, NEW)
    publish(fw_dir, imei, NEW)
    assert firmware.install_image_problem(unit, NEW) is None
    assert NEW in firmware.install_image_problem(unit, OLD)
    assert firmware.install_image_problem(unit, 'v5.0p2+can') is not None
    # Another device's manifest is no help.
    assert firmware.install_image_problem(
        dev(imei='350000000000001'), NEW) is not None
    assert 'withheld' in firmware.install_image_problem(
        dev(fw_blocked='0.4.9'), NEW)
    assert firmware.install_image_problem(dev(fw_blocked='0.4.8'), NEW) is None


@pytest.mark.parametrize('how', [
    {'image': False},
    {'manifest': 'version=0.4.9\nfile=fw/x.bin\n'},                # no board=
    {'manifest': 'version=junk\nfile=fw/x.bin\nboard=%s\n' % NEW},
    {'manifest': 'version=0.4.9\nboard=%s\n' % NEW},                # no file=
    {'manifest': ''},
])
def test_an_incomplete_publication_does_not_count(fw_dir, how):
    publish(fw_dir, dev()['imei'], NEW, **how)
    assert firmware.install_image_problem(dev(), NEW) is not None


def test_install_image(fw_dir):
    """What the API shows: whether the mode is on or not."""
    imei = dev()['imei']
    assert firmware.install_image(dev(board_config=NEW)) is None
    publish(fw_dir, imei, NEW)
    assert firmware.install_image(dev(board_config=NEW)) == '0.4.9'
    assert firmware.install_image(on()) == '0.4.9'
    assert firmware.install_image(dev()) is None            # none configured
    assert firmware.install_image(dev(board_config=OLD)) is None
    assert firmware.install_image(
        dev(board_config=NEW, fw_blocked='0.4.9')) is None


def test_version_for_a_unit_in_the_mode(fw_dir):
    imei = dev()['imei']
    assert firmware.install_version(on()) is None
    publish(fw_dir, imei, NEW)
    assert firmware.install_version(on()) == '0.4.9'
    assert firmware.install_version(on(fw_blocked='0.4.9')) is None
    assert firmware.install_version(on(board_config='v4.0p2')) is None
    assert firmware.install_version(dev(board_config=NEW)) is None
    assert firmware.install_withheld(on(fw_blocked='0.4.9'), NEW)
    assert not firmware.install_withheld(on(fw_blocked='0.4.8'), NEW)
    assert not firmware.install_withheld(on(fw_blocked='0.4.9'), 'v4.0p2')


# -- the token and the lines --------------------------------------------------

def test_token():
    assert install.token(on()) == 'im=7:' + NEW
    assert install.token(on(), '0.4.9') == 'im=7:%s:0.4.9' % NEW
    assert install.token(dev()) is None
    assert install.token(dev(), '0.4.9') is None
    assert install.token(on(board_config=None)) is None
    assert install.token(on(install_seq=None)) is None


def test_parse_line():
    assert install.parse_line('F,im,7,wait') == (7, 'wait', None)
    assert install.parse_line('F,im,7,expired') == (7, 'expired', None)
    assert install.parse_line('F,im,7,update,0.4.9') == (7, 'update', '0.4.9')


@pytest.mark.parametrize('line', [
    'F,im,7', 'F,im,x,wait', 'F,im,7,sleeping', 'F,im,7,swap',
    'F,im,7,badboard', 'F,im,7,update,<b>', 'F,im,7,update,0.4.9,extra',
    'F,fota,7,wait'])
def test_unusable_lines(line):
    assert install.parse_line(line) is None


def test_completion_rule():
    assert not install.completes(dev(), OLD)                   # mode off
    assert not install.completes(on(), OLD)                    # the old board
    assert install.completes(on(), NEW)                        # the new one
    same = on(board_config=OLD)
    # The same board: only after the unit said it had the right firmware.
    for status in (None, 'wait', 'noimage', 'failed'):
        assert not install.completes({**same, 'install_status': status,
                                      'install_ack_at': 'x'}, OLD)
    for status in ('update', 'done'):
        assert install.completes({**same, 'install_status': status}, OLD)


def test_serves_only_the_configured_board():
    assert install.serves(on(), NEW, NEW)
    assert not install.serves(on(), NEW, OLD)
    assert not install.serves(on(), OLD, OLD)
    assert not install.serves(dev(board_config=NEW), NEW, NEW)
    assert not install.serves(None, NEW, NEW)


def test_event_texts():
    assert device_events.setting_text('board_config', NEW) == \
        'Configured board set to ' + NEW
    assert device_events.install_text('noimage', NEW) == \
        'Installation: no firmware for ' + NEW
    for status in install.STATUSES + ('cancelling', 'complete'):
        if status != 'check':
            text = device_events.install_text(status, NEW, '0.4.9')
            assert len(text) <= 200 and text != 'Installation: ' + status


class _NoCommands:
    def all(self, *args):
        return []

    def query(self, *args):
        pass


class _Untouched:
    """A database nothing of which may be touched."""
    def __getattr__(self, name):
        raise AssertionError(name)


def test_reply_carries_the_token_in_the_head():
    row = on(int=60, movement_alarm=1)
    reply = telemetry.build_response(row, _NoCommands(), logs.udp)
    assert reply.startswith('1,60,1,im=7:%s,backup=0' % NEW)


def test_reply_without_the_mode_has_no_token():
    row = dev(int=60, movement_alarm=1)
    assert 'im=' not in telemetry.build_response(row, _NoCommands(), logs.udp)


@pytest.mark.parametrize('row, checkin, reply', [
    (on(install_ack_at='x'), False, '1,60,1,im=7:' + NEW),
    (on(), True, '1,60,1,im=7:' + NEW),
    (dev(), True, '1,60,1,im=0'),
    (dev(install_ack_at='x'), False, '1,60,1,im=0'),    # cancelled, not left
])
def test_install_reply_leaves_commands_queued(fw_dir, row, checkin, reply):
    row.update(int=60, movement_alarm=1)
    assert telemetry.build_response(row, _Untouched(), logs.udp,
                                    install_checkin=checkin) == reply


def test_install_reply_names_the_published_version(fw_dir):
    row = on(int=60, movement_alarm=1)
    publish(fw_dir, row['imei'], NEW)
    assert telemetry.build_response(row, _Untouched(), logs.udp,
                                    install_checkin=True) == \
        '1,60,1,im=7:%s:0.4.9' % NEW


# -- end to end ---------------------------------------------------------------

def row_of(database, device):
    return database.one('SELECT * FROM `device` WHERE `id` = %s', (device['id'],))


def send(database, device, *lines):
    return telemetry.process_lines(row_of(database, device), list(lines),
                                   '203.0.113.7', db.web, logs.udp)


def events(database, device):
    return [e['text'] for e in database.all(
        'SELECT `text` FROM `device_event` WHERE `device_id` = %s ORDER BY `id`',
        (device['id'],))]


def boot_record(at, board, version, inhibit=0, extras=''):
    return record(at, 51.5, -0.1, 0, extras=',fw=%s,bd=%s,fi=%d%s'
                  % (version, board, inhibit, extras))


def configure(database, device, **request):
    """As the API does."""
    row = row_of(database, device)
    updates, problem = install.changes(row, **request)
    assert problem is None
    install.write(db.web, row, updates)
    return row_of(database, device)


def command_waiting(database, device):
    database.query('INSERT INTO `command` (`device_id`, `timestamp`, `command`) '
                   "VALUES (%s, NOW(6), 'locate')", (device['id'],))


def post(client, bearer, device, path='config', **fields):
    return client.post('/api/1.0/' + path, headers=bearer,
                       json={'imei': device['imei'], **fields})


def shown(client, bearer, device):
    return client.get('/api/1.0/config?imei=%s' % device['imei'],
                      headers=bearer).get_json()


def entered(database, device, **request):
    """A unit on the old board that has taken up the request and gone to
    sleep."""
    send(database, device, boot_record(0, OLD, '0.4.1'))
    seq = configure(database, device,
                    **(request or {'board_config': NEW}))['install_seq']
    send(database, device, 'F,im,%d,wait' % seq)
    return seq


@needs_db
def test_api_round_trip(client, device, database, bearer, fw_dir):
    send(database, device, boot_record(0, OLD, '0.4.1'))
    got = shown(client, bearer, device)
    assert (got['board'], got['board_config'], got['install_mode'],
            got['install_status'], got['fota_inhibit']) == (
        OLD, None, False, None, False)
    assert 'install_held' not in got

    # Nothing published: accepted, with a warning.
    reply = post(client, bearer, device, board_config=NEW, int=120)
    assert reply.status_code == 200
    assert 'published' in reply.get_json()['warning']
    row = row_of(database, device)
    assert (row['board_config'], row['install_mode'], row['int']) == \
        (NEW, 1, 120)
    got = shown(client, bearer, device)
    assert (got['board_config'], got['install_mode'], got['install_status']) \
        == (NEW, True, 'pending')
    assert 'Configured board set to ' + NEW in events(database, device)
    assert 'Installation mode on' in events(database, device)

    bad = post(client, bearer, device, board_config='junk', int=60)
    assert bad.status_code != 200
    row = row_of(database, device)
    assert (row['board_config'], row['int']) == (NEW, 120)

    reply = post(client, bearer, device, 'command', command='install_mode=0')
    assert reply.status_code == 200 and 'warning' not in reply.get_json()
    got = shown(client, bearer, device)
    assert (got['install_mode'], got['install_status']) == (False, 'cancelled')
    assert not database.all('SELECT * FROM `command`')

    reply = post(client, bearer, device, 'command',
                 command='board_config=v4.0p2+kline')
    assert 'v4.0p2+kline' in reply.get_json()['warning']
    assert row_of(database, device)['install_mode'] == 1

    publish(fw_dir, device['imei'], NEW)
    reply = post(client, bearer, device, board_config=NEW)
    assert reply.status_code == 200 and 'warning' not in reply.get_json()


@needs_db
@pytest.mark.parametrize('path, fields', [
    ('config', {'install_mode': True, 'int': 60, 'le': 0}),
    ('config', {'install_mode': True, 'board_config': None, 'int': 60}),
    ('command', {'command': 'gnssbk=1,int=60,leds=0,locate,install_mode=1'}),
    ('command', {'command': 'install_mode=1,board_config=default,gnssbk=1'}),
])
def test_on_without_a_board_saves_nothing(client, device, database, bearer,
                                          path, fields):
    send(database, device, boot_record(0, OLD, '0.4.1'))
    configure(database, device, board_config=NEW)
    configure(database, device, install_mode=False)
    before = row_of(database, device)
    logged = events(database, device)
    reply = post(client, bearer, device, path, **fields)
    assert reply.status_code != 200
    assert 'needs board_config' in reply.get_json()['message']
    assert row_of(database, device) == before
    assert events(database, device) == logged
    assert not database.all('SELECT * FROM `command`')


@needs_db
@pytest.mark.parametrize('path, fields', [
    ('config', {'install_mode': True, 'board_config': OLD}),
    ('command', {'command': 'board_config=%s,install_mode=1,gnssbk=1' % OLD}),
])
def test_on_for_the_current_board(client, device, database, bearer, path,
                                  fields):
    send(database, device, boot_record(0, OLD, '0.4.1'))
    assert post(client, bearer, device, path, **fields).status_code == 200
    row = row_of(database, device)
    assert (row['board_config'], row['install_mode']) == (OLD, 1)
    if path == 'command':
        assert row['gnss_backup'] == 1


@needs_db
def test_install_image_in_the_api(client, device, database, bearer, logged_in,
                                  fw_dir):
    def seen():
        listed = client.get('/api/1.0/devices').get_json()
        one = [d for d in listed['devices'] if d['imei'] == device['imei']]
        got = shown(client, bearer, device)['install_image']
        assert one[0]['install_image'] == got
        return got

    publish(fw_dir, device['imei'], NEW, version='0.4.7')
    assert seen() is None                       # no board configured
    post(client, bearer, device, board_config=NEW)
    assert seen() == '0.4.7'
    post(client, bearer, device, board_config='v4.0p2')
    assert seen() is None


@needs_db
def test_an_installation_from_start_to_finish(device, database, fw_dir):
    seq = entered(database, device)
    command_waiting(database, device)
    assert row_of(database, device)['install_status'] == 'wait'

    # After the power cycle, a look a minute with nothing published.
    for _ in range(3):
        reply = send(database, device, 'F,im,%d,check' % seq)
        assert reply.split(',')[3:] == ['im=%d:%s' % (seq, NEW)]
        send(database, device, 'F,im,%d,noimage' % seq)
    send(database, device, 'A,0,installation: cannot install,aid=3')
    row = row_of(database, device)
    assert (row['install_mode'], row['install_status']) == (1, 'noimage')
    assert events(database, device).count(
        'Installation: no firmware for ' + NEW) == 1
    assert database.all('SELECT * FROM `command`')      # still waiting

    # A line about an older request changes nothing.
    send(database, device, 'F,im,%d,failed' % (seq - 1))
    assert row_of(database, device)['install_status'] == 'noimage'

    publish(fw_dir, device['imei'], NEW, version='0.4.2')
    reply = send(database, device, 'F,im,%d,check' % seq)
    assert reply.split(',')[3:] == ['im=%d:%s:0.4.2' % (seq, NEW)]
    send(database, device, 'F,im,%d,update,0.4.2' % seq)
    send(database, device, 'F,fota,staged,0.4.2,0.4.1')
    reply = send(database, device, boot_record(60, NEW, '0.4.2'))
    row = row_of(database, device)
    assert (row['install_mode'], row['install_status'], row['board'],
            row['install_ack_at']) == (0, 'done', NEW, None)
    assert 'Installation complete: ' + NEW in events(database, device)
    assert 'im=' not in reply and 'locate' in reply


@needs_db
@pytest.mark.parametrize('record_first', [False, True])
def test_the_hour_runs_out(device, database, record_first):
    """For the unit's own board too: it ends as expired, not as done."""
    for request in ({'board_config': NEW},
                    {'install_mode': True, 'board_config': OLD}):
        board = request['board_config']
        seq = entered(database, device, **request)
        command_waiting(database, device)
        if record_first:
            reply = send(database, device, boot_record(61, OLD, '0.4.1'))
            assert 'im=%d:%s' % (seq, board) in reply and 'locate' in reply
            assert row_of(database, device)['install_mode'] == 1
        send(database, device, 'F,im,%d,expired' % seq)
        row = row_of(database, device)
        assert (row['install_mode'], row['install_status'],
                row['install_ack_at']) == (0, 'expired', None)
        reply = send(database, device, boot_record(62, OLD, '0.4.1'))
        assert 'im=' not in reply
        # Said again, it changes nothing.
        send(database, device, 'F,im,%d,expired' % seq)
    assert events(database, device).count(
        'Installation: no power cycle within the hour, mode ended') == 2


@needs_db
def test_the_old_board_does_not_end_the_mode(device, database):
    send(database, device, boot_record(0, OLD, '0.4.1'))
    configure(database, device, board_config=NEW)
    reply = send(database, device, boot_record(60, OLD, '0.4.1'))
    assert row_of(database, device)['install_mode'] == 1
    assert 'im=' in reply


@needs_db
def test_a_unit_back_as_a_tracker_gets_commands_again(device, database):
    entered(database, device)
    assert row_of(database, device)['install_ack_at'] is not None
    command_waiting(database, device)
    reply = send(database, device, boot_record(60, OLD, '0.4.2'))
    row = row_of(database, device)
    assert (row['install_mode'], row['install_ack_at']) == (1, None)
    assert 'locate' in reply


@needs_db
def test_an_error_does_not_hold_commands(device, database):
    send(database, device, boot_record(0, OLD, '0.4.1'))
    seq = configure(database, device, board_config=NEW)['install_seq']
    send(database, device, 'F,im,%d,error' % seq)
    row = row_of(database, device)
    assert (row['install_status'], row['install_ack_at']) == ('error', None)


@needs_db
def test_a_board_change_reaches_a_unit_in_the_mode(client, device, database,
                                                   bearer, fw_dir):
    seq = entered(database, device)
    publish(fw_dir, device['imei'], 'v4.0p2')
    reply = post(client, bearer, device, board_config='v4.0p2')
    assert reply.status_code == 200 and 'warning' not in reply.get_json()
    new = row_of(database, device)['install_seq']
    assert new != seq
    # Its first look still names the old request; the answer has the new one.
    reply = send(database, device, 'F,im,%d,check' % seq)
    assert reply.split(',')[3:] == ['im=%d:v4.0p2:0.4.9' % new]
    send(database, device, 'F,im,%d,update,0.4.9' % new)
    assert row_of(database, device)['install_status'] == 'update'


@needs_db
@pytest.mark.parametrize('last', ['cancelled', 'expired', None])
def test_cancel_waits_for_the_unit(client, device, database, bearer, last):
    """Heard at the next look, or run out unheard; a record alone says as much."""
    seq = entered(database, device)
    command_waiting(database, device)
    assert post(client, bearer, device, install_mode=False).status_code == 200
    assert shown(client, bearer, device)['install_status'] == 'cancelling'
    reply = send(database, device, 'F,im,%d,check' % seq)
    assert reply.split(',')[3:] == ['im=0']
    assert database.all('SELECT * FROM `command`')
    assert row_of(database, device)['install_status'] == 'cancelling'
    if last:
        assert send(database, device, 'F,im,%d,%s' % (seq, last)) \
            .split(',')[3:] == ['im=0']
        assert row_of(database, device)['install_status'] == 'cancelled'
    reply = send(database, device, boot_record(60, OLD, '0.4.1'))
    assert 'locate' in reply and 'im=' not in reply
    row = row_of(database, device)
    assert (row['install_status'], row['install_ack_at']) == ('cancelled', None)
    assert events(database, device).count(
        'Installation: the unit has left the mode (cancelled)') == 1


@needs_db
def test_a_line_after_a_cancellation_still_holds(device, database):
    """The unit entered, but its first word arrived after the cancellation."""
    send(database, device, boot_record(0, OLD, '0.4.1'))
    seq = configure(database, device, board_config=NEW)['install_seq']
    configure(database, device, install_mode=False)
    assert send(database, device, 'F,im,%d,wait' % seq).split(',')[3:] == ['im=0']
    row = row_of(database, device)
    assert row['install_ack_at'] and row['install_status'] == 'cancelling'


@needs_db
def test_a_reverted_image(device, database, fw_dir):
    seq = entered(database, device)
    publish(fw_dir, device['imei'], NEW, version='0.4.2')
    send(database, device, 'F,im,%d,update,0.4.2' % seq)
    send(database, device, 'F,fota,staged,0.4.2,0.4.1')
    # MCUboot put the old image back, which is still in the mode.
    send(database, device, 'F,fota,failed,0.4.2,0.4.1')
    reply = send(database, device, 'F,im,%d,check' % seq)
    assert reply.split(',')[3:] == ['im=%d:%s' % (seq, NEW)]   # withheld
    send(database, device, 'F,im,%d,noimage' % seq)
    row = row_of(database, device)
    assert (row['install_mode'], row['install_status']) == (1, 'blocked')
    publish(fw_dir, device['imei'], NEW, version='0.4.3')
    reply = send(database, device, 'F,im,%d,check' % seq)
    assert reply.split(',')[3:] == ['im=%d:%s:0.4.3' % (seq, NEW)]


@needs_db
def test_a_late_record_does_not_end_the_mode(device, database):
    send(database, device, boot_record(120, OLD, '0.4.1'))
    configure(database, device, board_config=NEW)
    send(database, device, boot_record(0, NEW, '0.4.2', extras=',age=7200'))
    assert row_of(database, device)['install_mode'] == 1


@needs_db
def test_inhibit_is_what_the_unit_last_said(device, database):
    send(database, device, boot_record(0, OLD, '0.4.1', inhibit=1))
    assert row_of(database, device)['fota_inhibit'] == 1
    send(database, device, record(30, 51.5, -0.1, 0))   # no bd=: unchanged
    assert row_of(database, device)['fota_inhibit'] == 1
    assert configure(database, device, board_config=NEW)['install_mode'] == 0
    send(database, device, record(60, 51.5, -0.1, 0,
                                  extras=',fw=0.4.0,bd=' + OLD))
    assert row_of(database, device)['fota_inhibit'] is None


@needs_db
def test_a_unit_not_in_the_mode_is_told_im_0(device, database):
    assert send(database, device, 'F,im,5,check').split(',')[3:] == ['im=0']


@needs_db
def test_manifest_only_for_the_configured_board(device, database, fw_dir):
    imei = device['imei']
    with open(os.path.join(fw_dir, 'manifest-%s.txt' % imei), 'w') as handle:
        handle.write('version=0.4.9\nfile=fw/x.bin\nboard=%s\n' % NEW)
    configure(database, device, board_config=NEW)

    def get(query):
        session = Session()
        try:
            head, body = session.request(
                'GET /fw/manifest.txt?imei=%s&v=0.4.1%s' % (imei, query))
        finally:
            session.close()
        return head.split()[1], body

    wanted = '&board=' + NEW.replace('+', '%2B')
    status, body = get(wanted)
    assert status == '200' and b'board=' + NEW.encode() in body
    assert get('&board=v3.4%2Bkline')[0] == '404'
    assert get('')[0] == '200'                  # the ordinary check, as before
    configure(database, device, install_mode=False)
    assert get(wanted)[0] == '404'

"""Disable unit: du=1 while the column is set, cleared by the unit's F,off."""
import logging

from conftest import needs_db

from tracker import telemetry

log = logging.getLogger('test')


def fresh(database, device):
    return database.one('SELECT * FROM `device` WHERE `id` = %s',
                        (device['id'],))


def send(database, device, lines):
    return telemetry.process_lines(fresh(database, device), lines,
                                   '127.0.0.1', database, log)


@needs_db
def test_one_shot(database, device):
    assert 'du=' not in send(database, device, ['A,0,hello'])
    database.query('UPDATE `device` SET `disable_unit` = 1 WHERE `id` = %s',
                   (device['id'],))
    database.query('INSERT INTO `command` (`device_id`, `timestamp`, `command`)'
                   ' VALUES (%s, NOW(6), %s)', (device['id'], 'locate'))

    reply = send(database, device, ['A,0,hello'])
    assert reply.startswith('1,') and reply.endswith(',du=1')
    assert 'locate' not in reply        # stays queued

    reply = send(database, device, ['F,off'])
    assert 'du=' not in reply and 'locate' not in reply
    assert fresh(database, device)['disable_unit'] == 0

    # After its reset the unit gets what was waiting.
    reply = send(database, device, ['A,0,hello'])
    assert 'du=' not in reply and 'locate' in reply


@needs_db
def test_set_by_command_and_config(client, bearer, database, device):
    for path, body in (('command', {'command': 'disable_unit=1'}),
                       ('config', {'du': 1})):
        database.query('UPDATE `device` SET `disable_unit` = 0')
        body['device_id'] = device['id']
        answer = client.post('/api/1.0/%s' % path, json=body, headers=bearer)
        assert answer.status_code == 200, answer.get_data(as_text=True)
        assert fresh(database, device)['disable_unit'] == 1
    assert not database.all('SELECT * FROM `command`')

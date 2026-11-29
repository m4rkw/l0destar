"""Installation mode: changing a unit's carrier board.

``device.board`` is the board the unit last reported (``bd=``);
``device.board_config`` is the board configured for it, set from the API.
While ``device.install_mode`` is on, replies carry ``im=<seq>:<board_config>``.
The unit switches its hardware off and sleeps for an hour; a power cycle in that
hour is the swap, after which it asks every minute for the firmware of the
configured board.  It reports what happened as
``F,im,<seq>,<status>[,<version>]`` lines.  The mode ends when a record from the
new image says the unit is that board, when the unit says its hour ran out, or
when it is cancelled.

``device.install_ack_at`` says the unit is in the mode: set by an F,im line,
cleared when the unit says it has left or a record shows it running as a tracker
again.  While it is set the unit is handed no commands, and a cancellation shows
as ``cancelling``.

See docs/PROTOCOL.md, "Installation mode".
"""

import re
import time

from . import device_events, logs

# A board id as the firmware spells it: the board, then each fitted interface.
BOARD_RE = re.compile(r'^(?:bench|v[0-9]+\.[0-9]+(?:[a-z][0-9]*)?)'
                      r'(?:\+(?:can|kline|aio))*$')
BOARD_MAX = 31

# What a unit can report.  'check' is its question every minute and changes
# nothing but the time it was last heard from.
STATUSES = ('wait', 'check', 'update', 'done', 'noimage', 'blocked', 'failed',
            'inhibit', 'error', 'expired', 'cancelled')
# The unit's last word on leaving the mode.
LEFT = ('expired', 'cancelled')

UNSET = object()


def valid_board(board):
    return (isinstance(board, str) and len(board) <= BOARD_MAX
            and BOARD_RE.match(board) is not None)


def state(device):
    """The fields the API shows.  install_status is 'pending' while the mode
    is on and the unit has said nothing about this request yet."""
    on = bool(device.get('install_mode'))
    status = device.get('install_status')
    at = device.get('install_status_at')
    inhibit = device.get('fota_inhibit')
    return {
        'board_config': device.get('board_config'),
        'install_mode': on,
        'install_status': status if status or not on else 'pending',
        'install_status_at': (at.strftime('%Y-%m-%d %H:%M:%S')
                              if hasattr(at, 'strftime') else at),
        'fota_inhibit': None if inhibit is None else bool(inhibit),
    }


def changes(device, board_config=UNSET, install_mode=UNSET, now=None):
    """The device columns a request to set board_config and/or install_mode
    writes, as ([(column, value)], None), or (None, what is wrong with it).

    A configured board that differs from the one in force (board_config, else
    the reported board) turns the mode on, unless it is the board the unit
    reports (there is nothing to swap) or the unit has said it takes no updates
    (fota_inhibit 1).  A unit that has never said either way is treated as one
    that does.

    The image installed after the power cycle is board_config's, so turning the
    mode on has to name it in the same request (the reported board will do: a
    power cycle with the same board), and it cannot be cleared while the mode
    is on.  The reported board is never assumed."""
    if board_config is not UNSET and board_config is not None \
            and not valid_board(board_config):
        return None, 'board_config must be a board id such as v3.4+kline, or null'
    if install_mode is not UNSET:
        if isinstance(install_mode, int) and install_mode in (0, 1):
            install_mode = bool(install_mode)
        if not isinstance(install_mode, bool):
            return None, 'install_mode must be true or false'

    if board_config is UNSET and install_mode is UNSET:
        return [], None

    on = bool(device.get('install_mode'))
    stored = device.get('board_config')
    new = stored if board_config is UNSET else board_config
    named = board_config is not UNSET and board_config is not None
    reported = device.get('board')
    forced = (named
              and board_config not in (stored or reported, reported)
              and device.get('fota_inhibit') != 1)

    if forced and install_mode is False:
        return None, ('changing board_config turns installation mode on; '
                      'cancel it with a separate request')
    want = on or forced
    if install_mode is not UNSET:
        want = install_mode

    if install_mode is True and not on and not named:
        return None, ('turning installation mode on needs board_config in the '
                      'same request: the board the unit will be on after the '
                      'power cycle (its current board if that stays)')
    if want and new is None:
        return None, ('board_config cannot be cleared while installation mode '
                      'is on: name a board, or cancel with install_mode false')

    updates = []
    if new != stored:
        updates.append(('board_config', new))
    # A new request, which the unit tells apart by its number: the mode coming
    # on, or another board while it is on.
    if want and (not on or new != stored):
        now = time.time() if now is None else now
        seq = max(int(now), int(device.get('install_seq') or 0) + 1)
        updates += [('install_mode', 1), ('install_seq', seq),
                    ('install_status', None), ('install_status_at', None)]
    elif on and not want:
        # A unit in the mode has not heard yet.
        status = 'cancelling' if device.get('install_ack_at') else 'cancelled'
        updates += [('install_mode', 0), ('install_status', status),
                    ('install_status_at', _stamp(now))]
    return updates, None


def warning(device, updates, image_problem=None):
    """For a request that turns the mode on, or changes its board: why the unit
    would find nothing to install as things stand, or None.  Nothing is refused
    on it; the unit alerts and keeps looking.

    image_problem(device, board) is firmware.install_image_problem unless a
    test replaces it."""
    new = dict(updates)
    if 'install_seq' not in new:
        return None
    board = new.get('board_config', device.get('board_config'))
    # The reported board needs none: the unit runs its firmware already.
    if board == device.get('board'):
        return None
    if image_problem is None:
        from .firmware import install_image_problem as image_problem
    problem = image_problem(device, board)
    if problem is None:
        return None
    return 'nothing to install for %s yet: %s' % (board, problem)


def _stamp(now=None):
    return time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(now))


def _update(database, device, updates):
    database.query(
        'UPDATE `device` SET %s WHERE `id` = %%s'
        % ', '.join('`%s` = %%s' % column for column, _ in updates),
        [value for _, value in updates] + [device['id']],
    )
    device.update(updates)


def write(database, device, updates):
    """Apply what changes() returned, and note it in the event log."""
    if not updates:
        return
    before = dict(device)
    _update(database, device, updates)
    for column, value in updates:
        if column in ('board_config', 'install_mode') \
                and before.get(column) != value:
            device_events.record(database, device['id'], 'setting',
                                 device_events.setting_text(column, value))


# -- what goes to the unit ---------------------------------------------------

def token(device, version=None):
    """'im=<seq>:<board>[:<version>]' while the mode is on, else None.  The
    version, the one published for that board, goes to a unit in the mode."""
    board = device.get('board_config')
    if device.get('install_mode') and device.get('install_seq') \
            and valid_board(board):
        text = 'im=%d:%s' % (device['install_seq'], board)
        return text + ':' + version if version else text
    return None


def holds_commands(device):
    """The unit has said it is in the mode, and has not been heard out of it: it
    would discard a command."""
    return bool(device.get('install_ack_at'))


# -- what comes from the unit ------------------------------------------------

def parse_line(line):
    """(seq, status, version or None) from 'F,im,<seq>,<status>[,<version>]',
    or None."""
    parts = line.split(',')
    if len(parts) not in (4, 5) or parts[:2] != ['F', 'im']:
        return None
    seq, status = parts[2], parts[3]
    if not (seq.isascii() and seq.isdigit() and len(seq) <= 10) \
            or status not in STATUSES:
        return None
    version = parts[4] if len(parts) == 5 else None
    if version is not None and not re.match(r'^\d{1,3}\.\d{1,3}\.\d{1,3}$', version):
        return None
    return int(seq), status, version


def note_line(database, device, line, log=None, withheld=None):
    """File one F,im line.  One about another request than the current one
    changes nothing: the reply tells the unit where things stand.

    withheld(device, board) says whether the firmware published for a board is
    being held back from this device (firmware.install_withheld)."""
    log = log or logs.udp
    parsed = parse_line(line)
    if parsed is None:
        log.warning('unparsed install line from %s: %r', device['imei'], line[:80])
        return
    seq, status, version = parsed
    if seq != device.get('install_seq'):
        return
    on = bool(device.get('install_mode'))
    now = _stamp()
    new = None          # the install_status this line brings
    updates = []

    if status in LEFT:
        updates.append(('install_ack_at', None))
        if on and status == 'expired':
            updates.append(('install_mode', 0))
            new = status
        elif not on and device.get('install_status') == 'cancelling':
            new = 'cancelled'
    elif not on:
        # It entered, and its first word arrived after the cancellation.  (A
        # request that was finished, or that ran out, is not reopened.)
        if status == 'error' or device.get('install_ack_at') \
                or device.get('install_status') not in ('cancelled',
                                                        'cancelling'):
            return
        updates.append(('install_ack_at', now))
        new = 'cancelling'
    else:
        # A unit that could not take the request up is not in the mode, and
        # goes on taking commands.
        if status != 'error':
            updates.append(('install_ack_at', now))
        if status == 'noimage' and withheld is not None \
                and withheld(device, device.get('board_config')):
            status = 'blocked'
        if status != 'check':
            new = status

    changed = new is not None and new != device.get('install_status')
    if new is not None:
        updates += [('install_status', new), ('install_status_at', now)]
    if updates:
        _update(database, device, updates)
    # One event for each new state of affairs, not one for each look that finds
    # the same.
    if changed:
        device_events.record(
            database, device['id'], 'firmware',
            device_events.install_text(new, device.get('board_config'), version))
        log.info('%s installation %s%s', device['imei'], new,
                 ' ' + version if version else '')


def completes(device, board):
    """Whether a live record naming `board` ends the installation: it is the
    configured board, and the unit either reported another board until now or
    said it was updating to, or already running, the right firmware."""
    return bool(
        device.get('install_mode') and board
        and board == device.get('board_config')
        and (device.get('board') != board
             or device.get('install_status') in ('update', 'done')))


def left(database, device):
    """A unit that was in the mode is reporting as a tracker again: its hour ran
    out, it heard a cancellation, or it was flashed over USB without becoming
    the configured board.  It takes commands again."""
    cancelled = device.get('install_status') == 'cancelling'
    updates = [('install_ack_at', None)]
    if cancelled:
        updates += [('install_status', 'cancelled'),
                    ('install_status_at', _stamp())]
    _update(database, device, updates)
    if cancelled:
        device_events.record(
            database, device['id'], 'firmware',
            device_events.install_text('cancelled', device.get('board_config')))


def complete(database, device, board):
    _update(database, device,
            [('install_mode', 0), ('install_status', 'done'),
             ('install_status_at', _stamp()), ('install_ack_at', None)])
    device_events.record(database, device['id'], 'firmware',
                         device_events.install_text('complete', board))


def serves(device, requested, manifest_board):
    """Whether a unit in the mode, asking for the image of board `requested`,
    gets a manifest that names `manifest_board`."""
    return bool(
        device and device.get('install_mode')
        and requested == device.get('board_config') == manifest_board)

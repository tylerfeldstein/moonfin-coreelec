# SPDX-License-Identifier: GPL-2.0-or-later
"""The first page: Moonfin itself, in the form CoreELEC's settings add-on uses for its own pages."""
import os
import re
import shlex
import subprocess

import kodi

ENV = '/storage/moonfin/moonfin.env'  # docs/settings.md

YES_NO = {'type': 'bool'}
SETTINGS = {
    'HDMI-CEC': {
        'MOONFIN_CEC': dict(YES_NO, name='Use HDMI-CEC', default='1', info='Lets the box and the TV control each other '
                            'over the HDMI cable: power, input and the TV\'s own remote.'),
        'MOONFIN_CEC_SLEEP_WITH_TV': dict(YES_NO, name='Sleep when the TV turns off', default='1',
                                          info='The box goes to sleep when the TV does.'),
        'MOONFIN_CEC_WAKE_BY_RECEIVER': dict(YES_NO, name='A receiver may wake the box', default='0',
                                             info='The box then also wakes up when you choose it on the receiver, and '
                                             'each time the receiver turns on with that input. When off, only the TV '
                                             'and the box\'s own remote wake it.'),
        'MOONFIN_CEC_ACTIVATE_ON_START': dict(YES_NO, name='Turn the TV on when Moonfin starts', default='0',
                                              info='Also takes the TV\'s input. This happens at every start of '
                                              'Moonfin, not only when you turn the box on.'),
        'MOONFIN_CEC_NAME': {'type': 'text', 'name': 'Name on the TV', 'default': 'CoreELEC',
                             'check': r'^[ -~]{1,14}$',
                             'info': 'What the TV calls this input. 14 letters at most, without accents.'},
    },
    'Remote': {
        'MOONFIN_KEY_REPEAT': {'type': 'text', 'name': 'Holding a button', 'default': '500,50',
                               'check': r'^(0|\d{2,4},\d{2,4})$',
                               'info': 'How long to hold a button before it repeats, and the time between repeats, '
                               'in milliseconds. 0 turns repeating off.'},
    },
    'Sound and picture': {
        'MAML_IGNORE_AUD_CAP': dict(YES_NO, name='Send every surround format', default='0',
                                    info='Sends the sound untouched, whatever the TV or receiver says it can play. '
                                    'Turn it off again if a film stays silent.'),
        'MAML_HDMI_SETTLE_MS': {'type': 'text', 'name': 'Wait after a change of picture mode', 'default': '3000',
                                'check': r'^\d{1,5}$',
                                'info': 'In milliseconds. A receiver that is slow to show a picture may need more.'},
    },
    'Finding faults': {
        'MAML_LOG': {'type': 'bool', 'name': 'Detailed playback log', 'default': 'info', 'on': 'debug',
                     'off': 'info', 'info': 'Writes much more to the log. Turn it off when you are done.'},
        'MOONFIN_CEC_LOG': dict(YES_NO, name='Log every HDMI-CEC message', default='0',
                                info='Turn it off when you are done.'),
    },
}
ACTIONS = {
    'show_log': ('Show Moonfin\'s log', 'The last 300 lines.'),
    'restart_moonfin': ('Restart Moonfin', 'What is playing stops. It takes a few seconds.'),
    'sleep': ('Put the box to sleep', 'This page can\'t reach the box again until you wake it.'),
    'reboot': ('Restart the box', 'What is playing stops. It takes about a minute.'),
}


def read():
    """The file as the shell that starts Moonfin reads it. The last line for a name counts."""
    found = {}
    try:
        with open(ENV, encoding='utf-8') as f:
            for line in f:
                name, sign, value = line.strip().removeprefix('export ').partition('=')
                if sign and re.fullmatch(r'\w+', name):
                    try:
                        found[name] = ' '.join(shlex.split(value, comments=True))
                    except ValueError:
                        found[name] = value
    except OSError:
        pass
    return found


def write(name, value):
    """Set one name, or take it out when value is None. Every other line stays as it is."""
    try:
        with open(ENV, encoding='utf-8') as f:
            lines = f.read().splitlines()
    except FileNotFoundError:
        lines = []
    lines = [line for line in lines if not re.match(rf'\s*(export\s+)?{name}=', line)]
    if value is not None:
        lines.append(f'{name}={shlex.quote(value)}')
    if not lines:
        if os.path.exists(ENV):
            os.remove(ENV)
        return
    with open(ENV + '.new', 'w', encoding='utf-8') as f:
        f.write(''.join(line + '\n' for line in lines))
        f.flush()
        os.fsync(f.fileno())
    os.replace(ENV + '.new', ENV)


class moonfin:
    ENABLED = True
    menu = {'0': {'name': 'Moonfin', 'menuLoader': 'load_menu', 'listTyp': 'list',
                  'InfoText': 'The settings of Moonfin that are not on the TV'}}

    def __init__(self, oe):
        self.oe = oe
        self.struct = {}
        for order, (group, entries) in enumerate(SETTINGS.items()):
            self.struct[group] = {'order': order, 'name': group, 'settings': {
                name: {'order': i, 'name': s['name'], 'type': s['type'], 'value': '', 'action': 'save',
                       'InfoText': s['info']} for i, (name, s) in enumerate(entries.items())}}
        self.struct['This box'] = {'order': 99, 'name': 'This box', 'settings': {
            action: {'order': i, 'name': name, 'type': 'button', 'value': '', 'action': action, 'InfoText': info}
            for i, (action, (name, info)) in enumerate(ACTIONS.items())}}

    def load_menu(self, item):
        now = read()
        for group, entries in SETTINGS.items():
            for name, s in entries.items():
                value = now.get(name, s['default'])
                if s['type'] == 'bool':
                    value = str(int(value == s.get('on', '1')))
                self.struct[group]['settings'][name]['value'] = value
        self.oe.winOeMain.build_menu(self.struct)

    def save(self, listItem):
        name, value = listItem.getProperty('entry'), listItem.getProperty('value').strip()
        s = SETTINGS[listItem.getProperty('category')][name]
        if s['type'] == 'bool':
            value = s.get('on', '1') if value == '1' else s.get('off', '0')
        elif not re.match(s['check'], value):
            kodi.Dialog().ok(s['name'], f'"{value}" does not work here.\n{s["info"]}')
            return
        if value == read().get(name, s['default']):
            return
        write(name, None if value == s['default'] else value)
        self.restart_moonfin(question='Saved. Moonfin uses it after a restart. What is playing stops.', no='Later')

    def show_log(self, listItem=None):
        log = subprocess.run(['journalctl', '-u', 'moonfin', '-n', '300', '--no-pager', '-o', 'short'],
                             stdout=subprocess.PIPE, text=True, errors='replace').stdout
        kodi.Dialog().textviewer('Moonfin\'s log', log or 'The log is empty.')

    def restart_moonfin(self, listItem=None, question='What is playing stops. It takes a few seconds.', no='Cancel'):
        if kodi.Dialog().yesno('Restart Moonfin?', question, no, 'Restart Moonfin'):
            subprocess.run(['systemctl', 'restart', '--no-block', 'moonfin.service'])
            kodi.notice('Moonfin', 'Restarting')

    def sleep(self, listItem=None):
        if kodi.Dialog().yesno('Put the box to sleep?', 'What is playing stops.', 'Cancel', 'Sleep'):
            subprocess.run(['systemctl', 'suspend', '--no-block'])

    def reboot(self, listItem=None):
        if kodi.Dialog().yesno('Restart the box?', 'What is playing stops. It takes about a minute.', 'Cancel',
                               'Restart'):
            kodi.restart()

    def exit(self):
        pass

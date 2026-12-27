# SPDX-License-Identifier: GPL-2.0-or-later
"""What CoreELEC's settings add-on needs from Kodi, drawn on a web page instead of the TV.

The add-on keeps its lists and values itself and only asks Kodi for windows, list items and dialogs. This file has
those under the same names, for the four modules xbmc, xbmcgui, xbmcaddon and xbmcvfs at once. The page asks for
snapshot() whenever something changed, and answers dialogs through answer().

One thread runs the add-on's window, as in Kodi. A dialog holds that thread until somebody answers it.
"""
import itertools
import os
import queue
import re
import subprocess
import sys
import threading
import time
import traceback

ADDON_DIR = '/usr/share/kodi/addons/service.coreelec.settings'
LOGDEBUG, LOGINFO, LOGWARNING, LOGERROR = 0, 1, 2, 3
INPUT_ALPHANUM, INPUT_NUMERIC, INPUT_DATE, INPUT_TIME, INPUT_IPADDRESS, INPUT_PASSWORD = range(6)
ALPHANUM_HIDE_INPUT = 2
NOTIFICATION_INFO, NOTIFICATION_WARNING, NOTIFICATION_ERROR = 'info', 'warning', 'error'
GONE = 300  # seconds without a page after which an open question counts as cancelled

changed = threading.Condition()
revision = 1
last_seen = 0.0     # when a page last asked for the screen
windows = []        # open windows, the last one is on top
dialogs = []        # open dialogs, the last one is on top
notices = []        # (id, title, text)
jobs = queue.Queue()
working = False
pressed = ('', False)  # the name of the row somebody pressed last, and whether its value is a secret
numbers = itertools.count(1)


def touch():
    global revision
    with changed:
        revision += 1
        changed.notify_all()


def plain(text):
    """Kodi's text codes: a new line for [CR], nothing for bold and colours."""
    text = str(text).replace('[CR]', '\n')
    return re.sub(r'\[/?(?:B|I|LIGHT|UPPERCASE|LOWERCASE|COLOR|TITLE)(?: [^\]]*)?\]', '', text).strip()


# xbmc

def log(message, level=LOGDEBUG):
    if level >= LOGWARNING:
        print(message, file=sys.stderr, flush=True)


def notice(title, text):
    notices.append((next(numbers), plain(title), plain(text)))
    del notices[:-5]
    touch()


def restart():
    subprocess.Popen(['systemctl', 'reboot'])


def executebuiltin(command, wait=False):
    if command == 'Reboot':
        restart()
    elif command.startswith('Notification('):
        parts = re.findall(r'"([^"]*)"', command)
        notice(parts[0], parts[1])


def executeJSONRPC(request):
    return '{}'


def getLanguage(*args):
    return 'English'


def getInfoLabel(name):
    return ''


def getGlobalIdleTime():
    return 0


class Player:
    def isPlaying(self):
        return False


class Monitor:
    def abortRequested(self):
        return False

    def waitForAbort(self, seconds=0):
        time.sleep(seconds)
        return False


class Keyboard:
    def __init__(self, default='', heading='', hidden=False):
        self.text, self.heading, self.hidden, self.confirmed = default, heading or pressed[0], hidden or pressed[1], False

    def setDefault(self, text):
        self.text = text

    def doModal(self, autoclose=0):
        got = ask('input', title=self.heading, value=self.text, hidden=self.hidden)
        self.confirmed = got is not None
        if self.confirmed:
            self.text = str(got)

    def isConfirmed(self):
        return self.confirmed

    def getText(self):
        return self.text


# xbmcaddon and xbmcvfs

def read_strings(language='resource.language.en_gb'):
    found = {}
    try:
        with open(f'{ADDON_DIR}/resources/language/{language}/strings.po', encoding='utf-8') as f:
            for block in f.read().split('\n\n'):
                number = re.search(r'^msgctxt "#(\d+)"', block, re.M)
                if number:
                    text = {k: ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', v)) for k, v in
                            re.findall(r'^(msgid|msgstr) ((?:"(?:[^"\\]|\\.)*"\n?)+)', block, re.M)}
                    text = text.get('msgstr') or text.get('msgid', '')
                    found[int(number[1])] = re.sub(r'\\(.)', lambda m: {'n': '\n', 't': '\t'}.get(m[1], m[1]), text)
    except OSError:
        pass
    return found


strings = {}


def text(code):
    if isinstance(code, str):
        return code
    if not strings:
        strings.update(read_strings())
    return strings.get(code, '')


class Addon:
    def __init__(self, id=None):
        pass

    def getAddonInfo(self, name):
        return {'path': ADDON_DIR, 'name': 'CoreELEC'}.get(name, '')

    def getLocalizedString(self, code):
        return text(code)


def translatePath(path):
    return path


class configini:
    """/flash/config.ini, which Kodi for CoreELEC can read. Nothing the page shows writes to it."""

    def get(self, name, default=''):
        try:
            with open('/flash/config.ini', encoding='utf-8') as f:
                found = re.findall(rf'^\s*{re.escape(name)}=[\'"]?([^\'"#\n]*)', f.read(), re.M)
            return found[-1].strip() if found else default
        except OSError:
            return default


# xbmcgui: dialogs

def ask(kind, **what):
    """Show a dialog and wait for the answer. None means cancelled."""
    dialog = dict(what, id=next(numbers), kind=kind, title=plain(what.get('title', '')),
                  text=plain(what.get('text', '')))
    dialog['done'] = threading.Event()
    dialogs.append(dialog)
    touch()
    asked = time.monotonic()
    while not dialog['done'].wait(1):
        if time.monotonic() - max(asked, last_seen) > GONE:
            break
    dialogs.remove(dialog)
    touch()
    return dialog.get('answer')


def answer(number, value):
    for dialog in dialogs:
        if dialog['id'] == number:
            if dialog['kind'] == 'progress':
                dialog['cancelled'] = True
            else:
                dialog['answer'] = value
                dialog['done'].set()
            touch()
            return


class Dialog:
    def ok(self, heading, message='', *more):
        return ask('ok', title=heading, text='\n'.join([str(message), *map(str, more)])) is not None

    def yesno(self, heading, message='', nolabel='', yeslabel='', *args, **kwargs):
        return ask('yesno', title=heading, text=message, no=plain(nolabel) or 'No',
                   yes=plain(yeslabel) or 'Yes') is True

    def select(self, heading, options, autoclose=0, preselect=-1, useDetails=False):
        got = ask('select', title=heading, options=[plain(o) for o in options], chosen=preselect)
        return got if isinstance(got, int) and 0 <= got < len(options) else -1

    def input(self, heading, defaultt='', type=INPUT_ALPHANUM, option=0, autoclose=0):
        got = ask('input', title=heading, value=defaultt, numeric=type == INPUT_NUMERIC,
                  hidden=option == ALPHANUM_HIDE_INPUT or 'password' in plain(heading).lower())
        return '' if got is None else str(got)

    def numeric(self, type, heading, defaultt='', bHiddenInput=False):
        got = ask('input', title=heading, value=defaultt, numeric=type == 0, hidden=bHiddenInput)
        return '' if got is None else str(got)

    def textviewer(self, heading, text, usemono=False):
        ask('text', title=heading, text=text)

    def notification(self, heading, message, icon='', time=5000, sound=True):
        notice(heading, message)

    def browse(self, type, heading, shares, mask='', useThumbs=False, treatAsFolder=False, defaultt='', *more):
        """Pick a folder (type 0) or a file. Like Kodi, a folder ends with a slash and '' means cancelled."""
        folder = defaultt if os.path.isdir(defaultt) else '/storage/'
        while True:
            names = sorted(os.listdir(folder), key=str.lower)
            names = [n for n in names if not n.startswith('.')]
            inside = [n + '/' for n in names if os.path.isdir(os.path.join(folder, n))]
            files = [] if type == 0 else [n for n in names if os.path.isfile(os.path.join(folder, n))
                                          and (not mask or n.endswith(tuple(mask.split('|'))))]
            top = (['Use this folder'] if type == 0 else []) + ([] if folder == '/' else ['One folder up'])
            got = self.select(f'{plain(heading)}\n{folder}', top + inside + files)
            if got < 0:
                return ''
            if got < len(top):
                if top[got] == 'Use this folder':
                    return os.path.join(folder, '')
                folder = os.path.dirname(folder.rstrip('/')) or '/'
                continue
            path = os.path.join(folder, (inside + files)[got - len(top)])
            if not path.endswith('/'):
                return path
            folder = path


class DialogProgress:
    def create(self, heading, message=''):
        self.dialog = {'id': next(numbers), 'kind': 'progress', 'title': plain(heading), 'text': plain(message),
                       'percent': 0}
        dialogs.append(self.dialog)
        touch()

    def update(self, percent, message=None):
        now = {'percent': max(0, min(100, int(percent)))}
        if message is not None:
            now['text'] = plain(message)
        if any(self.dialog[k] != v for k, v in now.items()):
            self.dialog.update(now)
            touch()

    def iscanceled(self):
        return self.dialog.get('cancelled', False)

    def close(self):
        if self.dialog in dialogs:
            dialogs.remove(self.dialog)
            touch()


# xbmcgui: windows

class ListItem:
    def __init__(self, label='', *args, **kwargs):
        self.id, self.label, self.properties = next(numbers), label, {}

    def getLabel(self):
        return self.label

    def setLabel(self, label):
        self.label = label
        touch()

    def getProperty(self, name):
        return self.properties.get(name.lower(), '')

    def setProperty(self, name, value):
        value = str(value)
        if self.properties.get(name.lower()) != value:
            self.properties[name.lower()] = value
            touch()


class Control:
    """Any part of a window: a list, a label, a button or a progress bar."""

    def __init__(self):
        self.items, self.position, self.label, self.visible, self.percent = [], 0, '', False, 0

    def addItem(self, item):
        self.items.append(item)
        touch()

    def removeItem(self, index):
        del self.items[index]
        touch()

    def reset(self):
        self.items, self.position = [], 0
        touch()

    def size(self):
        return len(self.items)

    def getListItem(self, index):
        return self.items[index]

    def getSelectedPosition(self):
        return self.position if self.items else -1

    def getSelectedItem(self):
        return self.items[self.position] if 0 <= self.position < len(self.items) else None

    def selectItem(self, index):
        self.position = index

    def getLabel(self):
        return self.label

    def setLabel(self, label, *args, **kwargs):
        self.label = str(label)
        touch()

    setText = setLabel

    def setVisible(self, visible):
        self.visible = visible
        touch()

    def setPercent(self, percent):
        self.percent = int(percent)
        touch()

    def nothing(self, *args, **kwargs):
        pass

    setAnimations = controlUp = controlDown = controlLeft = controlRight = nothing


class WindowXMLDialog:
    def __new__(cls, *args, **kwargs):
        self = object.__new__(cls)
        self.controls, self.properties, self.focus, self.closed = {}, {}, 0, False
        return self

    def getControl(self, number):
        return self.controls.setdefault(int(number), Control())

    def removeControl(self, control):
        pass

    def getFocusId(self):
        return self.focus

    def setFocusId(self, number):
        self.focus = number

    def setProperty(self, name, value):
        self.properties[name] = str(value)
        touch()

    def getProperty(self, name):
        return self.properties.get(name, '')

    def clearProperty(self, name):
        self.properties.pop(name, None)
        touch()

    def show(self):
        if self not in windows:
            windows.append(self)
        touch()

    def close(self):
        self.closed = True
        if self in windows:
            windows.remove(self)
        touch()

    def doModal(self):
        self.closed = False
        self.show()
        self.onInit()
        work(lambda: self.closed)
        self.close()

    def onInit(self):
        pass


def do(job):
    """Hand something to the window's thread. The page shows that it is busy from this moment."""
    global working
    working = True
    jobs.put(job)
    touch()


def work(finished):
    """Do what do() was given, one thing after another, until finished() is true.

    A window can open another one and wait for it. This then runs inside itself, and is ready for the inner window.
    """
    global working
    outer, working = working, False
    touch()
    while not finished():
        try:
            job = jobs.get(timeout=0.5)
        except queue.Empty:
            continue
        try:
            job()
        except Exception:
            traceback.print_exc()
        working = not jobs.empty()
        touch()
    working = outer
    touch()


# What the page shows

def secret(item):
    return any(s in item.getProperty('entry').lower() for s in ('password', 'passphrase', '_pin'))


def row(item):
    p = item.properties
    kind, value = p.get('typ', ''), p.get('value', '')
    shown = {'id': item.id, 'label': plain(item.label), 'type': kind}
    if p.get('infotext'):
        shown['info'] = plain(p['infotext'])
    if kind == 'bool':
        shown['on'] = value.lower() in ('1', 'true')
    elif secret(item):
        shown['value'] = 'Set' if value else ''
    elif kind not in ('button', 'separator'):
        shown['value'] = plain(p.get('display_label') or value.replace('None', ''))
    for name in ('state', 'strength', 'security', 'favorite', 'nettype', 'address', 'paired', 'connected', 'icon'):
        if name in p:
            shown[name] = p[name]
    return shown


def snapshot():
    shown = {'revision': revision, 'working': working, 'open': False,
             'notices': [{'id': i, 'title': t, 'text': m} for i, t, m in notices],
             'dialog': next(({k: v for k, v in d.items() if k not in ('done', 'answer')}
                             for d in dialogs[-1:]), None)}
    menus = [w for w in windows if hasattr(w, 'guiMenList')]
    if menus:
        window = menus[-1]
        menu = window.getControl(window.guiMenList)
        chosen = menu.getSelectedItem()
        shown.update(open=True, inner=len(menus) > 1, menu=[
            {'id': i.id, 'label': plain(i.label), 'module': i.getProperty('modul'),
             'info': plain(i.getProperty('InfoText'))} for i in list(menu.items)])
        if chosen:
            number = int(chosen.getProperty('listTyp') or 0)
            shown.update(chosen=chosen.id, list=number, rows=[row(i) for i in list(window.getControl(number).items)])
            if number == window.guiBtList:
                shown['note'] = plain(window.getControl(1301).label)
        shown['buttons'] = [{'id': b['id'], 'label': plain(window.getControl(b['id']).label)}
                            for b in window.buttons.values() if window.getControl(b['id']).visible]
    pins = [w for w in windows if not hasattr(w, 'guiMenList')]
    if pins and not shown['dialog']:
        c = pins[-1].getControl
        shown['pairing'] = {'title': plain(c(1700).label), 'percent': c(1704).percent,
                            'text': '\n'.join(plain(c(n).label) for n in (1701, 1702, 1703)).strip()}
    return shown


# What the page asks for

def choose_menu(number):
    window = windows[-1]
    menu = window.getControl(window.guiMenList)
    for i, item in enumerate(menu.items):
        if item.id == number:
            menu.selectItem(i)
            window.getControl(window.guiList).reset()  # so that nothing old stays if the new list can't load
            window.lastMenu = -1
            window.onFocus(window.guiMenList)


def press(number):
    """A row or one of the buttons below the list, as the remote's OK would."""
    global pressed
    window = windows[-1]
    if number in [b['id'] for b in window.buttons.values()]:
        return window.onClick(number)
    chosen = window.getControl(window.guiMenList).getSelectedItem()
    kind = int(chosen.getProperty('listTyp'))
    for i, item in enumerate(window.getControl(kind).items):
        if item.id == number:
            window.getControl(kind).selectItem(i)
            pressed = plain(item.label), secret(item)
            window.onClick(kind)
            return


for name in ('xbmc', 'xbmcgui', 'xbmcaddon', 'xbmcvfs'):
    sys.modules[name] = sys.modules[__name__]

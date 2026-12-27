#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""CoreELEC's settings as a web page, for a box that runs Moonfin instead of Kodi.

This runs CoreELEC's own settings add-on, unchanged, from the box. kodi.py stands in for Kodi and moonfin.py adds the
first page. systemd holds port 80 and starts this when somebody opens the page; ten minutes after the last page is
closed it ends. It also starts once with the box, because the add-on sets the fan, the processor and the hard disk
timers anew each time, and without Kodi nobody else does that.

Sign in with the password of root, the one SSH asks for, or with the one in /storage/moonfin/web-password. The page
can do anything root can.
"""
import base64
import ctypes
import glob
import hashlib
import hmac
import http.cookies
import http.server
import json
import os
import re
import socket
import sys
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import kodi  # noqa: E402  first, because the add-on looks for Kodi's modules

sys.path.insert(1, kodi.ADDON_DIR)
sys.dont_write_bytecode = True

LEFT = 60       # seconds without a page after which the add-on's window closes
IDLE = 600      # and after which this program ends
DAYS = 30       # how long a sign-in lasts
SHADOW = '/etc/shadow'
OWN = '/storage/moonfin/web-password'  # a password for this page alone, for a box where root has none


# Signing in

crypt_lock = threading.Lock()
for name in ('libcrypt.so.2', 'libcrypt.so.1'):
    try:
        libcrypt = ctypes.CDLL(name)
        break
    except OSError:
        pass
libcrypt.crypt.restype = ctypes.c_char_p
good_headers = set()


def root_hash():
    with open(SHADOW, encoding='utf-8') as f:
        return re.search(r'^root:([^:]*):', f.read(), re.M)[1]


def password_ok(password):
    stored, own = root_hash(), first_line(OWN)
    with crypt_lock:
        if len(own) >= 8 and hmac.compare_digest(password.encode(), own.encode()):
            return True
        if len(stored) >= 13 and password:  # shorter ones mean that root has no password or can't use one
            got = libcrypt.crypt(password.encode(), stored.encode())
            if got and hmac.compare_digest(got, stored.encode()):
                return True
        time.sleep(1)  # while holding the lock: one guess a second, for everybody together
        return False


def sign(until):
    """A sign-in needs no memory here: it is a date, signed with something that changes with the password."""
    with open('/etc/machine-id', encoding='utf-8') as f:
        key = hashlib.sha256('\0'.join((root_hash(), first_line(OWN), f.read())).encode()).digest()
    return f'{until}.{hmac.new(key, str(until).encode(), hashlib.sha256).hexdigest()}'


def cookie_ok(header):
    try:
        value = http.cookies.SimpleCookie(header)['moonfin'].value
        until = int(value.partition('.')[0])
        return until > time.time() and hmac.compare_digest(value, sign(until))
    except (KeyError, ValueError, http.cookies.CookieError):
        return False


def header_ok(header):
    """HTTP Basic, for a reverse proxy that signs people in by itself."""
    if not header.startswith('Basic '):
        return False
    known = hashlib.sha256('\0'.join((header, root_hash(), first_line(OWN))).encode()).digest()
    if known in good_headers:
        return True
    try:
        user, _, password = base64.b64decode(header[6:]).decode().partition(':')
    except ValueError:
        return False
    if user == 'root' and password_ok(password):
        good_headers.add(known)
        return True
    return False


# The add-on

def load():
    """Load the add-on and leave out what only makes sense with Kodi."""
    import oe
    import moonfin
    oe._ = kodi.text
    oe.load_modules()
    modules = oe.dictModules
    modules['moonfin'] = moonfin.moonfin(oe)
    os.makedirs(oe.TEMP, exist_ok=True)

    system = modules['system']
    system.load_values()
    system.BACKUP_DIRS = system.BACKUP_DIRS + ['/storage/moonfin/data']
    add_folder = system.tar_add_folder

    def tar_add_folder(tar, folder, *more):
        system.last_backup = tar
        if folder == '/storage/moonfin/data':  # and the two files beside it, because the add-on only takes folders
            for name in (moonfin.ENV, '/storage/moonfin/keymap.conf'):
                if os.path.exists(name):
                    tar.add(name)
        return add_folder(tar, folder, *more)
    system.tar_add_folder = tar_add_folder
    backup = system.do_backup

    def do_backup(listItem=None):
        system.last_backup = None
        backup(listItem)
        tar = system.last_backup
        if tar and tar.closed and os.path.exists(tar.name):  # the add-on itself ends without a word
            kodi.Dialog().ok('Backup saved', f'{tar.name}\n{os.path.getsize(tar.name) / 1e6:.1f} MB. '
                             'Copy it to another computer, because a reset or a broken box takes it along.')
    system.do_backup = do_backup
    for group in ('pinlock',        # locks the window in Kodi
                  'keyboard',       # for Kodi's own keyboard
                  'debug'):         # puts the logs on a public web site; Moonfin's page shows them here instead
        system.struct[group]['hidden'] = 'true'
    system.struct['reset']['settings']['xbmc_reset']['hidden'] = 'true'

    # Moonfin is built for one version of CoreELEC, so CoreELEC never updates itself here.
    updates = modules['updates']
    updates.update_disabled = True  # the add-on's own switch: it starts no search for updates
    install = updates.do_manual_update

    def do_manual_update(listItem=None):
        if not updates.struct['update']['settings']['Channel']['value']:  # the add-on would show an empty list
            kodi.Dialog().ok('Available versions', 'Choose an update channel first.')
        elif kodi.Dialog().yesno(
                'Moonfin has to be built again',
                'Moonfin only fits the CoreELEC it was built for. After an update the TV can stay black until you have '
                'built and installed Moonfin for the new version. If you use the kernel fixes, take them out first.\n'
                'The guide is docs/updating.md in the repository.', 'Cancel', 'Choose a version'):
            install(listItem)
    updates.do_manual_update = do_manual_update
    entries = updates.struct['update']['settings']
    for name in ('AutoUpdate', 'UpdateNotify', 'SubmitStats', 'Update2NextStable'):
        entries[name]['hidden'] = 'true'

    services = modules['services']
    for name in ('switch_audio_device', 'restore_audio_device', 'notify_connected', 'idle_timeout',  # Kodi's sound
                 'connect_paired'):                                                                  # start_rest()
        if name in services.struct['bluez']['settings']:
            services.struct['bluez']['settings'][name]['hidden'] = 'true'
    modules['hardware'].start_service()
    return oe


started = False


def start_rest(oe):
    """What only the open window needs: the network's and Bluetooth's questions, and the list of versions."""
    global started
    if started:
        return
    started = True
    import dbus_utils
    dbus_utils.LOOP_THREAD.start()
    oe.is_service = True
    for name in ('connman', 'bluetooth'):
        if name in oe.dictModules and oe.dictModules[name].ENABLED:
            if name == 'bluetooth':
                # BlueZ and the remote find each other alone. Without this the add-on would call every paired device.
                class Quiet:
                    is_alive = staticmethod(lambda: True)
                    stop = join = staticmethod(lambda *a: None)
                oe.dictModules[name].connection_thread = Quiet
            oe.dictModules[name].start_service()
    oe.dictModules['updates'].load_values()
    oe.dictModules['updates'].struct['update']['settings']['AutoUpdate']['value'] = 'manual'
    oe.is_service = False


def window(oe):
    """Open the add-on's window while a page is open, on this one thread, like Kodi."""
    while True:
        with kodi.changed:
            kodi.changed.wait_for(lambda: time.monotonic() - kodi.last_seen < LEFT and kodi.last_seen, 5)
        if kodi.last_seen and time.monotonic() - kodi.last_seen < LEFT:
            kodi.working = True  # until the window is filled
            try:
                start_rest(oe)
                oe.openConfigurationWindow()
            except Exception:
                traceback.print_exc()
            kodi.working = False
            time.sleep(1)


def watch(oe, server):
    """Close the window once nobody looks, and end some time later."""
    begin = time.monotonic()
    while True:
        time.sleep(5)
        away = time.monotonic() - max(begin, kodi.last_seen)
        if kodi.windows and away > LEFT and not kodi.working:
            kodi.do(lambda: [w.close() for w in list(kodi.windows)])
        if away > IDLE and not kodi.windows and not kodi.dialogs and not kodi.working:
            if started:
                oe.stop_service()
            os._exit(0)


# The web server

class Page(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version, sys_version = 'moonfin', ''
    timeout = 60

    def log_message(self, *args):
        pass

    def reply(self, code, body=b'', kind='application/json', **headers):
        if not isinstance(body, bytes):
            body = json.dumps(body).encode()
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Referrer-Policy', 'no-referrer')
        self.send_header('Content-Security-Policy', "default-src 'none'; style-src 'unsafe-inline'; "
                         "script-src 'unsafe-inline'; connect-src 'self'; img-src data:; base-uri 'none'; "
                         "form-action 'none'; frame-ancestors 'none'")
        for name, value in headers.items():
            self.send_header(name.replace('_', '-'), value)
        self.end_headers()
        self.wfile.write(body)

    def signed_in(self):
        return cookie_ok(self.headers.get('Cookie', '')) or header_ok(self.headers.get('Authorization', ''))

    def do_GET(self):
        path, _, query = self.path.partition('?')
        if path == '/':
            with open(f'{HERE}/index.html', 'rb') as f:
                return self.reply(200, f.read(), 'text/html; charset=utf-8')
        if path != '/state':
            return self.reply(404, {})
        if not self.signed_in():
            return self.reply(401, {})
        kodi.last_seen = time.monotonic()
        seen = re.search(r'\bseen=(\d+)', query)
        with kodi.changed:
            kodi.changed.notify_all()
            kodi.changed.wait_for(lambda: not seen or kodi.revision != int(seen[1]), 20)
        kodi.last_seen = time.monotonic()
        self.reply(200, dict(kodi.snapshot(), about=about(), proxy='Authorization' in self.headers))

    def do_POST(self):
        # Another web site can't send this content type without asking, and it is never told yes.
        size = int(self.headers.get('Content-Length') or 0)
        if self.headers.get('Content-Type') != 'application/json' or size > 65536:
            self.close_connection = True
            return self.reply(400, {})
        try:
            asked = json.loads(self.rfile.read(size))
        except ValueError:
            return self.reply(400, {})
        if self.path == '/signin':
            if not password_ok(str(asked.get('password', ''))):
                return self.reply(403, {})
            until = int(time.time()) + DAYS * 86400
            secure = '; Secure' if self.headers.get('X-Forwarded-Proto') == 'https' else ''
            return self.reply(200, {}, Set_Cookie=f'moonfin={sign(until)}; Max-Age={DAYS * 86400}; Path=/; HttpOnly; '
                              f'SameSite=Strict{secure}')
        if not self.signed_in():
            return self.reply(401, {})
        kodi.last_seen = time.monotonic()
        if self.path == '/signout':
            return self.reply(200, {}, Set_Cookie='moonfin=; Max-Age=0; Path=/; HttpOnly; SameSite=Strict')
        if self.path == '/answer':
            kodi.answer(asked.get('id'), asked.get('value'))
        elif self.path in ('/menu', '/press') and isinstance(asked.get('id'), int):
            if kodi.working or not kodi.windows:
                return self.reply(409, {})
            what, number = kodi.choose_menu if self.path == '/menu' else kodi.press, asked['id']
            kodi.do(lambda: what(number))
        elif self.path == '/back':
            if len(kodi.windows) > 1 and not kodi.working:
                kodi.windows[-1].close()
        else:
            return self.reply(404, {})
        self.reply(200, {})


def first_line(path, default=''):
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            return f.readline().strip('\0\n ')
    except OSError:
        return default


facts = {}


def about():
    if facts.get('until', 0) < time.monotonic():
        import oe
        disk, room = os.statvfs('/storage'), {}
        with open('/proc/meminfo', encoding='utf-8') as f:
            room = {line.split(':')[0]: int(line.split()[1]) for line in f}
        try:
            with open('/storage/moonfin/current/moonfin-version.json', encoding='utf-8') as f:
                version = json.load(f)['version']
        except (OSError, ValueError, KeyError):
            version = ''
        heat = [int(first_line(p, '0') or 0) for p in glob.glob('/sys/class/thermal/thermal_zone*/temp')]
        facts.update(until=time.monotonic() + 10, shown={
            'name': first_line('/etc/hostname') or socket.gethostname(),
            'box': first_line('/proc/device-tree/model'), 'moonfin': version,
            'coreelec': oe.VERSION, 'up': int(float(first_line('/proc/uptime', '0').split()[0])),
            'heat': round(max(heat, default=0) / 1000),
            'disk_free': disk.f_frsize * disk.f_bavail, 'disk': disk.f_frsize * disk.f_blocks,
            'memory_free': room.get('MemAvailable', 0) * 1024, 'memory': room.get('MemTotal', 0) * 1024,
        })
    return facts['shown']


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], (ConnectionError, TimeoutError)):
            traceback.print_exc()


def main():
    server = Server(('', int(sys.argv[1]) if len(sys.argv) > 1 else 80), Page, bind_and_activate=False)
    if os.environ.get('LISTEN_FDS') == '1':
        server.socket.close()
        server.socket = socket.socket(fileno=3)
    else:
        server.server_bind()
        server.server_activate()
    oe = load()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    threading.Thread(target=watch, args=(oe, server), daemon=True).start()
    window(oe)


main()

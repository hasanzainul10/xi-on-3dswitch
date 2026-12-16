"""Runs XI: Forever Offline's server alone, without its game.

  py -3.12 tools/forever_offline_server.py [--kit <folder>]
  py -3.12 tools/forever_offline_server.py --cli [--kit <folder>]
                                           [--lan [<address>]] [--no-ah]

The launcher starts the server only with the game. This starts what its
PLAY starts before the game: MariaDB, then xi_connect, xi_world,
xi_search, xi_profile and xi_map three seconds apart, and the auction
house simulator once the world is ready. Their logs go to the kit's logs
folder, as the launcher's do. Enter or Ctrl+C stops them; MariaDB keeps
running, as the launcher leaves it.

The settings PLAY writes (rates, house rules, conquest) stay in the
server's settings and database, so press PLAY once after changing them in
the launcher.

--lan gives the zones this PC's LAN address while the server runs (the
address the 3DS signs in to; the default is the one Windows would use to
reach the internet) and puts the old one back when it stops.

With no --cli, a window does the same with the LAN address, and once the
world is ready shows a QR code that the 3DS's "Scan QR code" reads: the
address, the game and loader versions, and the sign-in the launcher keeps
(game_user and game_pass in its config.json). The code holds the password
as plain text, for a server only this LAN reaches; "Hide code" covers it.
It needs the qrcode package (pip install qrcode).

"New account" makes an account with the Name and Password above, with
the kit's own setup code, for a friend's 3DS on this world. The code
then holds that sign-in, and the friend's 3DS makes its characters at
sign-in.

Both start forever_offline_menu.py too, on port 54290 of the address the
3DS signs in to: the 3DS's Squad, Hardcore and visit pages at sign-in,
and its Co-op page in game, which hosts friends. It answers only with
an account's own password, about that account's own characters. When
the port is taken, the world runs without it.
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import time

from xifo_kit import (DEFAULT_KIT, LOADER, MENU_PORT, client_version,
                      lan_address, load_kit, sign_in_line)

SERVERS = ['xi_connect', 'xi_world', 'xi_search', 'xi_profile', 'xi_map']
NO_WINDOW = 0x08000000
READY_SECONDS = 600
HERE = os.path.dirname(os.path.abspath(__file__))



def answers(port):
    with socket.socket() as s:
        s.settimeout(0.3)
        return s.connect_ex(('127.0.0.1', port)) == 0


def start_mariadb(mdb, port):
    """MariaDB as the launcher starts it, when nothing answers yet."""
    if answers(port):
        return
    print('Starting MariaDB...')
    subprocess.Popen([os.path.join(mdb, 'bin', 'mariadbd.exe'),
                      '--datadir=' + os.path.join(mdb, 'data'),
                      f'--port={port}', '--bind-address=127.0.0.1',
                      '--innodb-flush-log-at-trx-commit=2'],
                     cwd=mdb, creationflags=NO_WINDOW,
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(60):
        if answers(port):
            return
        time.sleep(0.5)
    sys.exit('MariaDB did not open its port')


def sql(cfg, mdb, port, query):
    """One query through MariaDB's client; its output, tab separated."""
    env = dict(os.environ, MYSQL_PWD=cfg['db_pass'])
    out = subprocess.run([os.path.join(mdb, 'bin', 'mariadb.exe'),
                          '-h127.0.0.1', f'-P{port}', '-u' + cfg['db_user'],
                          '-N', '-B', cfg['db_name'], '-e', query],
                         env=env, capture_output=True, text=True,
                         check=True)
    return out.stdout.strip()


def zone_address(cfg, mdb, port):
    rows = sql(cfg, mdb, port,
               'SELECT DISTINCT zoneip FROM zone_settings').split()
    return rows[0] if len(rows) == 1 else None


def set_zone_address(cfg, mdb, port, address):
    if not all(p.isdigit() for p in address.split('.')) or \
            address.count('.') != 3:
        sys.exit(f'not an address: {address}')
    sql(cfg, mdb, port, f"UPDATE zone_settings SET zoneip = '{address}'")



def running(name):
    out = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {name}.exe'],
                         capture_output=True, text=True, check=False).stdout
    return f'{name}.exe' in out


def clear_half_certificate(server_dir):
    """A login.key without its login.cert (or the reverse) stops the login
    server; the pair is made again when neither is there."""
    key = os.path.join(server_dir, 'login.key')
    cert = os.path.join(server_dir, 'login.cert')
    if os.path.exists(key) != os.path.exists(cert):
        os.remove(key if os.path.exists(key) else cert)


def map_ready(logs):
    try:
        with open(os.path.join(logs, 'xi_map.log'), 'rb') as f:
            return b'ready to work' in f.read()
    except OSError:
        return False


def start_servers(cfg, logs):
    procs, files = [], []
    for name in SERVERS:
        print(f'Starting {name}...')
        log = open(os.path.join(logs, name + '.log'), 'wb')
        files.append(log)
        # stdin stays open: the servers read commands from it and quit at
        # its end
        procs.append((name, subprocess.Popen(
            [os.path.join(cfg['server_dir'], name + '.exe')],
            cwd=cfg['server_dir'], stdin=subprocess.PIPE, stdout=log,
            stderr=subprocess.STDOUT, creationflags=NO_WINDOW)))
        time.sleep(3)
    return procs, files


def wait_ready(procs, logs):
    print('Loading the world (a minute or two)...')
    end = time.time() + READY_SECONDS
    while time.time() < end:
        for name, p in procs:
            if p.poll() is not None:
                return f'{name} stopped ({p.returncode}); see its log in {logs}'
        if map_ready(logs):
            return None
        time.sleep(1)
    return 'the map server did not get ready in 10 minutes'


def kit_run(kit, args, log):
    """A script under the kit's Python. It gets no input: while --cli
    waits on a piped input, a new process that shares the pipe hangs as it
    starts."""
    return subprocess.Popen([os.path.join(kit, 'XI Forever Offline.exe'),
                             '--run'] + args, cwd=kit,
                            stdin=subprocess.DEVNULL, stdout=log,
                            stderr=subprocess.STDOUT, creationflags=NO_WINDOW)


def start_ah(kit, cfg, logs):
    try:
        with open(os.path.join(kit, 'rates.json'), encoding='utf-8') as f:
            rates = json.load(f)
    except (OSError, ValueError):
        rates = {}
    if not rates.get('ah_sim', cfg.get('ah_sim', False)):
        return None
    log = open(os.path.join(logs, 'ah_sim.log'), 'wb')
    print('Starting the auction house simulator...')
    return kit_run(kit, ['ah_sim.py', 'run'], log)


def start_menu(kit, address, logs):
    """The 3DS's Squad and Hardcore service, under the kit's Python."""
    with socket.socket() as s:
        try:
            s.bind((address, MENU_PORT))
        except OSError:
            print(f'Port {MENU_PORT} is taken: no Squad or Hardcore pages '
                  'on the 3DS this time.')
            return None
    log = open(os.path.join(logs, 'forever_offline_menu.log'), 'wb')
    print('Starting the 3DS menus...')
    # A kit with its own copy (its 3DS page) runs that one, which follows
    # the kit's own code. Older kits run this repository's.
    service = os.path.join(kit, 'launcher_3ds_service.py')
    if not os.path.isfile(service):
        service = os.path.join(HERE, 'forever_offline_menu.py')
    return kit_run(kit, [service, '--kit', kit, '--address', address,
                         '--port', str(MENU_PORT)], log)


def stop(procs, *helpers):
    for helper in helpers:
        # the kit's exe runs the script in a second process of its own
        if helper and helper.poll() is None:
            subprocess.run(['taskkill', '/F', '/T', '/PID', str(helper.pid)],
                           capture_output=True, check=False)
    for _, p in reversed(procs):
        if p.poll() is None:
            p.terminate()
    for _, p in procs:
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            p.kill()



class Window:
    """The server started and stopped from a window, and the QR code."""

    def __init__(self, kit, data_set=''):
        # pylint: disable=import-outside-toplevel
        import queue
        import tkinter as tk
        self.tk, self.kit, self.data_set = tk, kit, data_set
        self.cfg, self.mdb, self.port = load_kit(kit)
        self.events = queue.Queue()
        self.procs, self.files, self.ah, self.before = [], [], None, None
        self.menu = self.image = self.shown_at = None
        self.root = tk.Tk()
        self.root.title('XI: Forever Offline server')
        self.root.protocol('WM_DELETE_WINDOW', self.close)
        self.user = self.field('Name', self.cfg.get('game_user', ''), 0)
        self.password = self.field('Password', self.cfg.get('game_pass', ''),
                                   1, secret=True)
        self.address = self.field('LAN address', lan_address(), 2)
        row = tk.Frame(self.root)
        row.grid(row=3, column=0, columnspan=2, pady=6)
        self.start_button = tk.Button(row, text='Start', width=10,
                                      command=self.start)
        self.start_button.pack(side='left', padx=4)
        self.stop_button = tk.Button(row, text='Stop', width=10,
                                     state='disabled', command=self.stop)
        self.stop_button.pack(side='left', padx=4)
        self.hide_button = tk.Button(row, text='Hide code', width=10,
                                     state='disabled', command=self.hide)
        self.hide_button.pack(side='left', padx=4)
        tk.Button(row, text='New account', width=12,
                  command=self.new_account).pack(side='left', padx=4)
        self.status = tk.Label(self.root, text='Stopped.', anchor='w',
                               justify='left', wraplength=360)
        self.status.grid(row=4, column=0, columnspan=2, sticky='we', padx=8)
        self.code = tk.Label(self.root)
        self.code.grid(row=5, column=0, columnspan=2, pady=8)
        self.root.after(200, self.poll)

    def field(self, label, value, row, secret=False):
        self.tk.Label(self.root, text=label).grid(row=row, column=0,
                                                  sticky='e', padx=8, pady=2)
        entry = self.tk.Entry(self.root, width=32, show='*' if secret else '')
        entry.insert(0, value)
        entry.grid(row=row, column=1, sticky='w', padx=8, pady=2)
        return entry

    def say(self, text):
        self.events.put(('say', text))

    def start(self):
        # pylint: disable=import-outside-toplevel
        import threading
        self.start_button['state'] = 'disabled'
        threading.Thread(target=self.run, args=(self.address.get().strip(),),
                         daemon=True).start()

    def run(self, address):
        """The CLI's start, step by step, off the window's thread."""
        try:
            if any(running(n) for n in SERVERS):
                raise SystemExit('A server is already running: close the '
                                 "launcher's game or stop it first.")
            self.say('Starting MariaDB...')
            start_mariadb(self.mdb, self.port)
            self.before = zone_address(self.cfg, self.mdb, self.port)
            set_zone_address(self.cfg, self.mdb, self.port, address)
            clear_half_certificate(self.cfg['server_dir'])
            logs = os.path.join(self.kit, 'logs')
            os.makedirs(logs, exist_ok=True)
            self.say('Starting the servers...')
            self.procs, self.files = start_servers(self.cfg, logs)
            self.events.put(('started', None))
            self.say('Loading the world (a minute or two)...')
            problem = wait_ready(self.procs, logs)
            if problem:
                raise SystemExit(problem)
            self.ah = start_ah(self.kit, self.cfg, logs)
            self.menu = start_menu(self.kit, address, logs)
            self.events.put(('ready', address))
        except SystemExit as e:
            self.events.put(('failed', str(e)))

    def poll(self):
        while not self.events.empty():
            kind, value = self.events.get()
            if kind == 'say':
                self.status['text'] = value
            elif kind == 'started':
                self.stop_button['state'] = 'normal'
            elif kind == 'ready':
                self.ready(value)
            elif kind == 'failed':
                self.status['text'] = 'Stopped: ' + value
                self.stop()
        self.root.after(200, self.poll)

    def new_account(self):
        """An account for a friend's 3DS: the Name and Password above.
        The code then signs in to it."""
        sys.path.insert(0, self.kit)
        try:
            # pylint: disable=import-outside-toplevel
            import launcher_setup as setup
        finally:
            sys.path.remove(self.kit)
        user, password = self.user.get().strip(), self.password.get()
        problem = (None if setup.valid_login(user) else
                   'The name must be 3-16 letters and numbers.')
        problem = problem or setup.password_problem(password)
        if problem:
            self.status['text'] = problem
            return
        try:
            start_mariadb(self.mdb, self.port)
            said = setup.create_account(self.mdb, self.port,
                                        self.cfg['db_pass'], user, password)
        except (SystemExit, RuntimeError) as e:
            said = f'No account made: {e}'
        self.status['text'] = said
        if self.shown_at:
            self.ready(self.shown_at)
            self.status['text'] = said + ' The code signs in to it.'

    def ready(self, address):
        self.shown_at = address
        line = sign_in_line(address, self.user.get().strip(),
                            self.password.get(), self.data_set,
                            client_version(self.cfg))
        self.status['text'] = (f'The world is ready on {address}. On the '
                               '3DS, choose Scan QR code and point the '
                               'camera at this code.')
        try:
            # pylint: disable=import-outside-toplevel
            import qrcode
            from PIL import ImageTk
        except ImportError:
            self.code['text'] = ('No qrcode package (pip install qrcode). '
                                 'Profile: ' + line.rsplit('|', 1)[0])
            return
        picture = qrcode.make(line, box_size=8, border=2).get_image()
        self.image = ImageTk.PhotoImage(picture)
        self.code['image'] = self.image
        self.hide_button['state'] = 'normal'

    def hide(self):
        shown = self.code['image'] != ''
        self.code['image'] = '' if shown else self.image
        self.hide_button['text'] = 'Show code' if shown else 'Hide code'

    def stop(self):
        stop(self.procs, self.ah, self.menu)
        for f in self.files:
            f.close()
        if self.before:
            set_zone_address(self.cfg, self.mdb, self.port, self.before)
        self.procs, self.files, self.ah, self.before = [], [], None, None
        self.menu = self.shown_at = None
        self.code['image'] = ''
        self.image = None
        self.hide_button['state'] = 'disabled'
        self.stop_button['state'] = 'disabled'
        self.start_button['state'] = 'normal'
        if not self.status['text'].startswith('Stopped'):
            self.status['text'] = ('Stopped. MariaDB is still running, as '
                                   'the launcher leaves it.')

    def close(self):
        if self.procs:
            self.stop()
        self.root.destroy()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('--kit', default=DEFAULT_KIT,
                    help='the XI: Forever Offline folder')
    ap.add_argument('--lan', nargs='?', const='', metavar='ADDRESS',
                    help='zones on this LAN address while running')
    ap.add_argument('--no-ah', action='store_true',
                    help='without the auction house simulator')
    ap.add_argument('--set', default='', metavar='NAME',
                    help="the 3DS's data set for this server, in the "
                    'sign-in code')
    ap.add_argument('--cli', action='store_true',
                    help='in this console, without the window')
    a = ap.parse_args()
    if not a.cli:
        Window(a.kit, a.set).root.mainloop()
        return 0

    cfg, mdb, port = load_kit(a.kit)
    logs = os.path.join(a.kit, 'logs')
    os.makedirs(logs, exist_ok=True)
    if any(running(n) for n in SERVERS):
        sys.exit('A server is already running: close the launcher\'s game '
                 'or stop it first.')
    start_mariadb(mdb, port)

    before = zone_address(cfg, mdb, port)
    if a.lan is not None:
        address = a.lan or lan_address()
        set_zone_address(cfg, mdb, port, address)
        print(f'Zones answer on {address} (were {before}).')
    else:
        address = before
        print(f'Zones answer on {before}.')
        if before == '127.0.0.1':
            print('  Only this PC can enter the zones; a 3DS needs --lan.')

    clear_half_certificate(cfg['server_dir'])
    procs, files = start_servers(cfg, logs)
    ah = menu = None
    try:
        problem = wait_ready(procs, logs)
        if problem:
            print('Stopped: ' + problem)
            return 1
        if not a.no_ah:
            ah = start_ah(a.kit, cfg, logs)
        menu = start_menu(a.kit, address if a.lan is not None else
                          '127.0.0.1', logs)
        where = address or 'this PC'
        print(f'\nThe world is ready. Sign in to {where} '
              f'(client {client_version(cfg)}, loader {LOADER}).')
        print('Press Enter here to stop the server.')
        input()
        return 0
    except (KeyboardInterrupt, EOFError):
        # EOF: the input closed, as when another program runs this one
        # and ends it by closing the pipe. It stops as Enter does.
        return 0
    finally:
        print('Stopping the servers...')
        stop(procs, ah, menu)
        for f in files:
            f.close()
        if a.lan is not None and before:
            set_zone_address(cfg, mdb, port, before)
            print(f'Zones answer on {before} again.')
        print('Stopped. MariaDB is still running, as the launcher leaves it.')


if __name__ == '__main__':
    sys.exit(main())

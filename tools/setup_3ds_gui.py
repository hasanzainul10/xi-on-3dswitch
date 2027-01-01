"""A window for tools/setup_3ds.py.

platforms/3ds/setup-3ds.bat opens it. It goes through the steps of the
launcher's account setup (launcher/ui/wizard.js): where it plays, the
game's files, the server's own files, then the card and the options,
and a summary to check before building. setup_3ds.py does the work.
Its steps go to the bar and its lines to the log.

  py -3.12 tools/setup_3ds_gui.py
"""

import json
import os
import queue
import re
import subprocess
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
# pylint: disable=wrong-import-position
import setup_3ds as s3  # noqa: E402
import setup_switch as ss  # noqa: E402
import xifo_kit  # noqa: E402
# pylint: enable=wrong-import-position

TITLE = 'XI on Anything: 3DS setup'
STEP = re.compile(r'^\[(\d+)/(\d+)\] (.*)')
BAR = re.compile(r'^\s*\[[#.]+\]\s+(\d+)%\s*(.*)')
COPY = re.compile(r'^\s*(\d+)/(\d+) files copied')
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
GRAY = 'gray'
ZONE_CHOICES = [
    ('missing', 'Every zone without a pack (about an hour the first time)'),
    ('towns', 'Towns only (a few minutes)'),
    ('none', 'None (use the packs already made)'),
    ('custom', 'These zones:'),
]
SERVER_HINT = 'its address, as your launcher uses it'
PAGES = [('game', 'Game files'), ('server', 'Server'),
         ('overlays', 'Overlays'), ('card', 'Card and options'),
         ('summary', 'Summary')]
# The servers the launcher knows (launcher/ui/main.js PRESETS), and ours,
# with setup_3ds.py's defaults for each.
ABOUT = {
    'lsb': ('A private server',
            'A LandSandBoat server: give its address, and its own DAT '
            'folder if it has one. Retail needs PlayOnline, which the 3DS '
            'cannot sign in to.'),
    'cexi': ('CatsEyeXI', "Its own DATs come from its launcher's server "
             '(about 500 MB), or from its install.'),
    'xifo': ('XI: Forever Offline', 'The server on this PC. The 3DS '
             "data comes from the kit's own game, which the kit changes."),
    'horizon': ('HorizonXI', 'Its DATs are in its own install '
                '(polplugins/DATs).'),
}
PRESETS = {k: dict(s3.PROVIDERS[k], name=ABOUT[k][0], about=ABOUT[k][1])
           for k in s3.PROVIDERS}


def kit_settings(kit):
    """(game, client version) from an XI: Forever Offline kit, or None.
    Only these two are read from its settings."""
    try:
        cfg, _, _ = xifo_kit.load_kit(kit)
    except (OSError, ValueError):
        return None
    return cfg.get('ffxi_client_dir') or '', xifo_kit.client_version(cfg)


def same_folder(a, b):
    return bool(a and b) and (os.path.normcase(os.path.normpath(a)) ==
                              os.path.normcase(os.path.normpath(b)))


def site(server):
    """The server's domain: play.name.com and server.name.com are one."""
    host = (server or '').split(':')[0].lower()
    return '.'.join(host.split('.')[-2:])


def server_of(folder, hints, kit_game):
    """(provider, address, what says so) for a game folder. hints are
    ss.server_hints()'s. The source is '' when nothing names a server."""
    if same_folder(folder, kit_game):
        return 'xifo', '', 'the game its kit plays'
    if not hints:
        return 'lsb', '', ''
    server, path = hints[0]
    source = f"from this install's {path.name}"
    for key, p in PRESETS.items():
        if p['server'] and site(p['server']) == site(server):
            return key, server, source
    return 'lsb', server, source


class App:  # pylint: disable=too-many-instance-attributes
    """The setup window."""

    def __init__(self, root):
        self.root = root
        self.q = queue.Queue()
        self.saved = s3.load_saved()
        self.busy = False
        # True while the server is the one the game folder says, so that
        # another folder may change it. One the player chose stays.
        self.follows = 'provider' not in self.saved
        self.filling = False
        self.seen = None
        self.pack_boxes = []
        root.title(TITLE)
        root.minsize(760, 640)

        frm = ttk.Frame(root, padding=12)
        frm.pack(fill='both', expand=True)
        frm.columnconfigure(1, weight=1)
        frm.rowconfigure(0, weight=3)

        nav = ttk.Frame(frm)
        nav.grid(row=0, column=0, rowspan=2, sticky='ns', padx=(0, 12))
        self.page = tk.StringVar(value=PAGES[0][0])
        for n, (key, title) in enumerate(PAGES):
            ttk.Radiobutton(nav, text=f'{n + 1}  {title}', value=key,
                            variable=self.page, style='Toolbutton',
                            command=self.show).pack(fill='x', pady=1)

        body = ttk.Frame(frm)
        body.grid(row=0, column=1, sticky='nsew')
        body.columnconfigure(0, weight=1)
        body.rowconfigure(0, weight=1)
        self.pages = {}
        for key, _ in PAGES:
            page = ttk.Frame(body)
            page.grid(row=0, column=0, sticky='nsew')
            page.columnconfigure(1, weight=1)
            self.pages[key] = page
        self.game_page(self.pages['game'])
        self.server_page(self.pages['server'])
        self.overlays_page(self.pages['overlays'])
        self.card_page(self.pages['card'])
        self.summary_page(self.pages['summary'])

        moves = ttk.Frame(frm)
        moves.grid(row=1, column=1, sticky='e', pady=(8, 0))
        self.back = ttk.Button(moves, text='Back',
                               command=lambda: self.move(-1))
        self.back.pack(side='left', padx=4)
        self.go = ttk.Button(moves, text='Next', command=self.next)
        self.go.pack(side='left', padx=4)

        self.step = ttk.Label(frm, text='')
        self.step.grid(row=2, column=0, columnspan=2, sticky='w',
                       pady=(8, 0))
        self.bar = ttk.Progressbar(frm, maximum=100)
        self.bar.grid(row=3, column=0, columnspan=2, sticky='ew', pady=4)
        logf = ttk.Frame(frm)
        logf.grid(row=4, column=0, columnspan=2, sticky='nsew')
        frm.rowconfigure(4, weight=1)
        self.log = tk.Text(logf, height=8, wrap='word', state='disabled',
                           font=('Consolas', 9) if os.name == 'nt' else None)
        sb = ttk.Scrollbar(logf, command=self.log.yview)
        self.log.configure(yscrollcommand=sb.set)
        self.log.pack(side='left', fill='both', expand=True)
        sb.pack(side='right', fill='y')

        self.root.after(100, self.pump)
        self.find_cards()
        self.check_pc()
        self.provider_shown()
        if self.game.get():
            self.game_changed(self.game.get())
        self.show()

    # ---- the pages ------------------------------------------------------

    @staticmethod
    def heading(page, text, row=0):
        ttk.Label(page, text=text, font=('', 11, 'bold')).grid(
            row=row, column=0, columnspan=3, sticky='w', pady=(0, 8))

    @staticmethod
    def hint(page, text, row, column=1, span=2):
        label = ttk.Label(page, text=text, foreground=GRAY, wraplength=480,
                          justify='left')
        label.grid(row=row, column=column, columnspan=span, sticky='w',
                   padx=10)
        return label

    def server_page(self, page):
        pad = {'padx': 10, 'pady': 4}
        self.heading(page, 'Where it plays')
        self.provider = tk.StringVar(value=self.saved.get('provider', 'lsb'))
        row = 1
        for key, p in PRESETS.items():
            ttk.Radiobutton(page, text=p['name'], value=key,
                            variable=self.provider,
                            command=self.provider_picked).grid(
                                row=row, column=0, columnspan=3,
                                sticky='w', padx=10)
            self.hint(page, p['about'], row + 1, column=0, span=3).grid(
                padx=(32, 10), pady=(0, 4))
            row += 2

        ttk.Label(page, text='Server').grid(row=row, column=0, sticky='w',
                                            **pad)
        self.server = tk.StringVar(value=self.saved.get('server', ''))
        ttk.Entry(page, textvariable=self.server).grid(
            row=row, column=1, columnspan=2, sticky='ew', **pad)
        row += 1
        self.server_info = self.hint(page, SERVER_HINT, row)
        self.server.trace_add('write', self.server_written)
        row += 1
        vers = ttk.Frame(page)
        vers.grid(row=row, column=1, columnspan=2, sticky='w', **pad)
        ttk.Label(vers, text='Client version').pack(side='left')
        self.version = tk.StringVar(value=self.saved.get('version') or
                                    '30251227_0')
        ttk.Entry(vers, textvariable=self.version, width=14).pack(
            side='left', padx=(4, 16))
        ttk.Label(vers, text='Loader version').pack(side='left')
        self.loader = tk.StringVar(value=self.saved.get('loader') or '2.0.0')
        ttk.Entry(vers, textvariable=self.loader, width=8).pack(
            side='left', padx=4)
        row += 1
        ttk.Label(page, text='Data set').grid(row=row, column=0, sticky='w',
                                              **pad)
        self.data_set = tk.StringVar(value=self.saved.get('set', ''))
        ttk.Entry(page, textvariable=self.data_set, width=16).grid(
            row=row, column=1, sticky='w', **pad)
        row += 1
        self.hint(page, 'empty for the main set; a name keeps another '
                  "game build's files beside it, for this server only",
                  row)
        row += 1

        self.kit_row = ttk.Frame(page)
        self.kit_row.grid(row=row, column=0, columnspan=3, sticky='ew',
                          pady=(8, 0))
        self.kit_row.columnconfigure(1, weight=1)
        ttk.Label(self.kit_row, text='Kit folder').grid(row=0, column=0,
                                                        sticky='w', **pad)
        self.kit = tk.StringVar(value=self.saved.get('kit') or
                                xifo_kit.DEFAULT_KIT)
        ttk.Entry(self.kit_row, textvariable=self.kit).grid(
            row=0, column=1, sticky='ew', **pad)
        ttk.Button(self.kit_row, text='Browse...',
                   command=self.pick_kit).grid(row=0, column=2, **pad)
        self.kit_info = self.hint(self.kit_row, "XI: Forever Offline's "
                                  'folder: its game, server address and '
                                  'version come from it', 1)

    def game_page(self, page):
        pad = {'padx': 10, 'pady': 4}
        self.heading(page, "The game's files")
        ttk.Label(page, text='Game folder').grid(row=1, column=0,
                                                 sticky='w', **pad)
        self.game = tk.StringVar(value=self.saved.get('game') or
                                 ss.registry_game() or '')
        ttk.Entry(page, textvariable=self.game).grid(
            row=1, column=1, sticky='ew', **pad)
        ttk.Button(page, text='Browse...', command=self.pick_game).grid(
            row=1, column=2, **pad)
        self.game_info = self.hint(page, 'the FINAL FANTASY XI folder, with '
                                   'FFXiMain.dll and ROM in it', 2)
        self.game.trace_add('write', lambda *_: self.root.after(
            400, self.game_changed, self.game.get()))
        self.other_game = ''
        self.follow_info = self.hint(page, '', 3)
        self.hint(page, "The 3DS draws with this game's models, maps and "
                  "menus. A server's own files go over it on the Overlays "
                  'page.', 4)

        ttk.Label(page, text='This PC').grid(row=5, column=0, sticky='nw',
                                             pady=(12, 4), padx=10)
        self.pc = ttk.Label(page, text='checking...', wraplength=420,
                            justify='left')
        self.pc.grid(row=5, column=1, sticky='w', pady=(12, 4), padx=10)
        self.fix = ttk.Button(page, text='Install', command=self.install)
        self.fix.grid(row=5, column=2, sticky='e', pady=(12, 4), padx=10)
        self.fix.grid_remove()

    def overlays_page(self, page):
        pad = {'padx': 10, 'pady': 4}
        self.heading(page, "The server's own files (DAT overlays)")
        self.hint(page, 'Some servers change the game\'s files. Theirs go '
                  "over the game's, and the first folder in the list "
                  'wins. Up to 8 folders of them.', 1, column=0, span=3)
        self.srv = ttk.Frame(page)
        self.srv.grid(row=2, column=0, columnspan=3, sticky='ew',
                      pady=(8, 4))
        self.srv.columnconfigure(1, weight=1)
        self.srv_note = ttk.Label(self.srv, text='', wraplength=520,
                                  justify='left')
        self.srv_note.grid(row=0, column=0, columnspan=3, sticky='w', **pad)
        self.get_list = ttk.Button(self.srv, text='', command=self.list_packs)
        self.get_list.grid(row=1, column=0, sticky='w', **pad)
        self.packs = ttk.Frame(self.srv)
        self.packs.grid(row=2, column=0, columnspan=3, sticky='w', padx=10)
        self.download = ttk.Button(self.srv, text='Download',
                                   command=self.get_packs)
        self.download.grid(row=3, column=0, sticky='w', **pad)
        self.install_row = ttk.Frame(self.srv)
        self.install_row.grid(row=4, column=0, columnspan=3, sticky='ew',
                              pady=(8, 0))
        self.install_row.columnconfigure(1, weight=1)
        self.install_head = ttk.Label(self.install_row, text='')
        self.install_head.grid(row=0, column=0, columnspan=3, sticky='w',
                               **pad)
        ttk.Label(self.install_row, text='Its folder').grid(
            row=1, column=0, sticky='w', **pad)
        self.installed_at = tk.StringVar()
        ttk.Entry(self.install_row, textvariable=self.installed_at).grid(
            row=1, column=1, sticky='ew', **pad)
        ttk.Button(self.install_row, text='Browse...',
                   command=self.pick_install).grid(row=1, column=2, **pad)
        self.use_install = ttk.Button(self.install_row,
                                      text='Use its files',
                                      command=self.from_install)
        self.use_install.grid(row=2, column=1, sticky='w', **pad)
        self.hint(self.install_row, 'Its files are used where they are; '
                  'nothing is copied or downloaded.', 3)

        folders = ttk.Label(page, text='Folders')
        folders.grid(row=3, column=0, sticky='nw', **pad)
        self.dats = tk.Listbox(page, height=6, activestyle='none')
        self.dats.grid(row=3, column=1, sticky='nsew', **pad)
        for d in self.saved.get('dats', []):
            self.dats.insert('end', d)
        side = ttk.Frame(page)
        side.grid(row=3, column=2, sticky='n', **pad)
        ttk.Button(side, text='Add a folder...',
                   command=self.add_dats).pack(fill='x')
        ttk.Button(side, text='Move up', command=self.dats_up).pack(
            fill='x', pady=4)
        ttk.Button(side, text='Remove', command=self.dats_remove).pack(
            fill='x')
        self.dats_parts = [folders, self.dats, side, self.hint(
            page, "Empty: the game's own files, which is fine for most "
            'servers.', 4)]

    def card_page(self, page):
        pad = {'padx': 10, 'pady': 4}
        self.heading(page, 'The SD card and what goes on it')
        ttk.Label(page, text='SD card').grid(row=1, column=0, sticky='w',
                                             **pad)
        self.card = tk.StringVar(value=self.saved.get('sd', ''))
        self.cards = ttk.Combobox(page, textvariable=self.card)
        self.cards.grid(row=1, column=1, sticky='ew', **pad)
        ttk.Button(page, text='Browse...', command=self.pick_card).grid(
            row=1, column=2, **pad)
        self.hint(page, 'its top folder (e.g. E:\\); a card with '
                  '"Nintendo 3DS" or "luma" on it is found by itself', 2)

        ttk.Label(page, text='Zone packs').grid(row=3, column=0,
                                                sticky='nw', **pad)
        zones = ttk.Frame(page)
        zones.grid(row=3, column=1, columnspan=2, sticky='w', **pad)
        saved_zones = self.saved.get('zones', 'missing')
        known = [c[0] for c in ZONE_CHOICES[:-1]]
        self.zone_kind = tk.StringVar(
            value=saved_zones if saved_zones in known else 'custom')
        self.zone_list = tk.StringVar(
            value='' if saved_zones in known else saved_zones)
        for value, text in ZONE_CHOICES:
            line = ttk.Frame(zones)
            line.pack(anchor='w')
            ttk.Radiobutton(line, text=text, value=value,
                            variable=self.zone_kind).pack(side='left')
            if value == 'custom':
                ttk.Entry(line, textvariable=self.zone_list, width=24).pack(
                    side='left', padx=4)
                ttk.Label(line, text='e.g. 230-246,118',
                          foreground=GRAY).pack(side='left')
        line = ttk.Frame(page)
        line.grid(row=4, column=1, columnspan=2, sticky='w', padx=10)
        self.windows = tk.IntVar(value=self.saved.get('dump_windows') or
                                 s3.dump_windows_default())
        ttk.Label(line, text='Copies of the game at once:').pack(side='left')
        ttk.Spinbox(line, from_=1, to=s3.DUMP_WINDOWS_MOST, width=3,
                    textvariable=self.windows).pack(side='left', padx=4)
        ttk.Label(line, text=f'(about {s3.DUMP_WINDOW_GB} GB of memory '
                  'each)', foreground=GRAY).pack(side='left')
        self.hidden = tk.BooleanVar(value=self.saved.get('dump_hidden', True))
        self.cia = tk.BooleanVar(value=True)
        self.offline = tk.BooleanVar(value=self.saved.get('offline', False))
        self.offline_fo = tk.BooleanVar(
            value=self.saved.get('offline_fo', False))
        self.redo = tk.BooleanVar(value=False)
        self.guides = tk.BooleanVar(value=True)
        self.macros = tk.BooleanVar(value=False)
        self.wayfinder = tk.BooleanVar(value=True)
        self.effects = tk.BooleanVar(value=True)
        ticks = [
            (self.hidden, 'Hide their windows (they work in the '
             'background)'),
            (self.cia, 'Also make a .cia to install with FBI (a home menu '
             'icon and more memory)'),
            (self.offline, 'Offline play with no server (New 3DS, needs '
             'the .cia; GPL-3, about 270 MB download)'),
            (self.offline_fo, 'Offline play with XI: Forever Offline (its '
             'own title; GPL-3, about 330 MB download)'),
            (self.redo, "Make all the game's data again"),
            (self.guides, 'Quest and mission guides with walkthroughs '
             '(from ffxi-chronicle, text from BG-wiki)'),
            (self.macros, 'Fetch the macro library from slashmacros.com'),
            (self.wayfinder, "The Wayfinder's routes, walking paths and "
             "Find (LandSandBoat's files, about 370 MB once)"),
            (self.effects, 'Combat effects of spells, weapon skills and '
             'abilities (about two hours the first time)'),
        ]
        for n, (var, text) in enumerate(ticks):
            ttk.Checkbutton(page, text=text, variable=var).grid(
                row=5 + n, column=1, columnspan=2, sticky='w', padx=10,
                pady=(8 if n == 1 else 0, 0))

    def summary_page(self, page):
        self.heading(page, 'Check, then build')
        self.rows = ttk.Frame(page)
        self.rows.grid(row=1, column=0, columnspan=3, sticky='ew')
        self.rows.columnconfigure(1, weight=1)
        self.hint(page, 'The first build takes a while. After a game '
                  'update, open this again and build: it does only what '
                  'changed.', 2, column=0, span=3).grid(pady=(12, 0))

    def summary(self):
        for w in self.rows.winfo_children():
            w.destroy()
        p = self.provider.get()
        server = self.server.get().strip() or '(none)'
        if self.data_set.get().strip():
            server += f', set {self.data_set.get().strip()}'
        offline = [n for n, on in (('LSB', self.offline.get()),
                                   ('Forever Offline', self.offline_fo.get()))
                   if on]
        rows = [
            ('game', 'Game', self.game.get().strip() or '(none)'),
            ('server', 'Plays on', PRESETS[p]['name']),
            ('server', 'Server', f'{server} (client '
             f'{self.version.get().strip()})'),
            ('overlays', 'DAT overlays',
             '\n'.join(self.dats.get(0, 'end')) or 'None'),
            ('card', 'SD card', self.card.get().strip() or '(none)'),
            ('card', 'Zone packs', self.zones()),
            ('card', 'Combat effects', 'Yes' if self.effects.get() else 'No'),
            ('card', 'Offline play', ', '.join(offline) or 'No'),
        ]
        for n, (key, name, value) in enumerate(rows):
            ttk.Label(self.rows, text=name, foreground=GRAY).grid(
                row=n, column=0, sticky='nw', padx=10, pady=3)
            ttk.Label(self.rows, text=value, wraplength=420,
                      justify='left').grid(row=n, column=1, sticky='w',
                                           padx=10, pady=3)
            ttk.Button(self.rows, text='Change', style='Toolbutton',
                       command=lambda k=key: self.goto(k)).grid(
                           row=n, column=2, sticky='ne', padx=10)

    # ---- moving between the pages ---------------------------------------

    def keys(self):
        return [k for k, _ in PAGES]

    def goto(self, key):
        self.page.set(key)
        self.show()

    def move(self, by):
        keys = self.keys()
        n = keys.index(self.page.get()) + by
        self.goto(keys[max(0, min(n, len(keys) - 1))])

    def next(self):
        if self.page.get() == 'summary':
            self.start()
        else:
            self.move(1)

    def show(self):
        key = self.page.get()
        for k, page in self.pages.items():
            if k == key:
                page.tkraise()
        if key == 'summary':
            self.summary()
        last = key == 'summary'
        self.back.configure(state='disabled' if key == PAGES[0][0]
                            else 'normal')
        if not self.busy:
            self.go.configure(text='Build and install' if last else 'Next')

    # ---- work in threads, the window updated from pump() ----------------

    def background(self, fn, *args):
        threading.Thread(target=fn, args=args, daemon=True).start()

    def post(self, fn, *args):
        self.q.put((fn, args))

    def pump(self):
        try:
            while True:
                fn, args = self.q.get_nowait()
                fn(*args)
        except queue.Empty:
            pass
        self.root.after(100, self.pump)

    def write(self, line):
        self.log.configure(state='normal')
        self.log.insert('end', line if line.endswith('\n') else line + '\n')
        self.log.see('end')
        self.log.configure(state='disabled')

    def stream(self, cmd, each=None):
        """cmd's output, a line at a time, to each (in the window's
        thread) or the log; raises when it fails."""
        p = subprocess.Popen([str(c) for c in cmd], cwd=s3.ROOT,
                             stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT,
                             stdin=subprocess.DEVNULL, text=True,
                             errors='replace', creationflags=NO_WINDOW)
        for line in p.stdout:
            self.post(each or self.line, line.rstrip('\n'))
        if p.wait():
            raise RuntimeError(f'stopped with code {p.returncode}')

    # ---- where it plays -------------------------------------------------

    def server_written(self, *_):
        """Any change of the address makes the line under it untrue."""
        self.server_info.configure(text=SERVER_HINT, foreground=GRAY)
        if not self.filling:
            self.follows = False

    def fill_server(self, server):
        """Sets the address without it counting as the player's."""
        self.filling = True
        self.server.set(server)
        self.filling = False

    def provider_picked(self):
        """The player chose the server."""
        self.follows = False
        self.other_server()
        if self.seen and self.seen[0] == self.game.get():
            self.identified(*self.seen)

    def other_server(self, given=''):
        """The preset's server, versions and set in the fields. given is
        the address to use over the preset's."""
        key = self.provider.get()
        p = PRESETS[key]
        server, version = p['server'], p['version']
        if key == 'xifo':
            found = kit_settings(self.kit.get().strip())
            if found:
                version = found[1]
            try:
                server = xifo_kit.lan_address()
            except OSError:
                server = '127.0.0.1'
        self.fill_server(given or server)
        self.version.set(version)
        self.loader.set(p['loader'])
        self.data_set.set(p['set'] if any(s3.MAIN.glob('*.pak')) else '')
        self.dats.delete(0, 'end')
        self.provider_shown()

    def provider_shown(self):
        """The parts of the pages that depend on the server."""
        key = self.provider.get()
        shown, hidden = [self.kit_row], self.dats_parts
        if key != 'xifo':
            shown, hidden = hidden, shown
        for w in shown:
            w.grid()
        for w in hidden:
            w.grid_remove()
        self.follow_kit()
        for w in self.packs.winfo_children():
            w.destroy()
        self.pack_boxes = []
        self.download.grid_remove()
        self.installed_at.set('')
        self.overlay_note()

    def follow_kit(self):
        """Forever Offline's game is the kit's. Another server gets back
        the game it had before."""
        found = kit_settings(self.kit.get().strip())
        kit_game = found[0] if found else ''
        here = self.game.get().strip()
        if self.provider.get() == 'xifo':
            if not same_folder(here, kit_game):
                self.other_game = self.other_game or here
                self.game.set(kit_game)
        elif self.other_game and (not here or
                                  same_folder(here, kit_game)):
            self.game.set(self.other_game)
            self.other_game = ''

    def overlay_parts(self):
        """The download and the install rows the server has."""
        key = self.provider.get()
        files = PRESETS[key]['files']
        name = PRESETS[key]['name']
        if files == 'cexi':
            self.get_list.configure(text=f"Download {name}'s files: get "
                                    'the list')
            self.get_list.grid()
        else:
            self.get_list.grid_remove()
            self.download.grid_remove()
            for w in self.packs.winfo_children():
                w.destroy()
            self.pack_boxes = []
        if files:
            self.install_head.configure(text={
                'cexi': 'Or, already have CatsEyeXI? Its launcher\'s '
                        'folder:',
                'horizon': 'Your HorizonXI install:',
            }[key])
            self.install_row.grid()
        else:
            self.install_row.grid_remove()

    def overlay_note(self):
        key = self.provider.get()
        text = {
            'lsb': 'A retail or private server needs none, unless it '
                   'gives you a DAT folder of its own: add that below.',
            'cexi': 'CatsEyeXI needs its DATs: download them, or use '
                    'the ones its launcher has. Only what the 3DS can '
                    'show is listed (no HD textures or maps).',
            'xifo': "Forever Offline's data comes from the kit's own "
                    'game alone. The kit has put the Era-DATs and its own '
                    'changes into it, so no overlay is used.',
            'horizon': "HorizonXI's DATs are in its install. Give its "
                       'folder.',
        }[key]
        self.srv_note.configure(text=text)
        self.overlay_parts()

    def pick_kit(self):
        d = filedialog.askdirectory(title="XI: Forever Offline's folder",
                                    initialdir=self.kit.get() or None,
                                    mustexist=True)
        if d:
            self.kit.set(os.path.normpath(d))
            self.provider_picked()

    # ---- this PC --------------------------------------------------------

    def check_pc(self):
        self.pc.configure(text='checking...', foreground='')
        self.fix.grid_remove()
        self.background(self._check_pc, self.zones())

    def _check_pc(self, zones):
        try:
            problems = s3.check_pc(zones)
        except Exception as e:  # pylint: disable=broad-except
            problems = [f'could not check: {e}']
        self.post(self.pc_checked, problems)

    def pc_checked(self, problems):
        if problems:
            self.pc.configure(text='missing: ' + '; '.join(problems),
                              foreground='#b45309')
            self.fix.grid()
        else:
            self.pc.configure(text=f'ready (devkitPro: {s3.devkitpro()})',
                              foreground='green')

    def install(self):
        if self.busy:
            return
        if not s3.devkitpro():
            messagebox.showinfo(
                TITLE, "devkitPro's installer opens next.\n\nKeep its folder "
                '(C:\\devkitPro) and tick "3DS Development" when it asks '
                'which parts to install.')
        self.busy = True
        self.fix.configure(state='disabled')
        self.background(self._install, self.zones())

    def _install(self, zones):
        try:
            self.stream([sys.executable, '-u', HERE / 'setup_3ds.py',
                         '--install', '--check', '--zones', zones])
        except Exception as e:  # pylint: disable=broad-except
            self.post(self.write, f'could not install: {e}')
        self.post(self.installed)

    def installed(self):
        self.busy = False
        self.fix.configure(state='normal')
        self.check_pc()

    # ---- the game -------------------------------------------------------

    def pick_game(self):
        d = filedialog.askdirectory(
            title='The FINAL FANTASY XI folder (with FFXiMain.dll and ROM)',
            initialdir=self.game.get() or None, mustexist=True)
        if d:
            self.game.set(os.path.normpath(d))

    def game_changed(self, folder):
        if folder == self.game.get():
            self.overlay_note()
            self.background(self._identify, folder)

    def _identify(self, folder):
        if not folder:
            self.post(self.identified, folder, None,
                      'the FINAL FANTASY XI folder, with FFXiMain.dll and '
                      'ROM in it', None)
            return
        if not ss.is_game(folder):
            self.post(self.identified, folder, False,
                      'not a FINAL FANTASY XI folder: it needs FFXiMain.dll, '
                      'FFXi.dll and ROM', None)
            return
        try:
            text, ok = f'game version {ss.identify(folder)}: supported', True
        except ss.Failure:
            digest = ss.buildinfo.sha256(
                os.path.join(folder, 'FFXiMain.dll'))
            text, ok = ('a game version these tools do not know yet. Close '
                        'this window and open the builder again to get the '
                        'newest tools. If it still says this, report this '
                        f'number: {digest[:16]}'), False
        self.post(self.identified, folder, ok, text, ss.server_hints(folder))

    def identified(self, folder, ok, text, hints):
        """Says what the folder is. hints is None when it is no game."""
        if folder != self.game.get():
            return
        self.seen = folder, ok, text, hints
        found = kit_settings(self.kit.get().strip())
        kit_game = found[0] if found else ''
        self.follow_info.configure(text='')
        if hints is not None:
            self.repoint(*server_of(folder, hints, kit_game))
        if (ok and self.provider.get() != 'xifo' and
                same_folder(folder, kit_game)):
            text += ("; XI: Forever Offline's kit has changed this game, "
                     'and its changes would show for this server too')
            ok = None
        self.game_info.configure(text=text, foreground={
            True: 'green', False: '#b91c1c', None: '#b45309'}[ok]
                                 if folder else GRAY)

    def repoint(self, key, server, source):
        """Sets the server the game folder says, unless the player chose
        another. Forever Offline plays only the kit's game, so any other
        folder leaves it."""
        now = self.provider.get()
        if self.follows or (now == 'xifo' and key != 'xifo'):
            if key != now:
                self.other_game = ''
                self.provider.set(key)
                self.other_server(server)
            elif key != 'xifo' and server != self.server.get():
                self.fill_server(server)
        elif key == now and not self.server.get().strip():
            self.fill_server(server)
        self.follows = (key == self.provider.get() and
                        (key == 'xifo' or server == self.server.get()))
        name = PRESETS[self.provider.get()]['name']
        if not self.follows:
            text, color = f'Plays on: {name}, as you chose', GRAY
            if source:
                there = server or PRESETS[key]['name']
                text += f'. This game is set up for {there}'
                color = '#b45309'
        elif source:
            text, color = f'Plays on: {name} ({source})', 'green'
            self.server_info.configure(text=source, foreground='green')
        else:
            text, color = ('No server is named in this folder: choose it on '
                           'the next page'), GRAY
        self.follow_info.configure(text=text, foreground=color)

    # ---- the server's own files -----------------------------------------

    def files_cmd(self, what):
        key = self.provider.get()
        return [sys.executable, '-u', HERE / 'serverfiles3ds.py', what,
                PRESETS[key]['files'], '--json']

    def list_packs(self):
        if self.busy:
            return
        self.write(f"getting {PRESETS[self.provider.get()]['name']}'s "
                   'list of files...')
        self.files_job(self.files_cmd('list'))

    def get_packs(self):
        if self.busy:
            return
        cmd = self.files_cmd('get')
        for pid, var in self.pack_boxes:
            if var.get():
                cmd += ['--pack', pid]
        self.files_job(cmd)

    def pick_install(self):
        d = filedialog.askdirectory(
            title=f"{PRESETS[self.provider.get()]['name']}'s folder",
            initialdir=self.installed_at.get() or None, mustexist=True)
        if d:
            self.installed_at.set(os.path.normpath(d))
            self.from_install()

    def from_install(self):
        if self.busy or not self.installed_at.get().strip():
            return
        self.files_job(self.files_cmd('get') +
                       ['--install', self.installed_at.get().strip()])

    def files_job(self, cmd):
        self.set_busy(True)
        self.bar.configure(value=0)
        self.background(self._files_job, cmd)

    def _files_job(self, cmd):
        try:
            self.stream(cmd, self.files_event)
        except Exception as e:  # pylint: disable=broad-except
            self.post(self.write, f'stopped: {e}')
        self.post(self.set_busy, False)

    def files_event(self, text):
        """A line of serverfiles3ds.py --json."""
        try:
            e = json.loads(text)
        except ValueError:
            self.write(text)
            return
        t = e.get('t')
        if t == 'packs':
            self.show_packs(e['packs'])
        elif t == 'progress':
            self.bar.configure(value=100 * e['done'] / max(e['total'], 1))
            self.step.configure(text=f"{e.get('detail', '')}: "
                                f"{e['done']} of {e['total']} files")
        elif t == 'note':
            self.write(e['text'])
        elif t == 'error':
            self.write(e['text'])
            messagebox.showerror(TITLE, e['text'])
        elif t == 'done':
            self.bar.configure(value=100)
            self.step.configure(text='Ready')
            for d in reversed(e['dats']):
                self.dats_first(d)
            self.offer_game(e.get('game'))

    def offer_game(self, game):
        """The install's own game in the game field, when the player
        wants it."""
        here = self.game.get().strip()
        if not game or same_folder(game, here):
            return
        if not ss.is_game(here) or messagebox.askyesno(
                TITLE, f'That install has its own game:\n\n{game}\n\n'
                'Build from it? (Now: ' + here + ')'):
            self.game.set(game)

    def show_packs(self, packs):
        for w in self.packs.winfo_children():
            w.destroy()
        self.pack_boxes = []
        for p in packs:
            extra = [
                'needed to play' if p['required'] else '',
                f"{p['files']} files",
                f"{max(1, round(p['size'] / 2**20))} MB" if p['size'] else '',
                'downloaded' if p['installed'] else '']
            var = tk.BooleanVar(value=p['required'] or p['default_on'] or
                                p['installed'])
            box = ttk.Checkbutton(self.packs, text=p['name'], variable=var)
            box.grid(row=len(self.pack_boxes), column=0, sticky='w')
            if p['required']:
                box.state(['disabled'])
            ttk.Label(self.packs, text=' · '.join(x for x in extra if x),
                      foreground=GRAY).grid(row=len(self.pack_boxes),
                                            column=1, sticky='w', padx=8)
            self.pack_boxes.append((p['id'], var))
        self.download.grid()

    def dats_first(self, folder):
        have = list(self.dats.get(0, 'end'))
        have = [folder] + [d for d in have if not same_folder(d, folder)]
        self.dats.delete(0, 'end')
        for d in have:
            self.dats.insert('end', d)

    def add_dats(self):
        d = filedialog.askdirectory(title='A folder of DATs, laid out like '
                                    'the game folder', mustexist=True)
        if d and not any(same_folder(d, x) for x in self.dats.get(0, 'end')):
            self.dats.insert('end', os.path.normpath(d))

    def dats_up(self):
        sel = self.dats.curselection()
        if not sel or sel[0] == 0:
            return
        n = sel[0]
        d = self.dats.get(n)
        self.dats.delete(n)
        self.dats.insert(n - 1, d)
        self.dats.selection_set(n - 1)

    def dats_remove(self):
        for n in reversed(self.dats.curselection()):
            self.dats.delete(n)

    # ---- the card -------------------------------------------------------

    def find_cards(self):
        found = s3.card_candidates()
        self.cards['values'] = found
        if not self.card.get() and len(found) == 1:
            self.card.set(found[0])

    def pick_card(self):
        d = filedialog.askdirectory(title="The SD card's top folder",
                                    initialdir=self.card.get() or None,
                                    mustexist=True)
        if d:
            self.card.set(os.path.normpath(d))

    # ---- build and install ----------------------------------------------

    def zones(self):
        kind = self.zone_kind.get()
        if kind == 'custom':
            return self.zone_list.get().strip() or 'none'
        return kind

    def problem(self):
        """(page, what stops the build), or None."""
        key = self.provider.get()
        game, card = self.game.get().strip(), self.card.get().strip()
        if key == 'xifo' and not ss.is_game(game):
            return 'server', ("The kit's game folder has no FINAL FANTASY "
                              'XI in it: check the kit folder, or fix '
                              'ffxi_client_dir in its launcher.')
        if not ss.is_game(game):
            return 'game', ('Pick the FINAL FANTASY XI folder first (the '
                            'one with FFXiMain.dll and ROM).')
        if PRESETS[key]['files'] and not self.dats.size():
            return 'overlays', (f"{PRESETS[key]['name']} needs its own "
                                'files: get them on this page first.')
        if not card or not Path(card).is_dir():
            return 'card', ("Pick the SD card's folder first (put the card "
                            'in the PC).')
        return None

    def command(self):
        key = self.provider.get()
        cmd = [sys.executable, '-u', HERE / 'setup_3ds.py',
               '--provider', key,
               '--sd', self.card.get().strip(),
               '--server', self.server.get().strip(),
               '--version', self.version.get().strip(),
               '--loader', self.loader.get().strip(),
               '--zones', self.zones(),
               '--set', self.data_set.get().strip()]
        if key == 'xifo':
            cmd += ['--kit', self.kit.get().strip()]
        else:
            cmd += ['--game', self.game.get().strip()]
            for d in list(self.dats.get(0, 'end')) or ['']:
                cmd += ['--dats', d]
        for var, flag in ((self.offline, '--offline'),
                          (self.offline_fo, '--offline-fo'),
                          (self.redo, '--redo-data'),
                          (self.guides, '--guides'),
                          (self.macros, '--macros'),
                          (self.wayfinder, '--wayfinder'),
                          (self.effects, '--effects'),
                          (self.hidden, '--dump-hidden')):
            if var.get():
                cmd.append(flag)
        if not (self.offline.get() or self.offline_fo.get() or
                self.cia.get()):
            cmd.append('--no-cia')
        try:
            windows = max(1, int(self.windows.get()))
        except (tk.TclError, ValueError):
            windows = 1
        return cmd + ['--dump-windows', str(windows)]

    def start(self):
        if self.busy:
            return
        found = self.problem()
        if found:
            self.goto(found[0])
            messagebox.showerror(TITLE, found[1])
            return
        self.set_busy(True, 'Working... (the first time takes a while)')
        self.bar.configure(value=0)
        self.background(self._run, self.command())

    def set_busy(self, busy, text=None):
        self.busy = busy
        state = 'disabled' if busy else 'normal'
        for w in (self.get_list, self.download, self.use_install):
            w.configure(state=state)
        self.go.configure(state=state)
        if text:
            self.go.configure(text=text)
        elif not busy:
            self.show()

    def _run(self, cmd):
        try:
            self.stream(cmd)
            self.post(self.finished, None)
        except Exception as e:  # pylint: disable=broad-except
            self.post(self.finished, str(e))

    def line(self, text):
        m = STEP.match(text)
        if m:
            self.step.configure(
                text=f'Step {m.group(1)} of {m.group(2)}: {m.group(3)}')
            self.bar.configure(value=0)
        elif BAR.match(text):
            pct, detail = BAR.match(text).groups()
            self.bar.configure(value=int(pct))
            head = self.step.cget('text').split(' - ')[0]
            self.step.configure(text=head + (f' - {detail.strip()}'
                                             if detail.strip() else ''))
        elif COPY.match(text):
            n, total = map(int, COPY.match(text).groups())
            self.bar.configure(value=100 * n / max(total, 1))
        self.write(text)

    def finished(self, error):
        self.set_busy(False)
        if error:
            self.step.configure(text='Stopped: see the log below '
                                '(and build/3ds/setup.log)')
            messagebox.showerror(TITLE, 'Setup stopped. The log in the '
                                 'window says why.\n\nFix that and click '
                                 '"Build and install" again: it carries on '
                                 'from where it was.')
            return
        self.bar.configure(value=100)
        self.step.configure(text='Done')
        messagebox.showinfo(TITLE, 'Done.\n\nOn the 3DS: install '
                            'cias/xizone.cia with FBI, or start xizone from '
                            'the Homebrew Launcher.\n\nAfter a game update, '
                            'open this again and click "Build and install": '
                            'it does only what changed.')


def main():
    root = tk.Tk()
    try:
        ttk.Style().theme_use('vista' if os.name == 'nt' else 'clam')
    except tk.TclError:
        pass
    App(root)
    root.mainloop()


if __name__ == '__main__':
    main()

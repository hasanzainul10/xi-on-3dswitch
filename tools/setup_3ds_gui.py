"""A window for tools/setup_3ds.py.

platforms/3ds/setup-3ds.bat opens it. It asks for the game folder, the
SD card, the server and which zones to make, then runs setup_3ds.py
with those answers. Its steps go to the bar and its lines to the log.

  py -3.12 tools/setup_3ds_gui.py
"""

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
import setup_3ds as s3  # noqa: E402  pylint: disable=wrong-import-position
import setup_switch as ss  # noqa: E402  pylint: disable=wrong-import-position

TITLE = 'XI on Anything: 3DS setup'
STEP = re.compile(r'^\[(\d+)/(\d+)\] (.*)')
BAR = re.compile(r'^\s*\[[#.]+\]\s+(\d+)%\s*(.*)')
COPY = re.compile(r'^\s*(\d+)/(\d+) files copied')
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
ZONE_CHOICES = [
    ('missing', 'Every zone without a pack (about an hour the first time)'),
    ('towns', 'Towns only (a few minutes)'),
    ('none', 'None (use the packs already made)'),
    ('custom', 'These zones:'),
]


class App:  # pylint: disable=too-many-instance-attributes
    """The setup window."""

    def __init__(self, root):
        self.root = root
        self.q = queue.Queue()
        self.saved = s3.load_saved()
        self.busy = False
        self.server_auto = ''
        root.title(TITLE)
        root.minsize(680, 600)
        pad = {'padx': 10, 'pady': 4}

        frm = ttk.Frame(root, padding=12)
        frm.pack(fill='both', expand=True)
        frm.columnconfigure(1, weight=1)
        row = 0

        ttk.Label(frm, text='Build XI on Anything for your New 3DS and put '
                  'it on its SD card.', font=('', 11, 'bold')).grid(
                      row=row, column=0, columnspan=3, sticky='w',
                      pady=(0, 8))
        row += 1

        ttk.Label(frm, text='This PC').grid(row=row, column=0, sticky='nw',
                                             **pad)
        self.pc = ttk.Label(frm, text='checking...', wraplength=460,
                            justify='left')
        self.pc.grid(row=row, column=1, sticky='w', **pad)
        self.fix = ttk.Button(frm, text='Install', command=self.install)
        self.fix.grid(row=row, column=2, sticky='e', **pad)
        self.fix.grid_remove()
        row += 1

        ttk.Label(frm, text='Game folder').grid(row=row, column=0,
                                                 sticky='w', **pad)
        self.game = tk.StringVar(value=self.saved.get('game') or
                                 ss.registry_game() or '')
        ttk.Entry(frm, textvariable=self.game).grid(row=row, column=1,
                                                    sticky='ew', **pad)
        ttk.Button(frm, text='Browse...', command=self.pick_game).grid(
            row=row, column=2, **pad)
        row += 1
        self.game_info = ttk.Label(
            frm, text='the FINAL FANTASY XI folder, with FFXiMain.dll and '
            'ROM in it', foreground='gray')
        self.game_info.grid(row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        self.game.trace_add('write', lambda *_: self.root.after(
            400, self.game_changed, self.game.get()))
        row += 1

        ttk.Label(frm, text='SD card').grid(row=row, column=0, sticky='w',
                                             **pad)
        self.card = tk.StringVar(value=self.saved.get('sd', ''))
        self.cards = ttk.Combobox(frm, textvariable=self.card)
        self.cards.grid(row=row, column=1, sticky='ew', **pad)
        ttk.Button(frm, text='Browse...', command=self.pick_card).grid(
            row=row, column=2, **pad)
        row += 1
        ttk.Label(frm, text='its top folder (e.g. E:\\); a card with '
                  '"Nintendo 3DS" or "luma" on it is found by itself',
                  foreground='gray').grid(row=row, column=1, columnspan=2,
                                          sticky='w', padx=10)
        row += 1

        ttk.Label(frm, text='Server').grid(row=row, column=0, sticky='w',
                                            **pad)
        self.server = tk.StringVar(value=self.saved.get('server', ''))
        ttk.Entry(frm, textvariable=self.server).grid(
            row=row, column=1, columnspan=2, sticky='ew', **pad)
        row += 1
        self.server_info = ttk.Label(
            frm, text='its address, as your launcher uses it',
            foreground='gray')
        self.server_info.grid(row=row, column=1, columnspan=2, sticky='w',
                              padx=10)
        row += 1

        vers = ttk.Frame(frm)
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

        ttk.Label(frm, text='Data set').grid(row=row, column=0, sticky='w',
                                              **pad)
        self.data_set = tk.StringVar(value=self.saved.get('set', ''))
        ttk.Entry(frm, textvariable=self.data_set, width=16).grid(
            row=row, column=1, sticky='w', **pad)
        row += 1
        ttk.Label(frm, text='empty for the main set; a name (as xifo) keeps '
                  "another game build's files beside it, for this server",
                  foreground='gray').grid(row=row, column=1, columnspan=2,
                                          sticky='w', padx=10)
        row += 1

        ttk.Label(frm, text='Zone packs').grid(row=row, column=0,
                                                sticky='nw', **pad)
        zones = ttk.Frame(frm)
        zones.grid(row=row, column=1, columnspan=2, sticky='w', **pad)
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
                          foreground='gray').pack(side='left')
        row += 1
        ttk.Label(frm, text='Zone packs are made by the PC client, which is '
                  'built first. Copies of the game walk through the zones '
                  'by themselves, several at once to go faster.',
                  foreground='gray', wraplength=520,
                  justify='left').grid(row=row, column=1, columnspan=2,
                                       sticky='w', padx=10)
        row += 1
        line = ttk.Frame(frm)
        line.grid(row=row, column=1, columnspan=2, sticky='w', padx=10)
        self.windows = tk.IntVar(value=self.saved.get('dump_windows') or
                                 s3.dump_windows_default())
        ttk.Label(line, text='Copies of the game at once:').pack(side='left')
        ttk.Spinbox(line, from_=1, to=s3.DUMP_WINDOWS_MOST, width=3,
                    textvariable=self.windows).pack(side='left', padx=4)
        ttk.Label(line, text=f'(about {s3.DUMP_WINDOW_GB} GB of memory '
                  'each)', foreground='gray').pack(side='left')
        row += 1
        self.hidden = tk.BooleanVar(value=self.saved.get('dump_hidden', True))
        ttk.Checkbutton(frm, text='Hide their windows (they work in the '
                        'background)', variable=self.hidden).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1

        self.cia = tk.BooleanVar(value=True)
        ttk.Checkbutton(frm, text='Also make a .cia to install with FBI '
                        '(a home menu icon and more memory)',
                        variable=self.cia).grid(row=row, column=1,
                                                columnspan=2, sticky='w',
                                                padx=10)
        row += 1
        self.offline = tk.BooleanVar(value=self.saved.get('offline', False))
        ttk.Checkbutton(frm, text='Offline play with no server (New 3DS, '
                        'needs the .cia; GPL-3, about 270 MB download)',
                        variable=self.offline).grid(row=row, column=1,
                                                    columnspan=2, sticky='w',
                                                    padx=10)
        row += 1
        self.offline_fo = tk.BooleanVar(
            value=self.saved.get('offline_fo', False))
        ttk.Checkbutton(frm, text='Offline play with XI: Forever Offline '
                        '(its own title; GPL-3, about 330 MB download)',
                        variable=self.offline_fo).grid(row=row, column=1,
                                                       columnspan=2,
                                                       sticky='w', padx=10)
        row += 1
        self.redo = tk.BooleanVar(value=False)
        ttk.Checkbutton(frm, text="Make all the game's data again",
                        variable=self.redo).grid(row=row, column=1,
                                                 columnspan=2, sticky='w',
                                                 padx=10)
        row += 1
        self.guides = tk.BooleanVar(value=True)
        ttk.Checkbutton(frm, text='Quest and mission guides with walkthroughs '
                        '(from ffxi-chronicle, text from BG-wiki)',
                        variable=self.guides).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1
        self.macros = tk.BooleanVar(value=False)
        ttk.Checkbutton(frm, text='Fetch the macro library from '
                        'slashmacros.com', variable=self.macros).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1
        self.wayfinder = tk.BooleanVar(value=True)
        ttk.Checkbutton(frm, text="The Wayfinder's routes, walking "
                        "paths and Find (LandSandBoat's files, about 370 MB "
                        'once)',
                        variable=self.wayfinder).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1

        self.go = ttk.Button(frm, text='Build and install',
                             command=self.start)
        self.go.grid(row=row, column=0, columnspan=3, sticky='ew',
                     pady=(12, 4), padx=10, ipady=6)
        row += 1
        self.step = ttk.Label(frm, text='')
        self.step.grid(row=row, column=0, columnspan=3, sticky='w', padx=10)
        row += 1
        self.bar = ttk.Progressbar(frm, maximum=100)
        self.bar.grid(row=row, column=0, columnspan=3, sticky='ew', padx=10,
                      pady=4)
        row += 1

        logf = ttk.Frame(frm)
        logf.grid(row=row, column=0, columnspan=3, sticky='nsew', padx=10,
                  pady=(4, 0))
        frm.rowconfigure(row, weight=1)
        self.log = tk.Text(logf, height=10, wrap='word', state='disabled',
                           font=('Consolas', 9) if os.name == 'nt' else None)
        sb = ttk.Scrollbar(logf, command=self.log.yview)
        self.log.configure(yscrollcommand=sb.set)
        self.log.pack(side='left', fill='both', expand=True)
        sb.pack(side='right', fill='y')

        self.root.after(100, self.pump)
        self.find_cards()
        self.check_pc()
        if self.game.get():
            self.game_changed(self.game.get())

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

    def stream(self, cmd):
        """cmd's output into the log; raises when it fails."""
        p = subprocess.Popen([str(c) for c in cmd], cwd=s3.ROOT,
                             stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT,
                             stdin=subprocess.DEVNULL, text=True,
                             errors='replace', creationflags=NO_WINDOW)
        for line in p.stdout:
            self.post(self.line, line.rstrip('\n'))
        if p.wait():
            raise RuntimeError(f'stopped with code {p.returncode}')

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

    # ---- the game, the card ---------------------------------------------

    def pick_game(self):
        d = filedialog.askdirectory(
            title='The FINAL FANTASY XI folder (with FFXiMain.dll and ROM)',
            initialdir=self.game.get() or None, mustexist=True)
        if d:
            self.game.set(os.path.normpath(d))

    def game_changed(self, folder):
        if folder == self.game.get():
            self.background(self._identify, folder)

    def _identify(self, folder):
        if not folder:
            return
        if not ss.is_game(folder):
            self.post(self.identified, folder, False,
                      'not a FINAL FANTASY XI folder: it needs FFXiMain.dll, '
                      'FFXi.dll and ROM', [])
            return
        try:
            text, ok = f'game version {ss.identify(folder)}: supported', True
        except ss.Failure:
            text, ok = ('a game version XI on Anything does not know yet: it '
                        'needs its metadata first '
                        '(docs/new-client-version.md)'), False
        self.post(self.identified, folder, ok, text, ss.server_hints(folder))

    def identified(self, folder, ok, text, hints):
        if folder != self.game.get():
            return
        self.game_info.configure(text=text,
                                 foreground='green' if ok else '#b91c1c')
        if hints and self.server.get() in ('', self.server_auto):
            self.server_auto = hints[0][0]
            self.server.set(self.server_auto)
            self.server_info.configure(
                text=f'found in your launcher: {hints[0][1]}',
                foreground='green')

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

    def start(self):
        if self.busy:
            return
        game, card = self.game.get().strip(), self.card.get().strip()
        if not ss.is_game(game):
            messagebox.showerror(TITLE, 'Pick the FINAL FANTASY XI folder '
                                 'first (the one with FFXiMain.dll and ROM).')
            return
        if not card or not Path(card).is_dir():
            messagebox.showerror(TITLE, "Pick the SD card's folder first "
                                 '(put the card in the PC).')
            return
        cmd = [sys.executable, '-u', HERE / 'setup_3ds.py', '--game', game,
               '--sd', card, '--server', self.server.get().strip(),
               '--version', self.version.get().strip(),
               '--loader', self.loader.get().strip(),
               '--zones', self.zones()]
        if self.data_set.get().strip():
            cmd += ['--set', self.data_set.get().strip()]
        if self.offline.get():
            cmd.append('--offline')
        if self.offline_fo.get():
            cmd.append('--offline-fo')
        if not (self.offline.get() or self.offline_fo.get() or
                self.cia.get()):
            cmd.append('--no-cia')
        if self.redo.get():
            cmd.append('--redo-data')
        if self.guides.get():
            cmd.append('--guides')
        if self.macros.get():
            cmd.append('--macros')
        if self.wayfinder.get():
            cmd.append('--wayfinder')
        try:
            windows = max(1, int(self.windows.get()))
        except (tk.TclError, ValueError):
            windows = 1
        cmd += ['--dump-windows', str(windows)]
        if self.hidden.get():
            cmd.append('--dump-hidden')
        self.busy = True
        self.go.configure(state='disabled',
                          text='Working... (the first time takes a while)')
        self.bar.configure(value=0)
        self.background(self._run, cmd)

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
        self.busy = False
        self.go.configure(state='normal', text='Build and install')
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

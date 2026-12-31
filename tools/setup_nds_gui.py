"""A window for tools/setup_nds.py.

It asks for the game folder, the SD card, which zones to make and which
characters to draw, then runs setup_nds.py with those answers. Its steps
go to the bar and its lines to the log.

  py -3.12 tools/setup_nds_gui.py
"""

import os
import queue
import shutil
import re
import subprocess
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import setup_nds as sn  # noqa: E402  pylint: disable=wrong-import-position
import setup_3ds as s3  # noqa: E402  pylint: disable=wrong-import-position
import setup_switch as ss  # noqa: E402  pylint: disable=wrong-import-position

TITLE = 'XI on Anything: DS setup'
GO = {True: 'Build, then copy to the SD card', False: 'Build'}
STEP = re.compile(r'^\[(\d+)/(\d+)\] (.*)')
BAR = re.compile(r'^\s*\[[#.]+\]\s+(\d+)%\s*(.*)')
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
ZONE_CHOICES = [
    ('all', 'Every zone (many hours the first time)'),
    ('towns', 'Towns only'),
    ('custom', 'These zones:'),
]
SPRITE_TEXT = {
    'still': 'Out of battle: standing and walking',
    'ride': 'Riding a chocobo',
    'work': 'Crafting and fishing',
    'mount': 'Other mounts',
    'battle': 'Battle motions, a set for each weapon',
    'shot': 'Ranged shots',
    'sheathed': 'Weapons out of battle (shown on a DSi only)',
    'emote': 'Emotes (optional: many hours, longer than all the rest)',
}


class App:  # pylint: disable=too-many-instance-attributes
    """The setup window."""

    def __init__(self, root):
        self.root = root
        self.q = queue.Queue()
        self.saved = sn.load_json(sn.SAVED)
        self.busy = False
        root.title(TITLE)
        root.minsize(680, 640)
        pad = {'padx': 10, 'pady': 4}

        frm = ttk.Frame(root, padding=12)
        frm.pack(fill='both', expand=True)
        frm.columnconfigure(1, weight=1)
        row = 0

        ttk.Label(frm, text='Build XI on Anything for your DS or DSi and '
                  'put it on its SD card.', font=('', 11, 'bold')).grid(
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

        ttk.Label(frm, text='Builds in').grid(row=row, column=0,
                                               sticky='w', **pad)
        self.out = tk.StringVar(value=self.saved.get('out') or str(sn.HOME))
        ttk.Entry(frm, textvariable=self.out).grid(row=row, column=1,
                                                   sticky='ew', **pad)
        ttk.Button(frm, text='Browse...', command=self.pick_out).grid(
            row=row, column=2, **pad)
        row += 1
        self.out_info = ttk.Label(frm, foreground='gray', wraplength=520,
                                  justify='left')
        self.out_info.grid(row=row, column=1, columnspan=2, sticky='w',
                           padx=10)
        self.out.trace_add('write', lambda *_: self.out_changed())
        self.out_changed()
        row += 1

        ttk.Label(frm, text='SD card').grid(row=row, column=0, sticky='w',
                                             **pad)
        self.card = tk.StringVar(value=self.saved.get('sd', ''))
        self.cards = ttk.Combobox(frm, textvariable=self.card)
        self.cards.grid(row=row, column=1, sticky='ew', **pad)
        self.card_pick = ttk.Button(frm, text='Browse...',
                                    command=self.pick_card)
        self.card_pick.grid(row=row, column=2, **pad)
        row += 1
        self.copy = tk.BooleanVar(value=self.saved.get('copy', True))
        ttk.Checkbutton(frm, text='Copy to the SD card at the end',
                        variable=self.copy,
                        command=self.copy_changed).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1
        self.card_info = ttk.Label(frm, foreground='gray', wraplength=520,
                                   justify='left')
        self.card_info.grid(row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1

        ttk.Label(frm, text='Zones').grid(row=row, column=0, sticky='nw',
                                           **pad)
        zones = ttk.Frame(frm)
        zones.grid(row=row, column=1, columnspan=2, sticky='w', **pad)
        saved_zones = self.saved.get('zones', 'all')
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
        ttk.Label(frm, text='A zone is made from a dump of it. The PC client '
                  '(built first) dumps the zones that have none: copies of '
                  'the game walk through them by themselves.',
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
        self.no_dump = tk.BooleanVar(value=False)
        ttk.Checkbutton(frm, text='Dump nothing: make only the zones that '
                        'have a dump', variable=self.no_dump).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            padx=10)
        row += 1

        ttk.Label(frm, text='Characters').grid(row=row, column=0,
                                                sticky='nw', **pad)
        chars = ttk.Frame(frm)
        chars.grid(row=row, column=1, columnspan=2, sticky='w', **pad)
        saved_sprites = self.saved.get('sprites',
                                       ','.join(sn.SPRITE_DEFAULT)).split(',')
        self.sprites = {}
        for name in sn.SPRITE_PASSES:
            self.sprites[name] = tk.BooleanVar(value=name in saved_sprites)
            ttk.Checkbutton(chars, text=SPRITE_TEXT[name],
                            variable=self.sprites[name]).pack(anchor='w')
        row += 1
        ttk.Label(frm, text='Every race in every piece of gear: the longest '
                  'step, many hours on most PCs. A pass drawn once is not '
                  'drawn again.', foreground='gray', wraplength=520,
                  justify='left').grid(row=row, column=1, columnspan=2,
                                       sticky='w', padx=10)
        row += 1

        ttk.Label(frm, text='Effects').grid(row=row, column=0, sticky='w',
                                            **pad)
        self.effects = tk.BooleanVar(value=self.saved.get('effects', True))
        ttk.Checkbutton(frm, text='Record the effects of spells, abilities '
                        'and hits from the PC game',
                        variable=self.effects,
                        command=self.spells_changed).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            **pad)
        row += 1
        ttk.Label(frm, text='Recorded before').grid(row=row, column=0,
                                                     sticky='w', **pad)
        self.spells = tk.StringVar(value=self.saved.get('spells', ''))
        ttk.Entry(frm, textvariable=self.spells).grid(row=row, column=1,
                                                      sticky='ew', **pad)
        ttk.Button(frm, text='Browse...', command=self.pick_spells).grid(
            row=row, column=2, **pad)
        row += 1
        self.spells_info = ttk.Label(frm, foreground='gray', wraplength=520,
                                     justify='left')
        self.spells_info.grid(row=row, column=1, columnspan=2, sticky='w',
                              padx=10)
        self.spells.trace_add('write', lambda *_: self.spells_changed())
        self.spells_changed()
        row += 1

        ttk.Label(frm, text='Start over').grid(row=row, column=0,
                                                sticky='w', **pad)
        self.redo = tk.BooleanVar(value=False)
        ttk.Checkbutton(frm, text='Download the newest NPC, monster and zone '
                        'lists, and redo every step', variable=self.redo).grid(
                            row=row, column=1, columnspan=2, sticky='w',
                            **pad)
        row += 1
        ttk.Label(frm, text='Only when NPCs or monsters on the DS are out of '
                  'date. Leave it off otherwise.', foreground='gray',
                  wraplength=520, justify='left').grid(
                      row=row, column=1, columnspan=2, sticky='w', padx=10)
        row += 1

        self.go = ttk.Button(frm, text=GO[True],
                             command=self.start)
        self.go.grid(row=row, column=0, columnspan=3, sticky='ew',
                     pady=(12, 4), padx=10, ipady=6)
        row += 1
        self.copy_changed()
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
        p = subprocess.Popen([str(c) for c in cmd], cwd=sn.ROOT,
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
        self.background(self._check_pc)

    def _check_pc(self):
        try:
            problems = sn.check_pc()
        except Exception as e:  # pylint: disable=broad-except
            problems = [f'could not check: {e}']
        self.post(self.pc_checked, problems)

    def pc_checked(self, problems):
        if problems:
            self.pc.configure(text='missing: ' + '; '.join(problems),
                              foreground='#b45309')
            if any("Python's" in p for p in problems):
                self.fix.grid()
        else:
            self.pc.configure(text='ready (BlocksDS: '
                              f'{sn.msys_with_blocksds() / sn.BLOCKSDS})',
                              foreground='green')

    def install(self):
        if self.busy:
            return
        self.busy = True
        self.fix.configure(state='disabled')
        self.background(self._install)

    def _install(self):
        try:
            self.stream([sys.executable, '-u', HERE / 'setup_nds.py',
                         '--install', '--check'])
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
                      'FFXi.dll and ROM')
            return
        try:
            text, ok = f'game version {ss.identify(folder)}: supported', True
        except ss.Failure:
            text, ok = ('a game version XI on Anything does not know yet: it '
                        'needs its metadata first '
                        '(docs/new-client-version.md)'), False
        self.post(self.identified, folder, ok, text)

    def identified(self, folder, ok, text):
        if folder != self.game.get():
            return
        self.game_info.configure(text=text,
                                 foreground='green' if ok else '#b91c1c')

    def find_cards(self):
        found = sn.ds_cards()
        self.cards['values'] = found
        if not self.card.get() and len(found) == 1:
            self.card.set(found[0])

    def copy_changed(self):
        copy = self.copy.get()
        state = 'normal' if copy else 'disabled'
        self.cards.configure(state=state)
        self.card_pick.configure(state=state)
        if copy:
            text = ('Its top folder (e.g. E:\\). The last step copies the '
                    'finished build there: the game files to xinds\\ and '
                    'the app to roms\\nds\\. Older game files there are '
                    'replaced. Your sign-in, settings, hotbar and logs are '
                    'kept. A card with "xinds", "_nds" or "roms\\nds" on it '
                    'is found by itself.')
        else:
            text = ('Nothing is copied. At the end, the card\'s files are '
                    'in the build folder\'s card\\xinds, and the app is '
                    f'{sn.APP}. Copy them to the card yourself.')
        self.card_info.configure(text=text)
        if not self.busy:
            self.go.configure(text=GO[copy])

    def out_changed(self):
        text = ('Everything is made here, on this PC. The SD card is not '
                'touched until the last step.')
        place = Path(self.out.get().strip() or '.')
        while not place.exists() and place.parent != place:
            place = place.parent
        try:
            free = shutil.disk_usage(place).free / 2**30
            text += f' {free:.0f} GB free there.'
        except OSError:
            pass
        self.out_info.configure(text=text)

    def pick_out(self):
        d = filedialog.askdirectory(title='The folder to build in',
                                    initialdir=self.out.get() or None)
        if d:
            self.out.set(os.path.normpath(d))

    def pick_spells(self):
        d = filedialog.askdirectory(title='A spells folder recorded before',
                                    initialdir=self.spells.get() or None,
                                    mustexist=True)
        if d:
            self.spells.set(os.path.normpath(d))

    def spells_changed(self):
        folder = self.spells.get().strip()
        n = len([f for f in os.listdir(folder) if f.endswith('.rfx')]) \
            if folder and os.path.isdir(folder) else 0
        if not self.effects.get():
            text = 'Spells, abilities and hits will have no effects.'
        elif n:
            text = (f'{n} effects recorded there are used, and nothing is '
                    'recorded.')
        elif folder:
            text = 'No effects in that folder: empty it to record them.'
        else:
            text = ('Leave this empty to record them: the game plays each '
                    'effect by itself, an hour or two the first time. An '
                    'effect recorded before is kept.')
        self.spells_info.config(text=text)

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
            return self.zone_list.get().strip() or 'towns'
        return kind

    def start(self):
        if self.busy:
            return
        game, card = self.game.get().strip(), self.card.get().strip()
        copy = self.copy.get()
        if not ss.is_game(game):
            messagebox.showerror(TITLE, 'Pick the FINAL FANTASY XI folder '
                                 'first (the one with FFXiMain.dll and ROM).')
            return
        if copy and (not card or not (Path(card).is_dir() or
                                      Path(card).parent.is_dir())):
            messagebox.showerror(TITLE, "Pick the SD card's folder first "
                                 '(put the card in the PC).')
            return
        out = self.out.get().strip()
        if not out:
            messagebox.showerror(TITLE, 'Pick the folder to build in first.')
            return
        passes = [n for n in sn.SPRITE_PASSES if self.sprites[n].get()]
        cmd = [sys.executable, '-u', HERE / 'setup_nds.py', '--game', game,
               '--out', out, '--zones', self.zones(),
               '--sprites', ','.join(passes) or 'none']
        cmd += ['--sd', card] if copy else ['--no-card']
        if not self.effects.get():
            cmd.append('--no-effects')
        elif self.spells.get().strip():
            cmd += ['--spells', self.spells.get().strip()]
        if self.redo.get():
            cmd.append('--redo-data')
        if self.no_dump.get():
            cmd.append('--no-dump')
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
        self.write(text)

    def finished(self, error):
        self.busy = False
        go = GO[self.copy.get()]
        self.go.configure(state='normal', text=go)
        if error:
            self.step.configure(text='Stopped: see the log below '
                                f'(and {self.out.get()}\\setup.log)')
            messagebox.showerror(TITLE, 'Setup stopped. The log in the '
                                 'window says why.\n\nFix that and click '
                                 f'"{go}" again: it carries on from where '
                                 'it was.')
            return
        self.bar.configure(value=100)
        self.step.configure(text='Done')
        where = '' if self.copy.get() else (
            f'Copy {self.out.get()}\\card\\xinds to the card as xinds, and '
            f'{sn.APP} to its roms\\nds.\n\n')
        messagebox.showinfo(TITLE, f'Done.\n\n{where}On the DS or DSi: '
                            'start roms/nds/xinds.nds from TWiLight Menu++ '
                            'and sign in on its page.\n\nAfter a game '
                            f'update, open this again and click "{go}": it '
                            'does only what changed.')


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

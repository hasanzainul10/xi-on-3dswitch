"""Copy a 3DS card folder to the SD card, or send it to the 3DS over Wi-Fi.

  py -3.12 tools/card3ds.py drives [--json]
  py -3.12 tools/card3ds.py send <folder> --to <card root> [--link] [--json]
  py -3.12 tools/card3ds.py send <folder> --ftp <3DS address>[:port] [--json]

<folder> is what setup_3ds.py --sd made: a copy of the card's 3ds/ and
cias/ folders. "drives" lists the PC's removable drives, the ones that
look like a 3DS card first.

--ftp sends to an FTP server on the 3DS, such as ftpd (port 5000 by
default). It signs in as anonymous.

--link is for an emulator's card on the folder's own drive, such as
Azahar's: the files are hard links to the folder's, so nothing is
copied and no room is taken. The files right in 3ds/xinet/ are copied
all the same, since the 3DS app writes there (profiles, sign-ins,
settings) and would change the folder's copy through a link.

The 3DS adds and edits profiles itself, so the folder's profiles.txt is
merged into the card's: a profile for the same server takes the
folder's version, loader and set, and keeps the rest.

Both keep a list of what they sent on the card, in 3ds/xinet/card.json:
a file is sent again only when its size or time changed, and a file
they sent that the folder no longer has is deleted. A stopped send goes
on from where it was. --json prints setup_3ds.py's events.
"""
import argparse
import ftplib
import json
import os
import posixpath
import shutil
import string
import sys
from pathlib import Path

MANIFEST = '3ds/xinet/card.json'
PROFILES = '3ds/xinet/profiles.txt'
WRITTEN = '3ds/xinet'  # where the 3DS app writes its own files
FTP_PORT = 5000
# card.json is written again after this many bytes, so a stopped send
# loses little
SAVE_EVERY = 64 << 20
JSON_OUT = False


class Failure(Exception):
    pass


def emit(**event):
    print(json.dumps(event), flush=True)


def note(text):
    if JSON_OUT:
        emit(t='note', text=text)
    else:
        print('  ' + text, flush=True)


def progress(done, total, detail):
    if JSON_OUT:
        emit(t='progress', done=done, total=total, detail=detail)
    else:
        print(f'  {done * 100 // max(total, 1):3d}%  {detail}', flush=True)


def removable_drives():
    """[(root, label, looks like a 3DS card)], the 3DS ones first."""
    if sys.platform != 'win32':
        roots = [d for b in ('/Volumes', '/media', '/run/media')
                 if Path(b).is_dir() for d in Path(b).iterdir()]
        found = [(str(r), r.name) for r in roots]
    else:
        import ctypes  # pylint: disable=import-outside-toplevel
        k32 = ctypes.windll.kernel32
        found = []
        for d in string.ascii_uppercase:
            root = f'{d}:\\'
            # 2 is DRIVE_REMOVABLE: SD readers and USB sticks
            if k32.GetDriveTypeW(root) != 2 or not os.path.exists(root):
                continue
            name = ctypes.create_unicode_buffer(261)
            k32.GetVolumeInformationW(root, name, 261, None, None, None,
                                      None, 0)
            found.append((root, name.value))
    out = []
    for root, label in found:
        r = Path(root)
        try:
            is3ds = any((r / n).is_dir() for n in
                        ('Nintendo 3DS', 'luma', '3ds'))
        except OSError:
            continue
        out.append((root, label, is3ds))
    return sorted(out, key=lambda d: not d[2])


def local_files(folder):
    """{card path: (file, size, whole seconds)} for every file."""
    files = {}
    for p in sorted(folder.rglob('*')):
        if p.is_file():
            st = p.stat()
            files[p.relative_to(folder).as_posix()] = (
                p, st.st_size, int(st.st_mtime))
    files.pop(MANIFEST, None)
    return files


def merge_profiles(card_text, ours):
    """The card's profiles.txt with ours in it. A line is
    label|server|character|version|loader|set[|pin[|home]]."""
    lines = [line for line in card_text.splitlines() if line.strip()]
    for new in ours.splitlines():
        f = new.split('|')
        if len(f) < 6:
            continue
        for n, line in enumerate(lines):
            old = line.split('|')
            if len(old) >= 3 and old[1] == f[1]:
                lines[n] = '|'.join(old[:3] + f[3:6] + old[6:])
                break
        else:
            lines.append(new)
    return ''.join(line + '\n' for line in lines)


class Drive:
    """A card mounted on this PC, or an emulator's card folder."""

    def __init__(self, root, link=False):
        self.root = Path(root)
        self.link = link
        if not self.root.is_dir():
            raise Failure(f'No card at {root}.')

    def read(self, rel):
        try:
            return (self.root / rel).read_bytes()
        except OSError:
            return None

    def write(self, rel, data):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def same(self, rel, size, mtime, listed):
        """The card's own copy is checked, so a card set up by
        setup_3ds.py, with no card.json, is not sent again."""
        del listed
        try:
            st = (self.root / rel).stat()
        except OSError:
            return False
        return st.st_size == size and abs(int(st.st_mtime) - mtime) <= 2

    def put(self, src, rel):
        dst = self.root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if self.link and posixpath.dirname(rel) != WRITTEN:
            dst.unlink(missing_ok=True)
            try:
                os.link(src, dst)
                return
            except OSError:
                pass  # another drive: a copy after all
        shutil.copy2(src, dst)

    def delete(self, rel):
        (self.root / rel).unlink(missing_ok=True)

    def close(self):
        pass


class Ftp:
    """A 3DS's FTP server."""

    def __init__(self, where):
        host, _, port = where.partition(':')
        try:
            self.ftp = ftplib.FTP()
            self.ftp.connect(host, int(port or FTP_PORT), timeout=30)
            self.ftp.login()
        except (OSError, ftplib.Error) as e:
            raise Failure(f'Could not reach the 3DS at {where} ({e}). Start '
                          'ftpd on it and check the address it shows.') \
                from None
        self.made = set()

    def read(self, rel):
        chunks = []
        try:
            self.ftp.retrbinary('RETR /' + rel, chunks.append)
        except ftplib.Error:
            return None
        return b''.join(chunks)

    def write(self, rel, data):
        import io  # pylint: disable=import-outside-toplevel
        self.folder(posixpath.dirname(rel))
        self.ftp.storbinary('STOR /' + rel, io.BytesIO(data))

    def same(self, rel, size, mtime, listed):
        """card.json is trusted: asking the 3DS about each file takes
        about as long as a small send."""
        del rel
        return listed == [size, mtime]

    def folder(self, path):
        parts = [p for p in path.split('/') if p]
        for n in range(1, len(parts) + 1):
            sub = '/' + '/'.join(parts[:n])
            if sub in self.made:
                continue
            try:
                self.ftp.mkd(sub)
            except ftplib.error_perm:
                pass
            self.made.add(sub)

    def put(self, src, rel):
        self.folder(posixpath.dirname(rel))
        with open(src, 'rb') as f:
            self.ftp.storbinary('STOR /' + rel, f, blocksize=1 << 16)

    def delete(self, rel):
        try:
            self.ftp.delete('/' + rel)
        except ftplib.error_perm:
            pass

    def close(self):
        try:
            self.ftp.quit()
        except (OSError, ftplib.Error):
            self.ftp.close()


def send(folder, card):
    """Sends what changed in folder to card. Returns the files sent."""
    files = local_files(folder)
    try:
        sent = json.loads(card.read(MANIFEST) or b'{}')
    except ValueError:
        sent = {}
    listed = dict(sent)

    def save():
        card.write(MANIFEST, json.dumps(sent).encode())

    ours = files.pop(PROFILES, None)
    if ours:
        theirs = (card.read(PROFILES) or b'').decode('utf-8', 'replace')
        merged = merge_profiles(theirs, ours[0].read_text(encoding='utf-8'))
        if merged != theirs:
            card.write(PROFILES, merged.encode())
            note('profiles.txt: the kit\'s server is in it')
    sent.pop(PROFILES, None)
    gone = [rel for rel in sent if rel not in files]
    for rel in gone:
        card.delete(rel)
        del sent[rel]
    if gone:
        note(f'{len(gone)} files the folder no longer has were deleted')
    todo = [(rel, f) for rel, f in files.items()
            if not card.same(rel, f[1], f[2], sent.get(rel))]
    total = sum(f[1] for _, f in todo)
    done = unsaved = 0
    for n, (rel, (src, size, mtime)) in enumerate(todo, 1):
        card.put(src, rel)
        sent[rel] = [size, mtime]
        done += size
        unsaved += size
        if unsaved >= SAVE_EVERY:
            save()
            unsaved = 0
        progress(done, total, f'{n}/{len(todo)} files, {done >> 20} of '
                 f'{total >> 20} MB')
    for rel, f in files.items():
        sent[rel] = [f[1], f[2]]
    if sent != listed:
        save()
    return len(todo)


def main():
    global JSON_OUT  # pylint: disable=global-statement
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('what', choices=['drives', 'send'])
    ap.add_argument('folder', nargs='?', help='the folder to send')
    ap.add_argument('--to', help="the card's root, as E:\\")
    ap.add_argument('--ftp', metavar='ADDRESS[:PORT]',
                    help="the 3DS's FTP server")
    ap.add_argument('--link', action='store_true',
                    help='with --to: hard links, for an emulator\'s card')
    ap.add_argument('--json', action='store_true',
                    help='JSON events a line, for a launcher')
    a = ap.parse_args()
    JSON_OUT = a.json
    if a.what == 'drives':
        drives = removable_drives()
        if JSON_OUT:
            emit(t='drives', drives=[{'root': r, 'label': lab, '3ds': is3ds}
                                     for r, lab, is3ds in drives])
        for r, lab, is3ds in drives:
            if not JSON_OUT:
                print(f'{r}  {lab}' + ('  (a 3DS card)' if is3ds else ''))
        return
    if not a.folder or not Path(a.folder).is_dir():
        raise Failure('Give the folder setup_3ds.py made.')
    if bool(a.to) == bool(a.ftp):
        raise Failure('Give --to <card> or --ftp <3DS address>.')
    card = Drive(a.to, a.link) if a.to else Ftp(a.ftp)
    try:
        n = send(Path(a.folder), card)
    finally:
        card.close()
    if JSON_OUT:
        emit(t='done', sent=n)
    else:
        print(f'{n} files sent' if n else 'The card was up to date.')


if __name__ == '__main__':
    try:
        main()
    except (Failure, OSError, ftplib.Error) as e:
        if JSON_OUT:
            emit(t='error', text=str(e))
        print(str(e), file=sys.stderr)
        raise SystemExit(1) from None
    except KeyboardInterrupt:
        if JSON_OUT:
            emit(t='stopped')
        raise SystemExit(130) from None

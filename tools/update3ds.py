"""Make the signed update channel the 3DS app updates itself from.

  py -3.12 tools/update3ds.py key
  py -3.12 tools/update3ds.py make <tag> [--channel C] [--notes FILE]
                                         [--data N] [--assets DIR ...]
  py -3.12 tools/update3ds.py verify <dir>
  py -3.12 tools/update3ds.py publish <dir>

key makes the signing key, once, outside the repository (KEY), and
writes its public half into the app's source (KEY_HEADER). Keep the
private key safe: without it, the apps already out cannot take another
update.

make reads the release <tag>'s files (from --assets, build/3ds/offline,
or the release itself, checked against its SHA256SUMS.txt) and writes,
into build/3ds/update/<tag>/:

  update.json   the release, its notes, the data format its app needs
                (data_format.h, which the release's source must match),
                and each app and server card with sizes and sha256
  update.sig    an ECDSA P-256 signature of update.json (r then s, 32
                bytes each), checked with the key built into the app
  <card>-<tag>.txt
                a server card's files, one a line, so the 3DS fetches
                only the changed ones out of the card's zip by range:
                  sha256 size offset packed method path
                offset is where the file's packed bytes start in the zip,
                and method is 0 (stored) or 8 (raw deflate)

The 3DS checks the clock-free signature instead of GitHub's
certificate: its clock is often wrong, and it has no current roots.

publish uploads them to the channel's release (CHANNELS), which keeps
one fixed tag so the 3DS always finds it. A testing channel takes
prereleases.
"""
import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import (
    decode_dss_signature, encode_dss_signature)

from setup_3ds import data_format

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / 'build' / '3ds'
REPO = 'hasanzainul10/xi-on-3dswitch'
KEY = Path('D:/work/keys/xi3ds-update.pem')
KEY_HEADER = ROOT / 'platforms' / '3ds' / 'net' / 'update_key.h'
CHANNELS = {'stable': '3ds-channel', 'testing': '3ds-channel-test'}
# The manifest's own layout, which the app checks first.
FORMAT = 1
# What each app is, by its release file, and the server card it plays.
APPS = {'offline': ('xizone-offline.cia', 'xiserver'),
        'offline-fo': ('xizone-offline-fo.cia', 'xiserver-fo'),
        '3dsx': ('xizone.3dsx', None)}
CARDS = {'xiserver': 'xiserver-card.zip',
         'xiserver-fo': 'xiserver-fo-card.zip'}
LIST_MAGIC = 'xi3ds-card'


class Failure(Exception):
    pass


def release_number(tag):
    """3ds-v0.8.1 as 801: what the app compares with its own."""
    m = re.fullmatch(r'3ds-v(\d+)\.(\d+)(?:\.(\d+))?', tag)
    if not m or int(m[2]) > 99 or int(m[3] or 0) > 99:
        raise Failure(f'{tag} is not a release tag like 3ds-v0.8.1.')
    return int(m[1]) * 10000 + int(m[2]) * 100 + int(m[3] or 0)


def url_of(tag, name):
    return f'https://github.com/{REPO}/releases/download/{tag}/{name}'


def get(url):
    req = urllib.request.Request(url, headers={'User-Agent': 'xi-on-anything'})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while block := f.read(1 << 20):
            h.update(block)
    return h.hexdigest()


# ---- the key --------------------------------------------------------------

def public_point(key):
    """The public key as the app holds it: 0x04, x, y."""
    return key.public_key().public_bytes(
        serialization.Encoding.X962,
        serialization.PublicFormat.UncompressedPoint)


def write_header(point):
    rows = [', '.join(f'0x{b:02x}' for b in point[i:i + 8])
            for i in range(0, len(point), 8)]
    KEY_HEADER.write_text(
        '/*\n'
        ' * The public half of the key update.json is signed with\n'
        ' * (tools/update3ds.py): an uncompressed P-256 point.\n'
        ' */\n'
        '#pragma once\n\n'
        'static const unsigned char xi_update_key[65] = {\n' +
        ''.join(f'\t{r},\n' for r in rows) + '};\n',
        encoding='ascii', newline='\n')


def load_key():
    if not KEY.exists():
        raise Failure(f'No signing key at {KEY}: run "update3ds.py key".')
    return serialization.load_pem_private_key(KEY.read_bytes(), None)


def do_key(_):
    if KEY.exists():
        raise Failure(f'{KEY} exists: it signs what the apps already out '
                      'take, so it is never made again.')
    key = ec.generate_private_key(ec.SECP256R1())
    KEY.parent.mkdir(parents=True, exist_ok=True)
    KEY.write_bytes(key.private_bytes(
        serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption()))
    write_header(public_point(key))
    print(f'signing key: {KEY} (keep it safe, never commit it)\n'
          f'public key: {KEY_HEADER}')


def sign(key, data):
    r, s = decode_dss_signature(key.sign(data, ec.ECDSA(hashes.SHA256())))
    return r.to_bytes(32, 'big') + s.to_bytes(32, 'big')


def header_key():
    """The public key in the app's source."""
    text = KEY_HEADER.read_text(encoding='ascii')
    point = bytes(int(h, 16) for h in re.findall(r'0x([0-9a-f]{2})', text))
    return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(),
                                                         point)


def check_signature(data, sig):
    if len(sig) != 64:
        raise Failure('update.sig is not 64 bytes.')
    der = encode_dss_signature(int.from_bytes(sig[:32], 'big'),
                               int.from_bytes(sig[32:], 'big'))
    try:
        header_key().verify(der, data, ec.ECDSA(hashes.SHA256()))
    except Exception as e:  # pylint: disable=broad-except
        raise Failure('update.sig does not match the app\'s key '
                      f'({KEY_HEADER.name}).') from e


# ---- the release's files --------------------------------------------------

def release_sums(tag):
    text = get(url_of(tag, 'SHA256SUMS.txt')).decode('ascii')
    sums = {}
    for line in text.splitlines():
        if line.strip():
            digest, name = line.split(None, 1)
            sums[name.strip()] = digest
    return sums


def asset(tag, name, want, folders):
    """The release's file, from a folder that has it whole or downloaded
    into build/3ds/update/<tag>/assets."""
    store = OUT / 'update' / tag / 'assets'
    for folder in [*folders, OUT / 'offline', store]:
        path = Path(folder) / name
        if path.is_file() and sha256(path) == want:
            return path
    print(f'downloading {name}')
    store.mkdir(parents=True, exist_ok=True)
    path = store / name
    path.write_bytes(get(url_of(tag, name)))
    if sha256(path) != want:
        raise Failure(f'{name} does not match the release\'s SHA256SUMS.txt.')
    return path


def card_list(zpath, folder):
    """A card zip's files, as the listing's lines, with the save file."""
    lines, total = [], 0
    with open(zpath, 'rb') as raw, zipfile.ZipFile(zpath) as z:
        for e in z.infolist():
            if e.is_dir():
                continue
            if not e.filename.startswith(folder + '/'):
                raise Failure(f'{zpath.name}: {e.filename} is outside '
                              f'{folder}/.')
            if e.compress_type not in (zipfile.ZIP_STORED,
                                       zipfile.ZIP_DEFLATED):
                raise Failure(f'{zpath.name}: {e.filename} is packed in a '
                              'way the 3DS cannot unpack.')
            if ' ' in e.filename or '\n' in e.filename:
                raise Failure(f'{zpath.name}: {e.filename} has a space.')
            raw.seek(e.header_offset)
            head = raw.read(30)
            if head[:4] != b'PK\3\4':
                raise Failure(f'{zpath.name}: no local header for '
                              f'{e.filename}.')
            name_len, extra_len = struct.unpack('<HH', head[26:30])
            start = e.header_offset + 30 + name_len + extra_len
            h = hashlib.sha256()
            with z.open(e) as f:
                while block := f.read(1 << 20):
                    h.update(block)
            lines.append(f'{h.hexdigest()} {e.file_size} {start} '
                         f'{e.compress_size} {e.compress_type} '
                         f'{e.filename}\n')
            total += e.file_size
    return lines, total


def save_version(zpath, folder):
    with zipfile.ZipFile(zpath) as z:
        try:
            return z.read(f'{folder}/save.version').decode('ascii').strip()
        except KeyError:
            return '1'


def release_notes(tag, path):
    if path:
        return Path(path).read_text(encoding='utf-8').strip()
    try:
        return subprocess.run(
            ['gh', 'release', 'view', tag, '-R', REPO, '--json', 'body',
             '-q', '.body'], capture_output=True, text=True,
            encoding='utf-8', check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ''


def do_make(a):
    number = release_number(a.tag)
    key = load_key()
    sums = release_sums(a.tag)
    out = OUT / 'update' / a.tag
    out.mkdir(parents=True, exist_ok=True)
    manifest = {'format': FORMAT, 'channel': CHANNELS[a.channel],
                'release': a.tag, 'number': number, 'data': a.data,
                'notes': release_notes(a.tag, a.notes), 'apps': {},
                'cards': {}}
    for folder, name in CARDS.items():
        if name not in sums:
            continue
        zpath = asset(a.tag, name, sums[name], a.assets)
        print(f'listing {name}')
        lines, total = card_list(zpath, folder)
        text = (f'{LIST_MAGIC} 1 {folder} {len(lines)}\n' +
                ''.join(lines)).encode('utf-8')
        list_name = f'{folder}-{a.tag}.txt'
        (out / list_name).write_bytes(text)
        manifest['cards'][folder] = {
            'zip': url_of(a.tag, name), 'zip_size': zpath.stat().st_size,
            'list': url_of(CHANNELS[a.channel], list_name),
            'list_size': len(text),
            'list_sha256': hashlib.sha256(text).hexdigest(),
            'files': len(lines), 'bytes': total,
            'save': f'{folder}/xi.sqlite',
            'save_version': save_version(zpath, folder)}
    for kind, (name, card) in APPS.items():
        if name not in sums:
            print(f'{a.tag} has no {name}: left out')
            continue
        path = asset(a.tag, name, sums[name], a.assets)
        if card and card not in manifest['cards']:
            raise Failure(f'{name} plays {card}, which {a.tag} lacks.')
        manifest['apps'][kind] = {'url': url_of(a.tag, name),
                                  'size': path.stat().st_size,
                                  'sha256': sums[name], 'card': card}
    data = (json.dumps(manifest, indent=1, ensure_ascii=False) +
            '\n').encode('utf-8')
    (out / 'update.json').write_bytes(data)
    (out / 'update.sig').write_bytes(sign(key, data))
    verify(out)
    print(f'{out}: release {a.tag} ({number}), '
          f"{len(manifest['apps'])} apps, {len(manifest['cards'])} cards")


# ---- checking and publishing ----------------------------------------------

def verify(out):
    """What the 3DS checks: the signature, then each listing's hash."""
    data = (out / 'update.json').read_bytes()
    check_signature(data, (out / 'update.sig').read_bytes())
    manifest = json.loads(data)
    if manifest.get('format') != FORMAT:
        raise Failure('update.json is of another format.')
    for folder, card in manifest['cards'].items():
        text = (out / card['list'].rsplit('/', 1)[1]).read_bytes()
        if hashlib.sha256(text).hexdigest() != card['list_sha256']:
            raise Failure(f'{folder}\'s listing does not match update.json.')
        head = text.split(b'\n', 1)[0].decode('ascii').split()
        if head[:3] != [LIST_MAGIC, '1', folder] or \
                int(head[3]) != card['files']:
            raise Failure(f'{folder}\'s listing has a wrong first line.')
    return manifest


def do_verify(a):
    manifest = verify(Path(a.dir))
    print(f"signed and whole: {manifest['release']} "
          f"for {manifest['channel']}")


def do_publish(a):
    out = Path(a.dir)
    manifest = verify(out)
    tag = manifest['channel']
    files = [out / 'update.json', out / 'update.sig'] + [
        out / c['list'].rsplit('/', 1)[1]
        for c in manifest['cards'].values()]
    have = subprocess.run(['gh', 'release', 'view', tag, '-R', REPO],
                          capture_output=True, check=False).returncode == 0
    if not have:
        subprocess.run(
            ['gh', 'release', 'create', tag, '-R', REPO, '--prerelease',
             '--title', f'3DS update channel ({tag})', '--notes',
             'What the 3DS app reads to update itself '
             '(tools/update3ds.py). Not a release to download.'],
            check=True)
    subprocess.run(['gh', 'release', 'upload', tag, '-R', REPO,
                    '--clobber', *map(str, files)], check=True)
    print(f"published {manifest['release']} to {tag}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    sub = ap.add_subparsers(dest='what', required=True)
    sub.add_parser('key', help='make the signing key, once')
    mk = sub.add_parser('make', help="a release's channel files")
    mk.add_argument('tag', help='the release, as 3ds-v0.8.1')
    mk.add_argument('--channel', choices=CHANNELS, default='testing')
    mk.add_argument('--notes', help='a text file of notes (default: the '
                    "release's own)")
    mk.add_argument('--data', type=int, default=data_format(),
                    help='the data format the app needs (default: '
                    'XI_DATA_FORMAT in platforms/3ds/data_format.h)')
    mk.add_argument('--assets', action='append', default=[],
                    metavar='DIR', help="a folder with the release's files")
    vf = sub.add_parser('verify', help='check made channel files')
    vf.add_argument('dir')
    pb = sub.add_parser('publish', help="upload to the channel's release")
    pb.add_argument('dir')
    a = ap.parse_args()
    try:
        {'key': do_key, 'make': do_make, 'verify': do_verify,
         'publish': do_publish}[a.what](a)
    except Failure as e:
        sys.exit(str(e))


if __name__ == '__main__':
    main()

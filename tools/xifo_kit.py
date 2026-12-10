"""What the 3DS tools read from an XI: Forever Offline kit.

forever_offline_server.py and setup_3ds.py --kit share these, so the
sign-in code and the card's profile always agree with the kit.

  py -3.12 tools/xifo_kit.py qr --kit <folder> --out <code.png>
                                [--address <a>] [--set <name>]

writes the 3DS's sign-in code for the kit's account (game_user and
game_pass in its config.json) as a picture, for the kit's launcher. It
needs the qrcode package. The code holds the password as plain text.
"""
import argparse
import json
import os
import re
import socket

DEFAULT_KIT = r'D:\Games\XI Forever Offline'
# The server names the loader version it wants when another one signs in,
# and the 3DS then uses that one (platforms/3ds/net/xinet_lobby.c), so
# this is only the first try.
LOADER = '3.0.0'
FALLBACK_VERSION = '30261102_0'
MENU_PORT = 54290
SERVER_NAME = 'XI Forever Offline'
THEME = os.path.join('assets', 'press', 'default.mp3')


def load_kit(kit):
    """(config.json's settings, MariaDB's folder, MariaDB's port)."""
    with open(os.path.join(kit, 'config.json'), encoding='utf-8') as f:
        cfg = json.load(f)
    mdb = cfg.get('mariadb_dir') or os.path.join(kit, 'mariadb')
    port = int(cfg.get('db_port') or 3306)
    return cfg, mdb, port


def client_version(cfg):
    """The CLIENT_VER the kit's login server wants. The world's own
    settings come before the defaults, as the server reads them."""
    server = cfg.get('server_dir') or ''
    for path in (os.path.join(server, 'settings', 'login.lua'),
                 os.path.join(server, 'settings', 'default', 'login.lua')):
        try:
            with open(path, encoding='utf-8', errors='replace') as f:
                m = re.search(r"CLIENT_VER\s*=\s*['\"]([0-9_]+)['\"]",
                              f.read())
        except OSError:
            continue
        if m:
            return m.group(1)
    return FALLBACK_VERSION


def theme_song(kit):
    """The kit's title song, or None."""
    path = os.path.join(kit, THEME)
    return path if os.path.isfile(path) else None


def lan_address():
    """The address Windows would send from to reach the internet. A UDP
    socket only picks the route, and nothing is sent."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect(('192.0.2.1', 9))
        return s.getsockname()[0]


def sign_in_line(address, user, password, data_set='',
                 version=FALLBACK_VERSION):
    """What the 3DS's Scan QR code reads. The password comes last, so it
    may hold a "|". data_set names the card's set of this game build's
    files (setup_3ds.py --set), and is empty for the main one."""
    return '|'.join(('XI3DS2', SERVER_NAME, address, version, LOADER,
                     data_set, user, password))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('what', choices=['qr'])
    ap.add_argument('--kit', default=DEFAULT_KIT)
    ap.add_argument('--out', required=True, help='the PNG to write')
    ap.add_argument('--address', help="the PC's address (default: its LAN "
                    'address)')
    ap.add_argument('--set', default='', help="the card's data set")
    a = ap.parse_args()
    import qrcode  # pylint: disable=import-outside-toplevel
    cfg, _, _ = load_kit(a.kit)
    line = sign_in_line(a.address or lan_address(), cfg.get('game_user', ''),
                        cfg.get('game_pass', ''), a.set, client_version(cfg))
    qrcode.make(line, box_size=8, border=2).save(a.out)
    print(line.rsplit('|', 1)[0])


if __name__ == '__main__':
    main()

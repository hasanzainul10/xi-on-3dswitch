"""What the 3DS tools read from an XI: Forever Offline kit.

forever_offline_server.py and setup_3ds.py --kit share these, so the
sign-in code and the card's profile always agree with the kit.

  py -3.12 tools/xifo_kit.py qr --kit <folder> --out <code.png>
                                [--address <a>] [--set <name>]
                                [--account <login>]

writes the 3DS's sign-in code for one of the kit's accounts as a
picture, for the kit's launcher. The account is the main one (game_user
and game_pass in its config.json) unless --account names another one
the kit keeps a password for. It needs the qrcode package. The code
holds the password as plain text.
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
# The kit's accounts that it keeps a password for: the main one, the
# dualbox window's and the GM's.
ACCOUNT_KEYS = (('game_user', 'game_pass'), ('game_user2', 'game_pass2'),
                ('game_user_gm', 'game_pass_gm'))
LABEL_SIZE = 31  # struct net_profile's label, less its end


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
                 version=FALLBACK_VERSION, label=SERVER_NAME):
    """What the 3DS's Scan QR code reads. The password comes last, so it
    may hold a "|". data_set names the card's set of this game build's
    files (setup_3ds.py --set), and is empty for the main one. label
    names the profile the 3DS makes from it."""
    return '|'.join(('XI3DS2', label[:LABEL_SIZE], address, version,
                     LOADER, data_set, user, password))


def accounts(cfg):
    """The kit's accounts with a password, as (login, password), the main
    one first."""
    found = []
    for user_key, pass_key in ACCOUNT_KEYS:
        login, password = cfg.get(user_key, ''), cfg.get(pass_key, '')
        if login and password and login.lower() not in (
                f[0].lower() for f in found):
            found.append((login, password))
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('what', choices=['qr'])
    ap.add_argument('--kit', default=DEFAULT_KIT)
    ap.add_argument('--out', required=True, help='the PNG to write')
    ap.add_argument('--address', help="the PC's address (default: its LAN "
                    'address)')
    ap.add_argument('--set', default='', help="the card's data set")
    ap.add_argument('--account', help='the login to sign in with (default: '
                    'the main account)')
    a = ap.parse_args()
    import qrcode  # pylint: disable=import-outside-toplevel
    cfg, _, _ = load_kit(a.kit)
    known = accounts(cfg)
    if a.account:
        known = [k for k in known if k[0].lower() == a.account.lower()]
    if not known:
        who = a.account or 'its main account'
        raise SystemExit(f'The launcher keeps no password for {who}.')
    user, password = known[0]
    label = SERVER_NAME
    if user.lower() != cfg.get('game_user', '').lower():
        label = 'XIFO ' + user
    line = sign_in_line(a.address or lan_address(), user, password, a.set,
                        client_version(cfg), label)
    qrcode.make(line, box_size=8, border=2).save(a.out)
    print(line.rsplit('|', 1)[0])


if __name__ == '__main__':
    main()

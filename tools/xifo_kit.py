"""What the 3DS tools read from an XI: Forever Offline kit.

forever_offline_server.py and setup_3ds.py --kit share these, so the
sign-in code and the card's profile always agree with the kit.
"""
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

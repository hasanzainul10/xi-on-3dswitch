"""Builds for the New 3DS (devkitARM, libctru): the replay benchmark.

The benchmark times captured calls to game functions on the console
(tests/bench/README.md). Built binaries hold translated game code: they
go to your own console only, never anywhere else.

  py -3.12 tools/build_3ds.py translate      generated/3ds-all
  py -3.12 tools/build_3ds.py bench <caps>   build/3ds/xibench.3dsx
  py -3.12 tools/build_3ds.py bench-pc       build/3ds/replay_pc.exe
  py -3.12 tools/build_3ds.py zone [pack] [chars] [char]
                                             build/3ds/xizone.3dsx
  py -3.12 tools/build_3ds.py cia [offline]  build/3ds/xizone.cia, with
                                             the offline server if asked
  py -3.12 tools/build_3ds.py cia offline-fo build/3ds/xizone_offline_fo.cia
  py -3.12 tools/build_3ds.py cia offline-fo178
                                     build/3ds/xizone_offline_fo178.cia
  py -3.12 tools/build_3ds.py net            build/3ds/xinet.3dsx
  py -3.12 tools/build_3ds.py net-test       build/3ds/xinet_test.exe
  py -3.12 tools/build_3ds.py deploy <ip>    send it over 3dslink

devkitPro is found at DEVKITPRO or D:/msys64/opt/devkitpro, and the PC
benchmark is built with mingw64's gcc beside it.

The zone viewer reads its first zone from sdmc:/3ds/xizone/zone.xz3 when
it is built without a pack.

A CIA with offline play links the offline server
(platforms/3ds/net/local.h) from build/3ds/xilocal: xilocal.h, lib/ and
link.txt, made by the xi3ds-lsb fork's 3ds/export_xilocal.py. That server
is GPL-3, so such a CIA is too. It plays offline only with the server's
card folder, and it has 8 MB less linear memory than a CIA without.

offline-fo links the XI: Forever Offline server instead, from
build/3ds/xilocal-fo (export_xilocal.py of the xi3ds-lsb fork's
3ds/fo-lite branch). It is a title of its own, with its card folder
sdmc:/3ds/xiserver-fo, and its offline profile plays the xifo data set.
offline-fo178 is the same title in the New 3DS's 178 MB mode, with a
larger heap. It is a test title with an ID of its own. The console reads
files more slowly in that mode.

The .cia needs makerom and bannertool, taken from XI_MAKEROM and
XI_BANNERTOOL, or downloaded once into build/3ds/tools.
"""
import concurrent.futures
import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
DKP = os.environ.get('DEVKITPRO', 'D:/msys64/opt/devkitpro')
ARM = os.path.join(DKP, 'devkitARM', 'bin', 'arm-none-eabi-')
TOOLS = os.path.join(DKP, 'tools', 'bin')
CTRU = os.path.join(DKP, 'libctru')
MINGW = os.environ.get('XI_MINGW', 'D:/msys64/mingw64/bin')
GEN = 'generated/3ds-all'
OUT = os.path.join(ROOT, 'build', '3ds')

ARCH = ['-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp',
        '-mtp=soft', '-marm']
COMMON = ['-O2', '-g', '-ffunction-sections', '-fno-strict-aliasing',
          '-DRT_GUEST_WINDOW', '-I' + os.path.join(ROOT, 'runtime'),
          '-I' + os.path.join(ROOT, 'runtime', 'portable'),
          '-I' + os.path.join(ROOT, 'generated'),
          '-I' + os.path.join(ROOT, 'tests', 'bench')]
# the translation reads the window's base into a local (guest.h)
GEN_FLAGS = ['-DRT_LOCAL_BASE', '-w', '-I' + os.path.join(ROOT, GEN)]
# ours: the GCC bug tools/build_switch.py works around is in this one too
OWN = ['-fno-tree-pta', '-D__3DS__', '-I' + os.path.join(CTRU, 'include')]


def run(args, env=None):
    args = [str(a) for a in args]
    line = ' '.join(args)
    print('> ' + (line if len(line) < 200 else line[:200] + ' ...'),
          flush=True)
    subprocess.run(args, check=True, cwd=ROOT, env=env)


def translate():
    """The game translated for the 3DS: the Switch's fast forms and DIV32."""
    import build  # pylint: disable=import-outside-toplevel
    os.environ['XI_TRANSLATE_FAST'] = '1'
    os.environ['XI_DIV32'] = '1'
    build.write_build_h()
    build.recomp(GEN, ['--all'])


def compile_all(cc, jobs, objdir):
    """Compiles (source, flags) pairs into objdir, the stale ones only:
    older than their source, or than any header they may take in (a
    struct's size changed in one header must reach every object)."""
    os.makedirs(objdir, exist_ok=True)
    headers = max(os.path.getmtime(h) for h in
                  glob.glob(os.path.join(ROOT, 'platforms', '3ds', '*.h')) +
                  glob.glob(os.path.join(ROOT, 'platforms', '3ds', 'net',
                                         '*.h')) +
                  glob.glob(os.path.join(ROOT, 'host', 'ui', '*.h')) +
                  [os.path.join(ROOT, 'runtime', 'guest.h')])

    def one(job):
        src, flags = job
        obj = os.path.join(objdir, os.path.basename(src)[:-2] + '.o')
        if (os.path.exists(obj) and
                os.path.getmtime(obj) > os.path.getmtime(src) and
                os.path.getmtime(obj) > headers):
            return obj
        subprocess.run([cc] + flags + ['-c', src, '-o', obj], check=True,
                       cwd=ROOT)
        return obj

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as ex:
        return list(ex.map(one, jobs))


def game_sources():
    gen = os.path.join(ROOT, GEN)
    if not os.path.isdir(gen):
        raise SystemExit(f'{GEN} is missing: run "build_3ds.py translate"')
    return [os.path.join(GEN, f) for f in sorted(os.listdir(gen))
            if f.endswith('.c')]


def bench(caps):
    """The benchmark .3dsx, with the captures in caps/ in its RomFS."""
    cc = ARM + 'gcc'
    flags = ARCH + COMMON
    jobs = [(s, flags + GEN_FLAGS) for s in game_sources()]
    jobs += [(s, flags + OWN) for s in (
        'runtime/runtime.c', 'tests/bench/replay.c',
        'platforms/3ds/bench_main.c')]
    objs = compile_all(cc, jobs, os.path.join(OUT, 'obj'))
    elf = os.path.join(OUT, 'xibench.elf')
    run([cc, '-specs=3dsx.specs', '-g'] + ARCH + objs +
        ['-L' + os.path.join(CTRU, 'lib'), '-lctru', '-lm', '-o', elf])
    romfs = os.path.join(OUT, 'romfs')
    shutil.rmtree(romfs, ignore_errors=True)
    os.makedirs(os.path.join(romfs, 'caps'))
    n = 0
    for f in sorted(os.listdir(caps)):
        if f.endswith('.cap'):
            shutil.copy(os.path.join(caps, f), os.path.join(romfs, 'caps'))
            n += 1
    smdh = os.path.join(OUT, 'xibench.smdh')
    run([os.path.join(TOOLS, 'smdhtool'), '--create', 'XI replay bench',
         'Times game code from captures', 'xi-on-anything',
         os.path.join(CTRU, 'default_icon.png'), smdh])
    out = os.path.join(OUT, 'xibench.3dsx')
    run([os.path.join(TOOLS, '3dsxtool'), elf, out, '--smdh=' + smdh,
         '--romfs=' + romfs])
    print(f'built {out} with {n} captures')


def bench_pc():
    """The benchmark on this PC, with the same translation (mingw gcc)."""
    cc = os.path.join(MINGW, 'gcc')
    env = dict(os.environ, PATH=MINGW + os.pathsep + os.environ['PATH'])
    flags = COMMON + ['-march=x86-64-v2']
    jobs = [(s, flags + GEN_FLAGS) for s in game_sources()]
    jobs += [(s, flags) for s in ('runtime/runtime.c', 'tests/bench/replay.c',
                                  'tests/bench/main_pc.c')]
    os.environ['PATH'] = env['PATH']
    objs = compile_all(cc, jobs, os.path.join(OUT, 'obj-pc'))
    out = os.path.join(OUT, 'replay_pc.exe')
    run([cc] + objs + ['-lm', '-o', out], env=env)
    print(f'built {out}')


def build_id():
    """The commit the build is made from, for its log and launcher entry,
    the release it follows, for the update check, and a C file naming
    both. The file is written only when they change, so compile_all()
    remakes it alone. A source archive has no .git, and names its commit
    and release in BUILD_ID (tools/release_3ds_src.py): git there would
    name the folder around it, as a kit's. XI3DS_RELEASE in the
    environment names another release, to test updating from it."""
    commit, release = 'unknown', ''
    if os.path.exists(os.path.join(ROOT, '.git')):
        try:
            commit = subprocess.run(['git', 'describe', '--always', '--dirty',
                                     '--exclude=*'],
                                    cwd=ROOT, capture_output=True, text=True,
                                    check=True).stdout.strip()
            release = subprocess.run(['git', 'describe', '--tags',
                                      '--abbrev=0', '--match', '3ds-v*'],
                                     cwd=ROOT, capture_output=True,
                                     text=True).stdout.strip()
        except (OSError, subprocess.CalledProcessError):
            pass
    else:
        try:
            with open(os.path.join(ROOT, 'BUILD_ID'), encoding='ascii') as f:
                words = f.read().split()
            commit = words[0] if words else commit
            release = words[1] if len(words) > 1 else ''
        except OSError:
            pass
    release = os.environ.get('XI3DS_RELEASE', release)
    src = os.path.join(OUT, 'build_id.c')
    text = (f'const char xi_build_id[] = "{commit}";\n'
            f'const char xi_release[] = "{release}";\n')
    os.makedirs(OUT, exist_ok=True)
    if os.path.exists(src):
        with open(src, encoding='ascii') as f:
            if f.read() == text:
                return commit, src
    with open(src, 'w', encoding='ascii') as f:
        f.write(text)
    return commit, src


# what an offline-fo build changes: the server it links, its card folder,
# the offline profile and the title. Its server is built for size, and the
# heap takes what that saves. Heap, linear heap and the 25 MB program must
# fit in the 124 MB a New 3DS app gets, or the app stops at its start.
FO = {'lib': 'xilocal-fo', 'name': 'xizone_offline_fo',
      'flags': ['-DLOCAL_DIR="sdmc:/3ds/xiserver-fo"',
                '-DLOCAL_SERVER="local-fo"',
                '-DLOCAL_LABEL="Forever Offline (this 3DS)"',
                '-DLOCAL_SET="xifo"', '-DLOCAL_FO',
                '-DLOCAL_HEAP_MB=74u', '-DLOCAL_LINEAR_MB=25u',
                '-DGEO_RESERVE_MB=4u', '-DKIND_FLOOR_MB=6u'],
      'title': 'XI on Anything FO', 'id': '0xF3DB2', 'mode': '124MB',
      'other': ['-DOTHER_SERVER="local"', '-DOTHER_ID=0xF3DB1u',
                '-DOTHER_PLAY="Play LSB offline"',
                '-DOTHER_APP="XI on Anything"']}

# the FO title in the 178 MB mode. The kernel gives an app 96 MB of heap at
# most and the app stops at its start if it asks for more, so the rest of
# the mode's memory is linear. Azahar does not enforce that limit.
FO178 = dict(FO, name='xizone_offline_fo178', title='XI on Anything FO 178',
             id='0xF3DB3', mode='178MB',
             flags=[f.replace('=74u', '=95u').replace('=25u', '=56u')
                    for f in FO['flags']])
FO_TITLES = {'fo': FO, 'fo178': FO178}

# the other offline title, which each offline build can start: its offline
# profile's server name, its title and the names it is shown by
LSB_OTHER = ['-DOTHER_SERVER="local-fo"', '-DOTHER_ID=0xF3DB2u',
             '-DOTHER_PLAY="Play Forever Offline"',
             '-DOTHER_APP="XI on Anything FO"']


def zone(pack=None, chars=None, char=None, offline=False):
    """The zone viewer .3dsx, with its packs in the RomFS.

    pack (if given) is from tools/zone3ds.py, chars (if given) from
    tools/chars3ds.py, char (if given, an animated character) from
    tools/char3ds.py. Returns the ELF and the RomFS folder, for cia().
    offline links the offline server, with the heap it needs; 'fo' and
    'fo178' link the XI: Forever Offline one.
    """
    fo = FO_TITLES.get(offline)
    cc = ARM + 'gcc'
    lib, inc = net_tls()
    flags = ARCH + ['-O2', '-g', '-Wall'] + OWN + (
        fo['flags'] if fo else [])
    main_flags = flags + (['-DXI_LOCAL_SERVER'] +
                          (fo['other'] if fo else LSB_OTHER)
                          if offline else [])
    net_flags = flags + inc + [f.replace('"', '') for f in TLS_3DS]
    quirc_flags = ARCH + ['-O2', '-g'] + OWN
    commit, id_src = build_id()
    objs = compile_all(cc, [(id_src, flags),
                            ('platforms/3ds/zone_main.c',
                             main_flags + inc +
                             [f.replace('"', '') for f in TLS_3DS]),
                            ('platforms/3ds/chars.c', flags),
                            ('platforms/3ds/anim.c', flags),
                            ('platforms/3ds/gear.c', flags),
                            ('platforms/3ds/normals.c', flags),
                            ('platforms/3ds/shadows.c', flags),
                            ('platforms/3ds/homepoint.c', flags),
                            ('platforms/3ds/event.c', flags),
                            ('platforms/3ds/charcopy.c', flags),
                            ('platforms/3ds/collide.c', flags),
                            ('platforms/3ds/sky.c', flags),
                            ('platforms/3ds/skydome.c', flags),
                            ('platforms/3ds/audio.c', flags),
                            ('platforms/3ds/ui.c', flags),
                            ('platforms/3ds/tags.c', flags),
                            ('platforms/3ds/kb.c', flags),
                            ('platforms/3ds/hotbar.c', flags),
                            ('platforms/3ds/iolock.c', flags),
                            ('platforms/3ds/perf.c', flags),
                            ('platforms/3ds/chronicle.c', flags),
                            ('platforms/3ds/progress.c', flags),
                            ('platforms/3ds/menus.c', flags),
                            ('platforms/3ds/walk.c', flags),
                            ('platforms/3ds/emote.c', net_flags),
                            ('platforms/3ds/fish.c', flags),
                            ('platforms/3ds/logchan.c', flags),
                            ('platforms/3ds/tabslots.c', flags),
                            ('platforms/3ds/qrscan.c', flags),
                            ('platforms/3ds/strip.c', flags),
                            ('platforms/3ds/notice.c', net_flags),
                            ('platforms/3ds/ship.c', flags),
                            ('platforms/3ds/way.c', flags),
                            ('platforms/3ds/waygrid.c', flags),
                            ('platforms/3ds/datadir.c', flags),
                            ('host/ui/datui.c', flags)] +
                       [('third_party/quirc/' + s, quirc_flags) for s in
                        ('decode.c', 'identify.c', 'quirc.c',
                         'version_db.c')] +
                       [('third_party/qrcodegen/qrcodegen.c', quirc_flags)] +
                       [(s, net_flags) for s in NET + NET_3DS],
                       os.path.join(OUT, 'obj-zone-offline-' + offline
                                    if fo else
                                    'obj-zone-offline' if offline
                                    else 'obj-zone'))
    name = (fo['name'] if fo else
            'xizone_offline' if offline else 'xizone')
    elf = os.path.join(OUT, name + '.elf')
    # the offline server is C++: g++ brings its runtime
    link = ARM + ('g++' if offline else 'gcc')
    run([link, '-specs=3dsx.specs', '-g'] + ARCH + objs +
        (local_link(fo['lib'] if fo else 'xilocal')
         if offline else []) +
        [lib, '-L' + os.path.join(CTRU, 'lib'), '-lcitro2d', '-lcitro3d',
         '-lctru', '-lm', '-o', elf])
    romfs = os.path.join(OUT, 'romfs-zone')
    shutil.rmtree(romfs, ignore_errors=True)
    os.makedirs(romfs)
    run([os.path.join(TOOLS, 'picasso'), '-o',
         os.path.join(romfs, 'zone.shbin'), 'platforms/3ds/zone.v.pica'])
    run([os.path.join(TOOLS, 'picasso'), '-o',
         os.path.join(romfs, 'chars.shbin'), 'platforms/3ds/chars.v.pica'])
    # the sign-in pages' art: XI on Anything's crystal, the XIFO emblem
    run([os.path.join(TOOLS, 'tex3ds'), '-f', 'rgba4', '-z', 'none', '-o',
         os.path.join(romfs, 'art.t3x'), 'platforms/3ds/art.png'])
    if pack:
        shutil.copy(pack, os.path.join(romfs, 'zone.xz3'))
    if chars:
        shutil.copy(chars, os.path.join(romfs, 'chars.xc3'))
    if char:
        shutil.copy(char, os.path.join(romfs, 'char.xc3'))
    smdh = os.path.join(OUT, name + '.smdh')
    run([os.path.join(TOOLS, 'smdhtool'), '--create',
         fo['title'] if fo else 'XI on Anything',
         'Build ' + commit, 'xi-on-anything',
         ICON_FO if fo else ICON, smdh])
    out = os.path.join(OUT, name + '.3dsx')
    run([os.path.join(TOOLS, '3dsxtool'), elf, out, '--smdh=' + smdh,
         '--romfs=' + romfs])
    print(f'built {out}')
    return elf, romfs, commit


ICON = os.path.join(ROOT, 'platforms', '3ds', 'icon.png')
# XI: Forever Offline's own icon, from its launcher, for the FO title
ICON_FO = os.path.join(ROOT, 'platforms', '3ds', 'icon_fo.png')
BANNER = os.path.join(ROOT, 'platforms', '3ds', 'banner.png')
TOOL_DIR = os.path.join(OUT, 'tools')
MAKEROM = ('https://github.com/3DSGuy/Project_CTR/releases/download/'
           'makerom-v0.19.0/makerom-v0.19.0-win_x86_64.zip', 'makerom.exe')
BANNERTOOL = ('https://github.com/diasurgical/bannertool/releases/download/'
              '1.2.0/bannertool.zip', 'windows-x86_64/bannertool.exe')


def fetch_tool(env, source):
    """A tool's path: env's, or the one from its release zip, downloaded
    once into build/3ds/tools."""
    if os.environ.get(env):
        return os.environ[env]
    url, member = source
    exe = os.path.join(TOOL_DIR, os.path.basename(member))
    if os.path.exists(exe):
        return exe
    import io  # pylint: disable=import-outside-toplevel
    import urllib.request  # pylint: disable=import-outside-toplevel
    import zipfile  # pylint: disable=import-outside-toplevel
    if sys.platform != 'win32':
        raise SystemExit(f'set {env} to the tool on this system')
    print(f'downloading {url}', flush=True)
    req = urllib.request.Request(url, headers={'User-Agent': 'xi-on-anything'})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read()
    os.makedirs(TOOL_DIR, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(data)) as z, open(exe, 'wb') as f:
        f.write(z.read(member))
    return exe


def silence(path, seconds=1.0, rate=22050):
    """A silent WAV for the banner, which must have a sound."""
    import wave  # pylint: disable=import-outside-toplevel
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(int(seconds * rate) * 2))


def cia(offline=False):
    """The zone viewer as an installable title: build/3ds/xizone.cia.
    It is the .3dsx's ELF and RomFS, with more memory on a New 3DS
    (platforms/3ds/xizone.rsf). offline links the offline server into the
    same title; 'fo' makes build/3ds/xizone_offline_fo.cia, a title of
    its own with the XI: Forever Offline server, and 'fo178' its 178 MB
    test title."""
    elf, romfs, commit = zone(offline=offline)
    fo = FO_TITLES.get(offline)
    rsf = os.path.join(ROOT, 'platforms', '3ds', 'xizone.rsf')
    makerom = fetch_tool('XI_MAKEROM', MAKEROM)
    bannertool = fetch_tool('XI_BANNERTOOL', BANNERTOOL)
    wav = os.path.join(OUT, 'banner.wav')
    silence(wav)
    bnr = os.path.join(OUT, 'xizone.bnr')
    icn = os.path.join(OUT, 'xizone.icn')
    run([bannertool, 'makebanner', '-i', BANNER, '-a', wav, '-o', bnr])
    run([bannertool, 'makesmdh', '-s',
         fo['title'] if fo else 'XI on Anything',
         '-l', 'FINAL FANTASY XI for the New 3DS. Build ' + commit,
         '-p', 'xi-on-anything', '-i', ICON_FO if fo else ICON, '-o', icn])
    out = os.path.join(OUT, fo['name'] + '.cia' if fo else 'xizone.cia')
    run([makerom, '-f', 'cia', '-o', out, '-target', 't', '-elf', elf,
         '-rsf', rsf, '-DAPP_UNIQUE_ID=' + (fo['id'] if fo else '0xF3DB1'),
         '-DAPP_MODE_EXT=' + (fo['mode'] if fo else '124MB'),
         '-icon', icn, '-banner', bnr, '-DAPP_ROMFS=' + romfs])
    print(f'built {out}')


NET = ['platforms/3ds/net/xinet_crypto.c', 'platforms/3ds/net/xinet_sock.c',
       'platforms/3ds/net/xinet_lobby.c', 'platforms/3ds/net/xinet_zone.c',
       'platforms/3ds/net/xinet_search.c', 'platforms/3ds/net/json.c']


def mbedtls(cc, ar, out_dir, cflags):
    """mbedtls (third_party/mbedtls) compiled by cc into out_dir, through
    thirdparty.py, which takes its compiler from the environment; the
    flags that code including its headers needs."""
    env = dict(os.environ, XI_CC=cc.replace('\\', '/'),
               XI_AR=ar.replace('\\', '/'), XI_TP_DIR=out_dir,
               XI_TP_CFLAGS=' '.join(cflags),
               PATH=MINGW + os.pathsep + os.environ['PATH'])
    run([sys.executable, os.path.join(ROOT, 'tools', 'thirdparty.py'),
         'mbedtls'], env=env)
    import thirdparty  # pylint: disable=import-outside-toplevel
    return (os.path.join(out_dir, 'mbedtls.a'), thirdparty.flags('mbedtls'))


def net_test():
    """The 3DS client's network code on this PC (mingw gcc), to try it
    against a server: build/3ds/xinet_test.exe (platforms/3ds/net)."""
    cc = os.path.join(MINGW, 'gcc')
    env = dict(os.environ, PATH=MINGW + os.pathsep + os.environ['PATH'])
    lib, inc = mbedtls(cc, os.path.join(MINGW, 'ar'),
                       os.path.join(OUT, 'pc', 'third_party'), [])
    flags = ['-O2', '-g', '-Wall'] + inc
    out = os.path.join(OUT, 'xinet_test.exe')
    run([cc] + flags + NET + ['platforms/3ds/net/xinet_test.c', lib,
                              '-lws2_32', '-lbcrypt', '-o', out], env=env)
    print(f'built {out}')


# mbedtls' time and entropy on the 3DS (platforms/3ds/net/mbedtls_config.h),
# for it and for the code that includes its headers
NET_DIR = os.path.join(ROOT, 'platforms', '3ds', 'net').replace('\\', '/')
TLS_3DS = ['-I' + NET_DIR,
           '-DTF_PSA_CRYPTO_USER_CONFIG_FILE="<mbedtls_config.h>"',
           '-DMBEDTLS_USER_CONFIG_FILE="<mbedtls_config.h>"']


# the network client's parts that are the 3DS's own
NET_3DS = ['platforms/3ds/net/tls_3ds.c', 'platforms/3ds/net/account.c',
           'platforms/3ds/net/session.c', 'platforms/3ds/net/xifo.c',
           'platforms/3ds/net/local.c', 'platforms/3ds/net/https.c',
           'platforms/3ds/net/update.c', 'platforms/3ds/net/card.c',
           'platforms/3ds/net/inflate.c']

def local_link(folder):
    """The offline server's archives and linker flags, from link.txt in
    build/3ds/folder."""
    local = os.path.join(OUT, folder)
    with open(os.path.join(local, 'link.txt'), encoding='utf-8') as f:
        items = [line.strip() for line in f if line.strip()]
    # local.c refers to the server weakly, which pulls nothing from an
    # archive: -u does
    return ([f'-Wl,-u,{f}' for f in ('xi_local_dialogue', 'xi_local_start',
                                     'xi_local_state', 'xi_local_status')] +
            [i if i.startswith('-') else os.path.join(local, i)
             for i in items])


def net_tls():
    """mbedtls for the 3DS, and the flags that code including it needs."""
    return mbedtls(ARM + 'gcc', ARM + 'ar', os.path.join(OUT, 'third_party'),
                   ARCH + ['-D__3DS__', '-ffunction-sections',
                           '-I' + os.path.join(CTRU, 'include')
                           .replace('\\', '/')] + TLS_3DS)


def net():
    """The network client on the 3DS: build/3ds/xinet.3dsx
    (platforms/3ds/net/net_main.c)."""
    cc = ARM + 'gcc'
    lib, inc = net_tls()
    flags = ARCH + ['-O2', '-g', '-Wall'] + OWN + inc + [
        f.replace('"', '') for f in TLS_3DS]
    objs = compile_all(cc, [(s, flags) for s in NET + NET_3DS + [
        'platforms/3ds/net/net_main.c']], os.path.join(OUT, 'obj-net'))
    elf = os.path.join(OUT, 'xinet.elf')
    run([cc, '-specs=3dsx.specs', '-g'] + ARCH + objs + [
        lib, '-L' + os.path.join(CTRU, 'lib'), '-lctru', '-lm', '-o', elf])
    smdh = os.path.join(OUT, 'xinet.smdh')
    run([os.path.join(TOOLS, 'smdhtool'), '--create', 'XI network client',
         'Signs in to a LandSandBoat server', 'xi-on-anything',
         os.path.join(CTRU, 'default_icon.png'), smdh])
    out = os.path.join(OUT, 'xinet.3dsx')
    run([os.path.join(TOOLS, '3dsxtool'), elf, out, '--smdh=' + smdh])
    print(f'built {out}')


def deploy(ip):
    """Sends the .3dsx to the Homebrew Launcher (press Y there first)."""
    run([os.path.join(TOOLS, '3dslink'), '-a', ip,
         os.path.join(OUT, 'xibench.3dsx')])


def main():
    what = sys.argv[1] if len(sys.argv) > 1 else ''
    if what == 'translate':
        translate()
    elif what == 'bench' and len(sys.argv) > 2:
        bench(sys.argv[2])
    elif what == 'bench-pc':
        bench_pc()
    elif what == 'zone':
        zone(*sys.argv[2:5])
    elif what == 'cia':
        arg = sys.argv[2:3]
        cia(offline={'offline-fo': 'fo', 'offline-fo178': 'fo178'}.get(
            arg[0] if arg else '', arg == ['offline']))
    elif what == 'net':
        net()
    elif what == 'net-test':
        net_test()
    elif what == 'deploy' and len(sys.argv) > 2:
        deploy(sys.argv[2])
    else:
        raise SystemExit(__doc__)


if __name__ == '__main__':
    main()

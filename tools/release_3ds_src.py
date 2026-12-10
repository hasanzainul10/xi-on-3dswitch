"""Make the source archive a launcher installs to build the 3DS client.

  py -3.12 tools/release_3ds_src.py <tag> [--out dist]

The archive holds the repository at HEAD under xi3ds/ (changes not
committed stay out), and BUILD_ID with the commit, so the app names its
build without a .git folder. Beside it goes SHA256SUMS.txt, which the XI: Forever Offline launcher checks the
download against. It holds no game file and no built app: the launcher
builds both on the player's PC.
"""
import argparse
import hashlib
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def git(*args):
    return subprocess.run(['git', *args], cwd=ROOT, capture_output=True,
                          text=True, check=True).stdout.strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('tag', help='the release, as 3ds-v0.4')
    ap.add_argument('--out', default=str(ROOT / 'dist'))
    a = ap.parse_args()
    commit = git('describe', '--always', '--exclude=*')
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    name = f'xi-3ds-src-{a.tag}.zip'
    git('archive', '--format=zip', '--prefix=xi3ds/',
        f'--add-virtual-file=xi3ds/BUILD_ID:{commit}\n',
        '-o', str(out / name), 'HEAD')
    digest = hashlib.sha256((out / name).read_bytes()).hexdigest()
    (out / 'SHA256SUMS.txt').write_text(f'{digest}  {name}\n',
                                        encoding='ascii')
    print(f'{out / name} ({commit})\n{digest}')


if __name__ == '__main__':
    main()

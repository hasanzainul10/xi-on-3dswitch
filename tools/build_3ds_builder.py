"""Compile the 3DS builder for players without the Forever Offline launcher.

  py -3.12 tools/build_3ds_builder.py      writes build/3ds/XI3DS-Builder.exe

platforms/3ds/builder/builder.cs is compiled with the C# compiler that
comes with Windows (.NET Framework 4.8), so the exe needs nothing
installed. Its icon is the 3DS app's. tools/release_3ds_src.py --with
attaches it to a release.
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, 'platforms', '3ds', 'builder', 'builder.cs')
ICON = os.path.join(ROOT, 'platforms', '3ds', 'icon.png')
OUT = os.path.join(ROOT, 'build', '3ds')
CSC = os.path.join(os.environ.get('WINDIR', r'C:\Windows'), 'Microsoft.NET',
                   'Framework64', 'v4.0.30319', 'csc.exe')
REFERENCES = ('System.IO.Compression.dll',
              'System.IO.Compression.FileSystem.dll',
              'System.Web.Extensions.dll')


def icon(path):
    """The 3DS app's icon as a Windows .ico."""
    from PIL import Image  # pylint: disable=import-outside-toplevel
    Image.open(ICON).convert('RGBA').save(
        path, sizes=[(16, 16), (32, 32), (48, 48)])
    return path


def main():
    if not os.path.exists(CSC):
        sys.exit(f'No C# compiler at {CSC}: it comes with .NET Framework 4.')
    os.makedirs(OUT, exist_ok=True)
    exe = os.path.join(OUT, 'XI3DS-Builder.exe')
    cmd = [CSC, '/nologo', '/target:exe', '/optimize+', '/out:' + exe,
           '/win32icon:' + icon(os.path.join(OUT, 'builder.ico'))]
    cmd += ['/reference:' + r for r in REFERENCES]
    subprocess.run(cmd + [SOURCE], check=True)
    print(exe)


if __name__ == '__main__':
    main()

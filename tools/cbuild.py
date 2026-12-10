"""Builds a tool's C helper as a shared library and loads it.

tools/<name>.c is built once into build/<name> with $CC, or gcc or cc on
the PATH, and built again when the source is newer. Without a compiler
and without a built library, load() gives None and the tool runs its
Python.
"""
import ctypes
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
_LOADED = {}


def built_path(name):
    """Where name's library goes."""
    return os.path.join(HERE, '..', 'build', name,
                        name + ('.dll' if sys.platform == 'win32' else '.so'))


def load(name):
    """tools/<name>.c as a ctypes library, or None."""
    if name in _LOADED:
        return _LOADED[name]
    source = os.path.join(HERE, name + '.c')
    built = built_path(name)
    lib = None
    try:
        if (not os.path.exists(built) or
                os.path.getmtime(built) < os.path.getmtime(source)):
            cc = (os.environ.get('CC') or shutil.which('gcc') or
                  shutil.which('cc'))
            if cc:
                os.makedirs(os.path.dirname(built), exist_ok=True)
                # no fused multiply-adds: the sums must round as numpy's
                subprocess.run([cc, '-O2', '-ffp-contract=off', '-shared',
                                '-fPIC', '-o', built, source], check=True,
                               capture_output=True)
        if os.path.exists(built):
            lib = ctypes.CDLL(os.path.abspath(built))
    except (OSError, subprocess.CalledProcessError):
        lib = None
    _LOADED[name] = lib
    return lib

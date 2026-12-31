"""How many worker processes the free memory holds.

A tool that runs one process per CPU can run out of memory on a PC
with many threads and little RAM. On Windows a process fails once the
commit limit is reached, even with RAM free, so that is what is read
there.
"""
import ctypes
import os
import sys

# left for the rest of the PC
RESERVE_MB = 2048


def free_mb():
    """Memory a new process can still take, in MB: on Windows the
    commit left, elsewhere the free RAM. None when it cannot be told.
    """
    if sys.platform == 'win32':
        # pylint: disable-next=too-few-public-methods
        class Status(ctypes.Structure):
            _fields_ = ([('length', ctypes.c_ulong),
                         ('load', ctypes.c_ulong)] +
                        [(name, ctypes.c_ulonglong) for name in (
                            'total_phys', 'free_phys', 'total_commit',
                            'free_commit', 'total_virtual',
                            'free_virtual', 'free_extended')])
        st = Status()
        st.length = ctypes.sizeof(Status)
        if not ctypes.windll.kernel32.GlobalMemoryStatusEx(
                ctypes.byref(st)):
            return None
        return st.free_commit >> 20
    try:
        return (os.sysconf('SC_AVPHYS_PAGES') *
                os.sysconf('SC_PAGE_SIZE')) >> 20
    except (ValueError, OSError, AttributeError):
        return None


def jobs(worker_mb, cpus=None):
    """Workers to run: up to cpus (default the CPU threads), as many as
    hold worker_mb each in the free memory, and at least one."""
    cpus = cpus or os.cpu_count() or 1
    free = free_mb()
    if free is None:
        return cpus
    return max(1, min(cpus, (free - RESERVE_MB) // worker_mb))

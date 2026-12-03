"""The C compiler the lifter's tools use, on every platform. GPL-3.0-or-later.

Windows: clang 9 from LLVM_ROOT (default deps/llvm), objects named *.obj, programs *.exe (unchanged from before the
port). macOS and Linux: the system clang (LLVM_ROOT/bin/clang if LLVM_ROOT is set, else $CC if it is clang, else clang on
PATH), objects *.o, compiled for the machine's own CPU (arm64 on Apple Silicon, x86-64 or arm64 on Linux).
"""
import os
import shutil
import signal
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WINDOWS = os.name == 'nt'
MACOS = sys.platform == 'darwin'
OBJ = '.obj' if WINDOWS else '.o'
EXE = '.exe' if WINDOWS else ''
# a shared library of ours: strikers_game.dll / libstrikers_game.dylib / libstrikers_game.so
SHLIB_PREFIX, SHLIB = ('', '.dll') if WINDOWS else ('lib', '.dylib' if MACOS else '.so')


def shlib(name):
    return SHLIB_PREFIX + name + SHLIB


def llvm_tool(name):
    root = os.environ.get('LLVM_ROOT')
    if WINDOWS:
        return os.path.join(root or os.path.join(REPO, 'deps', 'llvm'), 'bin', name + '.exe')
    if root:
        return os.path.join(root, 'bin', name)
    if name == 'clang' and os.path.basename(os.environ.get('CC', '')).startswith('clang'):
        return shutil.which(os.environ['CC']) or os.environ['CC']
    if name == 'clang++' and os.path.basename(os.environ.get('CXX', '')).startswith('clang'):
        return shutil.which(os.environ['CXX']) or os.environ['CXX']
    return shutil.which(name) or name


def clang():
    return llvm_tool('clang')


def lifted_flags():
    """Target flags for lifted code besides the optimisation level. The game library is position independent on
    POSIX (a shared object); its symbols are hidden but for game_bind / game_eh_bind (marked in game_shim.c)."""
    if WINDOWS:
        return []
    return ['-fPIC', '-fvisibility=hidden']


def kill(process):
    """Stop a compiler that ran over its time limit, with its children."""
    if WINDOWS:
        subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
        return
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except OSError:
        process.kill()


def popen_group():
    """Popen keyword arguments that put a child in its own process group (so kill() reaches the compiler's children)."""
    return {} if WINDOWS else {'start_new_session': True}

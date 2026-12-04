# SPDX-License-Identifier: GPL-3.0-or-later
# Adapted from smo-recomp tools/lifter/linkcheck.py.
"""Link every object of the lifted main with stubs of the runtime interface only, into build/obj/main_linkcheck.dll.

    python tools/lifter/linkcheck.py

Succeeds only if the linker resolves every symbol: each f_<addr> the lifted code calls must be defined by the
lifted code (an unresolved one is a function the lifter referenced but did not produce). Then loads the library and
checks that fn_table includes each listed function. The library is a check artefact, never run as the game.
"""
import ctypes
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import target as T  # noqa: E402
sys.path.insert(0, HERE)
from recomp import BASE  # noqa: E402
import toolchain as TC  # noqa: E402
OBJ = T.build('obj', 'main')
GEN = T.build('lift', 'main')
CLANG = TC.clang()
FUNCS = T.build('functions', 'main_functions.tsv')


class FnEntry(ctypes.Structure):
    _fields_ = [('address', ctypes.c_uint64), ('function', ctypes.c_void_p)]


def main():
    objs = sorted(os.path.join(OBJ, n) for n in os.listdir(OBJ) if n.endswith(TC.OBJ))
    rsp = os.path.join(OBJ, '_linkcheck.rsp')
    with open(rsp, 'w') as f:
        f.write('\n'.join('"%s"' % o.replace('\\', '/') for o in objs))
    dll = T.build('obj', TC.shlib('main_linkcheck') if not TC.WINDOWS else 'main_linkcheck.dll')
    t = time.time()
    r = subprocess.run([CLANG, '-shared', '-O1', '-w', '-I', os.path.join(REPO, 'runtime', 'core'), '-I', GEN,
                        os.path.join(HERE, 'linkcheck_stub.c'), '@' + rsp, '-o', dll]
                       + ([] if TC.WINDOWS or TC.MACOS else ['-fPIC', '-Wl,-z,defs', '-lm']), capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    unresolved = [l for l in out.split('\n') if 'unresolved' in l.lower() or (not TC.WINDOWS and 'undefined' in l.lower())]
    print('link: %d objects, exit %d, %.0fs, %d unresolved-symbol lines' % (len(objs), r.returncode, time.time() - t,
                                                                            len(unresolved)))
    if r.returncode:
        print(out[-3000:])
        sys.exit(1)
    lib = ctypes.WinDLL(dll) if TC.WINDOWS else ctypes.CDLL(dll)
    lib.linkcheck_count.restype = ctypes.c_int
    lib.linkcheck_table.restype = ctypes.POINTER(FnEntry)
    n = lib.linkcheck_count()
    entries = lib.linkcheck_table()[:n]
    addresses = {entry.address for entry in entries if entry.function}
    with open(FUNCS, encoding='utf-8') as functions:
        next(functions)
        listed = {BASE + int(line.split('\t', 1)[0], 16) for line in functions}
    missing = listed - addresses
    print(f'fn_table entries: {n}   listed functions: {len(listed)}   missing: {len(missing)}')
    print('dll size: %.0f MB' % (os.path.getsize(dll) / 2 ** 20))
    sys.exit(0 if not missing and len(addresses) == n else 1)


if __name__ == '__main__':
    main()

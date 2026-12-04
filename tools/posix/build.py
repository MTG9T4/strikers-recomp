#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Link the runnable program on macOS and Linux (the counterpart of tools/lifter/build_exe.py on Windows).

    python3 tools/posix/build.py [--force] [--debug] [--jobs N] [--no-game-check]
    python3 tools/posix/build.py --stub-game [--only-compile]   # no game files needed: see below
    python3 tools/posix/build.py --smoke                         # toolchain + SDL3 + Vulkan + bundle check

What it makes, from build/obj/main/*.o (tools/lifter/build_main.py), build/gen/* (gen_tables.py, sdklift.py) and the
dependencies of tools/posix/build_deps.sh (deps/macos or deps/linux, or $STRIKERS_DEPS):
  libstrikers_game.{dylib,so}    the lifted game code + runtime/core/game_shim_eh.c, a shared library as on Windows
                                 (strikers_game.dll): the host relinks in seconds; only game_bind / game_eh_bind are
                                 exported (the lifted objects are compiled with -fvisibility=hidden)
  libstrikers_glslang.{dylib,so} runtime/gfx/vk_glslang_shim.cpp + static glslang, loaded at run time; checked by
                                 compiling a test shader through it
  strikers                       the host runtime (runtime_sources.json host_sources minus posix_exclude), clang -O2
  macOS: build/bin/Strikers.app  Contents/MacOS/strikers_native (+ the Strikers launcher, the bundle's executable), every
                                 library in Contents/Frameworks (game, glslang shim, SDL3, libvulkan, MoltenVK, libopus,
                                 FFmpeg when built), the MoltenVK ICD in Contents/Resources/vulkan/icd.d, rpaths set,
                                 ad-hoc code signed (codesign -s -).
  Linux: build/bin/strikers      with the libraries beside it (rpath $ORIGIN); the system's Vulkan loader and driver.

Libraries the runtime opens by name at run time (LoadLibraryA("x.dll") -> libx.dylib / libx.so next to the program,
runtime/core/plat_posix.h) are also linked into Contents/MacOS on macOS (symbolic links into Contents/Frameworks).

--stub-game builds everything against stand-in generated files (empty function table, fake image.h) into
build/stub/: it proves the host compiles and links and the bundle is assembled and signed, without game files. The
result cannot run the game. --only-compile stops after compiling the host files (a compile check of the runtime).
--debug: -O0 -g host (the lifted code keeps build_main.py's level).
"""
import argparse
import concurrent.futures
import glob
import json
import os
import plistlib
import shutil
import shlex
import subprocess
import sys
import time
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, 'tools'))
sys.path.insert(0, os.path.join(REPO, 'tools', 'lifter'))
sys.path.insert(0, os.path.join(REPO, 'tools', 'audit'))
import target as T  # noqa: E402
import toolchain as TC  # noqa: E402

if TC.WINDOWS:
    raise SystemExit('Windows: python tools/lifter/build_exe.py')
import build_exe as BE  # noqa: E402  (network_fingerprint, embed_fsr_sources, EMPTY_RESUME: shared with Windows)

MACOS = TC.MACOS
MANIFEST = json.load(open(T.runtime('', 'runtime_sources.json')))
POSIX = MANIFEST['posix']
DEPS = os.environ.get('STRIKERS_DEPS') or os.path.join(REPO, 'deps', 'macos' if MACOS else 'linux')
PREFIX = os.path.join(DEPS, 'prefix')
IMGUI = os.path.join(DEPS, 'src', 'imgui')
MOLTENVK = os.path.join(DEPS, 'src', 'MoltenVK', 'MoltenVK', 'MoltenVK', 'dynamic', 'dylib', 'macOS')
LIFT = T.build('lift', 'main')
OBJ_GAME = T.build('obj', 'main')
CLANG, CLANGXX = TC.llvm_tool('clang'), TC.llvm_tool('clang++')
APP_NAME, BUNDLE_ID = 'Strikers', 'io.github.strikers-recomp'
# the program inside the bundle; not 'strikers', which on a case-insensitive disk is the launcher 'Strikers'
BUNDLE_EXE = 'strikers_native'
MIN_MACOS = '13.0'


def rel(p):
    """A manifest path; deps/imgui/... is the imgui source of the POSIX deps folder."""
    if p.startswith('deps/imgui/'):
        return os.path.join(IMGUI, *p.split('/')[2:])
    return os.path.join(REPO, *p.split('/'))


def run(cmd, cwd=None):
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=cwd)
    return r.returncode, r.stdout + r.stderr


def newer(out, inputs):
    return not os.path.exists(out) or os.path.getmtime(out) < max([os.path.getmtime(p) for p in inputs] or [0])


def copy_newer(src, dst):
    """Copy when the source is newer (a copy that install_name_tool / codesign then changes stays newer)."""
    if not os.path.exists(dst) or os.path.getmtime(dst) < os.path.getmtime(src):
        if os.path.lexists(dst):
            os.remove(dst)
        shutil.copy2(src, dst)
        os.chmod(dst, 0o755)
        os.utime(dst)
        return True
    return False


def pkg_config(*args):
    if not shutil.which('pkg-config'):
        return None
    r = subprocess.run(['pkg-config'] + list(args), capture_output=True, text=True)
    return r.stdout.split() if r.returncode == 0 else None


def lib_flags(name, pc, header):
    """(cflags, ldflags) of a dependency: the deps prefix when it has it, else pkg-config (Linux distro packages)."""
    if os.path.exists(os.path.join(PREFIX, 'include', header)):
        return ['-I' + os.path.join(PREFIX, 'include')], ['-L' + os.path.join(PREFIX, 'lib')]
    cflags, libs = pkg_config('--cflags', pc), pkg_config('--libs', pc)
    if cflags is None:
        raise SystemExit('%s not found in %s nor by pkg-config (%s): run tools/posix/build_deps.sh' % (name, PREFIX, pc))
    return cflags, [l for l in libs if not l.startswith('-l')]


class Build:
    def __init__(self, a):
        self.a = a
        self.stub = a.stub_game
        base = T.build('stub') if self.stub else T.BUILD
        self.gen = os.path.join(base, 'gen') if self.stub else T.build('gen')
        self.host_gen = T.build('host-gen')
        self.bin = os.path.join(base, 'bin')
        self.objdir = os.path.join(base, 'obj', 'host-posix', 'debug' if a.debug else 'opt')
        self.game_lib = os.path.join(self.bin, TC.shlib('strikers_game'))
        self.glslang_lib = os.path.join(self.bin, TC.shlib('strikers_glslang'))
        self.exe = os.path.join(self.bin, POSIX['products']['host'])
        sdl_c, sdl_l = lib_flags('SDL3', 'sdl3', 'SDL3/SDL.h')
        vk_c, _ = lib_flags('Vulkan headers', 'vulkan', 'vulkan/vulkan.h')
        self.dep_cflags = sdl_c + vk_c + ['-I' + IMGUI]
        self.sdl_ldflags = sdl_l
        ff = os.environ.get('STRIKERS_FFMPEG_PREFIX')
        prefixes = [ff] if ff else [PREFIX, os.path.join(DEPS, 'ffmpeg')]
        self.ffmpeg = next((path for path in prefixes if os.path.isdir(os.path.join(path, 'include', 'libavcodec'))), None)
        self.ffmpeg_libs = []
        if self.ffmpeg:
            self.dep_cflags += ['-I' + os.path.join(self.ffmpeg, 'include')]
            self.ffmpeg_libs = ['-L' + os.path.join(self.ffmpeg, 'lib')] + ['-l' + lib for lib in POSIX['libraries']['ffmpeg']]
        elif not MACOS and not ff:
            packages = ['lib' + lib for lib in POSIX['libraries']['ffmpeg']]
            flags = pkg_config('--cflags', *packages)
            libs = pkg_config('--libs', *packages)
            if flags is not None and libs:
                self.dep_cflags += flags
                self.ffmpeg_libs = libs
        if not self.ffmpeg_libs:
            raise SystemExit('FFmpeg development libraries are required: run tools/posix/build_deps.sh')
        self.dep_cflags.append('-DSTRIKERS_ENABLE_FFMPEG=1')
        png_flags = pkg_config('--cflags', 'libpng')
        if png_flags and not os.path.exists(os.path.join(PREFIX, 'include', 'png.h')):
            self.dep_cflags += png_flags

    # ---- stand-in generated files (--stub-game)
    def write_stub_gen(self):
        os.makedirs(self.gen, exist_ok=True)
        syms = ['malloc', 'free', 'calloc', 'realloc', 'aligned_alloc', 'nninitStartup', 'nnMain', '_ZdlPv']
        files = {
            'image.h': '\n'.join(['/* STAND-IN written by tools/posix/build.py --stub-game: not a game build */',
                                  '#ifndef STRIKERS_IMAGE_H', '#define STRIKERS_IMAGE_H', '#define GAME_VERSION "stub"',
                                  '#define SDK_VERSION 0x0d030000u', '#define GAME_ELF_DEFAULT "../dump/update/elf/main.elf"',
                                  '#define GAME_BUILD_ID "stub"']
                                 + ['#define %s 0x1000ULL' % n for n in (
                                     'GUEST_FILE_IMAGE', 'GUEST_IMAGE_SIZE', 'GUEST_RO_END', 'GUEST_RELA', 'GUEST_RELASZ',
                                     'GUEST_JMPREL', 'GUEST_PLTRELSZ', 'GUEST_DYNSYM', 'GUEST_DYNSTR',
                                     'GUEST_INIT_ARRAY_SIZE', 'GUEST_TEXT_SIZE', 'SDK_IMAGE_SIZE_GEN', 'SDK_TEXT_SIZE_GEN')]
                                 + ['#define GUEST_INIT_ARRAY (GUEST_BASE + 0x1000ULL)']
                                 + ['#define GAME_SYM_%s (GUEST_BASE + 0x1000ULL)' % s for s in syms] + ['#endif', '']),
            'sdklift_install.h': 'static const char *const sdk_install_names[] = { 0 };\n',
            'sdkdata.c': '#include "hostrt.h"\nconst SdkData sdk_data[] = { { 0, 0, 0 } };\nconst int sdk_data_count = 0;\n',
            'sdklift_gen.c': ('#include "runtime.h"\n#include "sdklift.h"\n'
                              'const char *const sdk_host_names[] = { 0 };\nconst int sdk_host_name_count = 0;\n'
                              'const SdkFn sdk_fns[] = { {0, 0, 0} };\nconst int sdk_fn_count = 0;\n'
                              'const uint64_t sdk_ctors[] = { 0 };\nconst int sdk_ctor_count = 0;\n'),
            'stub_game.c': ('/* STAND-IN game: an empty function table */\n#include "runtime.h"\n'
                            'const FnEntry fn_table[1] = { { 0, 0 } };\nconst int fn_table_count = 0;\n'
                            'const DynSym dyn_syms[1] = { { 0, 0, 0 } };\nconst int dyn_sym_count = 0;\n'),
        }
        for name, text in files.items():
            path = os.path.join(self.gen, name)
            if not os.path.exists(path) or open(path).read() != text:
                open(path, 'w').write(text)

    # ---- the game library
    def link_game(self):
        if self.stub:
            objs = [os.path.join(self.gen, 'stub_game.c')]
        else:
            objs = sorted(glob.glob(os.path.join(OBJ_GAME, '*' + TC.OBJ)))
            if not objs:
                raise SystemExit('no objects in %s: run tools/lifter/build_main.py first' % OBJ_GAME)
        resume = os.path.join(LIFT, 'eh_resume.c')
        if self.stub or not os.path.exists(resume):
            os.makedirs(self.host_gen, exist_ok=True)
            resume = os.path.join(self.host_gen, 'eh_resume_empty.c')
            if not os.path.exists(resume) or open(resume).read() != BE.EMPTY_RESUME:
                open(resume, 'w').write(BE.EMPTY_RESUME)
        shims = [rel(s) for s in MANIFEST['game_dll_sources'] + MANIFEST['game_dll_includes']]
        if not self.a.force and not newer(self.game_lib, objs + shims + [resume, __file__]):
            print('game library up to date: %s' % self.game_lib)
            return 0
        rsp = os.path.join(self.bin, 'strikers_game.rsp')
        with open(rsp, 'w') as f:
            f.write('\n'.join('"%s"' % o for o in objs))
        cmd = [CLANG, '-shared', '-O1', '-w', '-fPIC', '-fvisibility=hidden', '-ffp-contract=off'] + T.runtime_includes()
        cmd += ['-I', LIFT, '-I', self.gen] + [rel(s) for s in MANIFEST['game_dll_sources']] + [resume, '@' + rsp, '-o', self.game_lib]
        if MACOS:
            cmd += ['-Wl,-install_name,@rpath/' + os.path.basename(self.game_lib), '-mmacosx-version-min=' + MIN_MACOS]
        else:
            cmd += ['-Wl,-soname,' + os.path.basename(self.game_lib), '-Wl,-z,defs', '-Wl,-Bsymbolic', '-lm']
        t0 = time.time()
        code, out = run(cmd)
        if code:
            print(out[-4000:])
            return 1
        print('linked %s: %.0f MB in %.0fs' % (self.game_lib, os.path.getsize(self.game_lib) / 2 ** 20, time.time() - t0))
        return 0

    # ---- the host
    def host_sources(self):
        skip = set(POSIX['exclude'])
        sources = [s for s in MANIFEST['host_sources'] if s not in skip]
        gen = [os.path.join(self.gen, os.path.basename(s)) for s in MANIFEST['generated_host_sources']]
        return [rel(s) for s in sources] + gen + [rel(s) for s in POSIX.get('extra_host_sources', [])]

    def host_flags(self):
        includes = [os.path.join(T.RUNTIME, d) for d in sorted(os.listdir(T.RUNTIME)) if os.path.isdir(os.path.join(T.RUNTIME, d))]
        includes += [self.host_gen, self.gen, LIFT]
        opt = ['-O0', '-g'] if self.a.debug else ['-O2', '-g']
        flags = ['-c'] + opt + ['-fno-strict-aliasing', '-ffp-contract=off', '-fno-common', '-pthread',
                                '-Wno-everything', '-Werror=implicit-function-declaration', '-Werror=int-conversion',
                                '-Werror=incompatible-pointer-types']
        if MACOS:
            flags.append('-mmacosx-version-min=' + MIN_MACOS)
        else:
            flags += ['-fPIC', '-D_GNU_SOURCE']
        flags += ['-D' + d for d in MANIFEST['host_defines']]
        return flags + ['-I' + p for p in includes] + self.dep_cflags

    def compile_host(self):
        BE.network_fingerprint()
        BE.embed_fsr_sources()
        os.makedirs(self.objdir, exist_ok=True)
        deps = (glob.glob(os.path.join(T.RUNTIME, '**', '*.h'), recursive=True) +
                glob.glob(os.path.join(T.RUNTIME, '**', '*.inc'), recursive=True) +
                glob.glob(os.path.join(self.host_gen, '*.h')) + glob.glob(os.path.join(self.gen, '*.h')) +
                [rel(p) for p in MANIFEST['included_fragments']] + [os.path.abspath(__file__)])
        flags = self.host_flags()
        config = Path(self.objdir) / 'compile-options.json'
        options = json.dumps([CLANG, CLANGXX, flags, self.ffmpeg_libs])
        if not config.exists() or config.read_text() != options:
            config.write_text(options)
        deps.append(str(config))
        objs, jobs = [], []
        for src in self.host_sources():
            name = os.path.relpath(src, REPO if src.startswith(REPO) else DEPS).replace(os.sep, '_').rsplit('.', 1)[0]
            obj = os.path.join(self.objdir, name + '.o')
            objs.append(obj)
            if not os.path.exists(src):
                jobs.append((src, None))
                continue
            if self.a.force or newer(obj, [src] + deps):
                cxx = src.endswith(('.cpp', '.mm'))
                cmd = [CLANGXX if cxx else CLANG] + flags + (['-std=c++17'] if cxx else ['-std=gnu11']) + [src, '-o', obj]
                if os.path.basename(src) in BE.LIFTED_HOST:     # translated CPU code: build_exe.py's clang flags
                    cmd = [CLANG, '-c', '-O2', '-w', '-fno-strict-aliasing', '-ffp-contract=off'] + \
                          (['-mmacosx-version-min=' + MIN_MACOS] if MACOS else ['-fPIC']) + \
                          T.runtime_includes() + ['-I', self.host_gen, '-I', self.gen, src, '-o', obj]
                jobs.append((src, cmd))
        t0 = time.time()
        failed = []
        with concurrent.futures.ThreadPoolExecutor(self.a.jobs) as pool:
            results = pool.map(lambda j: (1, 'source file missing') if j[1] is None else run(j[1]), jobs)
            for (src, _), (code, out) in zip(jobs, results):
                if code:
                    failed.append(os.path.relpath(src, REPO))
                    errors = [l for l in out.splitlines() if 'error' in l][:12]
                    print('FAILED %s\n  %s' % (os.path.relpath(src, REPO), '\n  '.join(errors) or out[-1500:]))
        print('host files: %d compiled, %d failed (%.0fs, %d jobs)' % (len(jobs), len(failed), time.time() - t0, self.a.jobs))
        if failed:
            print('failed: ' + ' '.join(failed))
        return objs, len(failed)

    def link_host(self, objs):
        inputs = objs + [self.game_lib]
        if not self.a.force and not newer(self.exe, inputs):
            print('program up to date: %s' % self.exe)
            return 0
        libs = self.sdl_ldflags + ['-L' + self.bin, '-lstrikers_game', '-lSDL3'] + ['-l' + l for l in POSIX['libraries']['common']]
        if MACOS:
            libs += sum((['-framework', f] for f in POSIX['libraries']['macos_frameworks']), [])
            libs += ['-Wl,-rpath,@executable_path/../Frameworks', '-Wl,-rpath,@executable_path',
                     '-mmacosx-version-min=' + MIN_MACOS, '-Wl,-headerpad_max_install_names']
        else:
            libs += ['-l' + l for l in POSIX['libraries']['linux']] + ["-Wl,-rpath,$ORIGIN", '-Wl,--enable-new-dtags']
        libs += self.ffmpeg_libs
        code, out = run([CLANGXX, '-pthread', '-o', self.exe] + objs + libs)
        if code:
            print(out[-8000:])
            return 1
        print('linked %s (%.1f MB)' % (self.exe, os.path.getsize(self.exe) / 2 ** 20))
        return 0

    # ---- the shader compiler library
    def build_glslang(self):
        src = rel(MANIFEST['shader_dll_sources'][0])
        if os.path.exists(os.path.join(PREFIX, 'include', 'glslang', 'Include', 'glslang_c_interface.h')):
            libdir = os.path.join(PREFIX, 'lib')
            libs = [os.path.join(libdir, 'lib%s.a' % l) for l in POSIX['shader_libraries']
                    if os.path.exists(os.path.join(libdir, 'lib%s.a' % l))]
            cflags = ['-I' + os.path.join(PREFIX, 'include')]
        else:                                         # Linux distro glslang (glslang-dev / glslang-devel)
            cflags = pkg_config('--cflags', 'glslang') or []
            libs = (pkg_config('--libs', 'glslang') or ['-lglslang']) + ['-lglslang-default-resource-limits']
            spirv = pkg_config('--libs', 'SPIRV-Tools')
            if spirv:
                libs = ['-Wl,--start-group'] + libs + spirv + ['-Wl,--end-group']
        if self.a.force or newer(self.glslang_lib, [src]):
            if not MACOS and libs and libs[0].endswith('.a'):
                libs = ['-Wl,--start-group'] + libs + ['-Wl,--end-group']
            cmd = [CLANGXX, '-shared', '-fPIC', '-O2', '-std=c++17', '-fvisibility=hidden'] + cflags + [src, '-o', self.glslang_lib] + libs
            # only strikers_glsl_to_spirv / strikers_spirv_free are exported, not glslang's own symbols
            cmd += (['-Wl,-install_name,@rpath/' + os.path.basename(self.glslang_lib), '-mmacosx-version-min=' + MIN_MACOS,
                     '-Wl,-exported_symbol,_strikers_*']
                    if MACOS else ['-Wl,-z,defs', '-Wl,--exclude-libs,ALL', '-pthread'])
            code, out = run(cmd)
            if code:
                print(out[-4000:])
                return 1
        import ctypes
        lib = ctypes.CDLL(self.glslang_lib)
        words, count, log = ctypes.POINTER(ctypes.c_uint32)(), ctypes.c_size_t(), ctypes.create_string_buffer(4096)
        ok = lib.strikers_glsl_to_spirv(0, b'#version 460\nvoid main() { gl_Position = vec4(float(gl_VertexIndex), 0.0, 0.0, 1.0); }\n',
                                        ctypes.byref(words), ctypes.byref(count), log, 4096)
        magic = words[0] if ok and count.value else 0
        print('shader library: %s, test vertex shader -> %d SPIR-V words %s%s'
              % (self.glslang_lib, count.value, 'OK' if magic == 0x07230203 else 'FAILED',
                 (' log: ' + log.value.decode()) if log.value else ''))
        if ok:
            lib.strikers_spirv_free(words)
        return 0 if magic == 0x07230203 else 1

    # ---- libraries that go beside the program
    def runtime_libraries(self):
        """(path, name in the bundle / beside the program, also linked into Contents/MacOS) of every library the
        program needs at run time besides the system's."""
        out = [(self.game_lib, os.path.basename(self.game_lib), False),
               (self.glslang_lib, os.path.basename(self.glslang_lib), True)]
        lib = os.path.join(PREFIX, 'lib')
        names = (('libSDL3.0.dylib', False), ('libvulkan.1.dylib', True), ('libopus.0.dylib', True)) if MACOS else \
                (('libSDL3.so.0', False), ('libopus.so.0', True))
        for n, opened in names:
            p = os.path.join(lib, n)
            if os.path.exists(p):                       # built by build_deps.sh (else the system's, not bundled)
                out.append((os.path.realpath(p), n, opened))
        if MACOS:
            out.append((os.path.join(MOLTENVK, 'libMoltenVK.dylib'), 'libMoltenVK.dylib', False))
        if self.ffmpeg:
            for p in sorted(glob.glob(os.path.join(self.ffmpeg, 'lib', '*'))):
                n = os.path.basename(p)
                # the run-time names: libavcodec.61.dylib / libavcodec.so.61 (not the unversioned link names)
                if (MACOS and n.endswith('.dylib') and n.count('.') == 2) or (not MACOS and n.count('.so.') and n.count('.') == 2):
                    out.append((os.path.realpath(p), n, True))
        return out

    def package_linux(self):
        for path, name, _ in self.runtime_libraries():
            if os.path.dirname(path) != self.bin:
                copy_newer(path, os.path.join(self.bin, name))
        print('program: %s (libraries beside it, rpath $ORIGIN)' % self.exe)
        return 0

    def package_macos(self):
        app = os.path.join(self.bin, APP_NAME + '.app')
        contents = os.path.join(app, 'Contents')
        macos, fw, res = (os.path.join(contents, d) for d in ('MacOS', 'Frameworks', 'Resources'))
        icd = os.path.join(res, 'vulkan', 'icd.d')
        for d in (macos, fw, icd):
            os.makedirs(d, exist_ok=True)
        copy_newer(self.exe, os.path.join(macos, BUNDLE_EXE))
        for path, name, opened in self.runtime_libraries():
            dst = os.path.join(fw, name)
            if copy_newer(path, dst):
                subprocess.run(['install_name_tool', '-id', '@rpath/' + name, dst], capture_output=True)
                subprocess.run(['install_name_tool', '-add_rpath', '@loader_path', dst], capture_output=True)
            if opened:                                  # LoadLibraryA looks beside the program
                at = os.path.join(macos, name)
                if not os.path.islink(at):
                    if os.path.lexists(at):
                        os.remove(at)
                    os.symlink('../Frameworks/' + name, at)
        icd_src = json.load(open(os.path.join(MOLTENVK, 'MoltenVK_icd.json')))
        icd_src['ICD']['library_path'] = '../../../Frameworks/libMoltenVK.dylib'
        json.dump(icd_src, open(os.path.join(icd, 'MoltenVK_icd.json'), 'w'), indent=4)
        launcher = os.path.join(macos, APP_NAME)
        with open(launcher, 'w') as f:
            f.write(LAUNCHER.replace('@BUILD@', shlex.quote(os.path.dirname(self.bin))))
        os.chmod(launcher, 0o755)
        with open(os.path.join(contents, 'Info.plist'), 'wb') as f:
            plistlib.dump({
                'CFBundleName': 'Strikers Recomp', 'CFBundleDisplayName': 'Strikers Recomp',
                'CFBundleIdentifier': BUNDLE_ID, 'CFBundleExecutable': APP_NAME, 'CFBundlePackageType': 'APPL',
                'CFBundleVersion': '1', 'CFBundleShortVersionString': '1.0', 'CFBundleInfoDictionaryVersion': '6.0',
                'LSMinimumSystemVersion': MIN_MACOS, 'NSHighResolutionCapable': True,
                'LSApplicationCategoryType': 'public.app-category.games', 'GCSupportsControllerUserInteraction': True,
                'CFBundleIconFile': 'Strikers' if os.path.exists(os.path.join(res, 'Strikers.icns')) else '',
            }, f)
        self.app_icon(res)
        # ad-hoc signature: inner code first, then the bundle (Apple Silicon runs no unsigned arm64 code)
        for dylib in sorted(glob.glob(os.path.join(fw, '*.dylib'))):
            code, out = run(['codesign', '--force', '-s', '-', dylib])
            if code:
                print(out)
                return 1
        code, out = run(['codesign', '--force', '-s', '-', os.path.join(macos, BUNDLE_EXE)])
        if not code:
            code, out = run(['codesign', '--force', '-s', '-', app])
        if not code:
            code, out = run(['codesign', '--verify', '--strict', app])
        if code:
            print(out)
            return 1
        print('app: %s (ad-hoc signed, verified)' % app)
        return 0

    def app_icon(self, res):
        """The game's own icon (installer/game_art.py writes build/game-art/icon.png from the player's files)."""
        png = T.build('game-art', 'icon.png')
        icns = os.path.join(res, 'Strikers.icns')
        if not os.path.exists(png) or not newer(icns, [png]) or not shutil.which('iconutil'):
            return
        iconset = os.path.join(self.bin, 'Strikers.iconset')
        os.makedirs(iconset, exist_ok=True)
        for size in (16, 32, 128, 256, 512):
            for scale in (1, 2):
                name = 'icon_%dx%d%s.png' % (size, size, '@2x' if scale == 2 else '')
                subprocess.run(['sips', '-z', str(size * scale), str(size * scale), png, '--out',
                                os.path.join(iconset, name)], capture_output=True)
        subprocess.run(['iconutil', '-c', 'icns', iconset, '-o', icns], capture_output=True)
        shutil.rmtree(iconset, ignore_errors=True)


# The bundle's executable: runs the program in build/bin (the runtime's relative paths, ../cache, ../userdata, are
# Windows' build\bin layout) with the player's game data, wherever the app was opened from.
LAUNCHER = r'''#!/bin/bash
# Strikers.app launcher (tools/posix/build.py): the game runs in build/bin of the checkout that built it.
here=$(cd "$(dirname "$0")" && pwd)
build=$(cd "$here/../../../.." 2>/dev/null && pwd)
[ -f "$build/dump/update/elf/main.elf" ] || build=@BUILD@
[ -f "$build/dump/update/elf/main.elf" ] && cd "$build/bin" || { osascript -e 'display alert "Strikers Recomp" message "The build folder is missing: run scripts/setup.py again."'; exit 1; }
export STRIKERS_ROMFS=${STRIKERS_ROMFS:-$build/dump/update/romfs}
export STRIKERS_USERDATA=${STRIKERS_USERDATA:-$build/play-userdata}
mkdir -p "$STRIKERS_USERDATA"
log="$STRIKERS_USERDATA/last-game.log"
restart="$STRIKERS_USERDATA/restart-requested"
if [ -t 1 ]; then printf 'Log: %s\n' "$log"; fi
rm -f "$restart"
while :; do
    if [ -f "$log" ]; then mv -f "$log" "$STRIKERS_USERDATA/previous-game.log"; fi
    "$here/strikers_native" "$build/dump/update/elf/main.elf" "$@" >"$log" 2>&1 || exit "$?"
    if [ ! -f "$restart" ]; then break; fi
    rm -f "$restart"
done
'''


def smoke(b):
    """tests/smoke on macOS / Linux: host.c (SDL3 window + Vulkan instance through the bundled loader and MoltenVK)
    linked against lifted.c as libstrikers_game, packaged exactly like the game and run."""
    t = os.path.join(REPO, 'tests', 'smoke')
    if run([CLANG, '-shared', '-fPIC', '-O1', '-fvisibility=hidden', os.path.join(t, 'lifted.c'), '-o', b.game_lib]
           + (['-Wl,-install_name,@rpath/' + os.path.basename(b.game_lib)] if MACOS else []))[0]:
        return 1
    if b.build_glslang():
        return 1
    code, out = run([CLANG, '-O2', '-o', b.exe, os.path.join(t, 'host.c')] + b.dep_cflags + b.sdl_ldflags +
                    ['-L' + b.bin, '-lstrikers_game', '-lSDL3'] +
                    (['-Wl,-rpath,@executable_path/../Frameworks', '-Wl,-headerpad_max_install_names'] if MACOS else ['-Wl,-rpath,$ORIGIN']))
    if code:
        print(out)
        return 1
    if (b.package_macos() if MACOS else b.package_linux()):
        return 1
    exe = os.path.join(b.bin, APP_NAME + '.app', 'Contents', 'MacOS', BUNDLE_EXE) if MACOS else b.exe
    env = os.environ.copy()
    if MACOS:
        icd = os.path.join(b.bin, APP_NAME + '.app', 'Contents', 'Resources', 'vulkan', 'icd.d', 'MoltenVK_icd.json')
        env.setdefault('VK_DRIVER_FILES', icd)
        env.setdefault('SDL_VULKAN_LIBRARY', os.path.join(os.path.dirname(exe), 'libvulkan.1.dylib'))
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60, env=env)
    print(r.stdout + r.stderr)
    ok = r.returncode == 0 and 'lifted_add(40, 2) = 42' in r.stdout and 'gpu 0:' in r.stdout
    print('smoke test: %s' % ('OK' if ok else 'FAILED'))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--force', action='store_true')
    ap.add_argument('--debug', action='store_true')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--stub-game', action='store_true', help='stand-in game tables: a host/bundle check without game files')
    ap.add_argument('--only-compile', action='store_true', help='compile the host files and stop')
    ap.add_argument('--smoke', action='store_true', help='tests/smoke: toolchain, SDL3, Vulkan and the bundle (build/smoke)')
    a = ap.parse_args()
    b = Build(a)
    if a.smoke:
        b.bin = T.build('smoke')
        b.game_lib = os.path.join(b.bin, TC.shlib('strikers_game'))
        b.glslang_lib = os.path.join(b.bin, TC.shlib('strikers_glslang'))
        b.exe = os.path.join(b.bin, POSIX['products']['host'])
        os.makedirs(b.bin, exist_ok=True)
        return smoke(b)
    if a.jobs < 1:
        ap.error('--jobs must be positive')
    os.makedirs(b.bin, exist_ok=True)
    if b.stub:
        b.write_stub_gen()
    elif not os.path.exists(os.path.join(b.gen, 'image.h')):
        raise SystemExit('build/gen/image.h is missing: run scripts/setup.py (or --stub-game for a check without the game)')
    objs, failed = b.compile_host()
    if failed:
        return 1
    if a.only_compile:
        return 0
    if b.link_game() or b.build_glslang() or b.link_host(objs):
        return 1
    return b.package_macos() if MACOS else b.package_linux()


if __name__ == '__main__':
    sys.exit(main())

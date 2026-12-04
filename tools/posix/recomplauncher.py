# SPDX-License-Identifier: GPL-3.0-or-later
"""Build from the player's folders and run from RecompLauncher's data directory."""

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
MACOS = sys.platform == 'darwin'


def progress(fraction, text):
    print(f'progress {fraction} {text}', flush=True)


def run(*command):
    subprocess.run(command, cwd=ROOT, check=True)


def prepare(args, data, build, executable, revision):
    marker = data / 'build-ready.json'
    dump = build / 'dump' / 'update'
    try:
        previous = json.loads(marker.read_text())
    except (OSError, ValueError):
        previous = {}
    selected = bool(args.exefs and args.romfs and args.exefs.is_dir() and args.romfs.is_dir())
    sources = [str(p.resolve()) for p in (args.exefs, args.romfs)] if selected else previous.get('sources', [])
    copied = all((dump / name).is_file() for name in ('exefs/main', 'romfs/global.data'))
    if not copied and not selected:
        raise ValueError('Choose the extracted 1.3.2 ExeFS and updated RomFS folders in Easy Setup.')
    if selected and any(p == dump or dump in p.parents or p in dump.parents for p in map(Path, sources)):
        raise ValueError('Choose your original extracted folders outside the generated game data.')
    stamp = {'revision': revision, 'sources': sources}
    ready = copied and executable.is_file() and (dump / 'elf/main.elf').is_file()
    if ready and previous == stamp:
        progress(1, 'Already built')
        return

    if MACOS and subprocess.run(['xcode-select', '-p'], capture_output=True).returncode:
        raise ValueError('Install the Xcode Command Line Tools and try setup again.')
    if not shutil.which('clang') or not shutil.which('clang++'):
        raise ValueError('Install clang and clang++ and try setup again. See the macOS and Linux build instructions.')

    marker.unlink(missing_ok=True)
    venv = data / 'toolchain' / 'python'
    python = venv / 'bin' / 'python'
    requirements = ROOT / 'requirements.txt'
    deps_stamp = venv / 'requirements.sha256'
    digest = hashlib.sha256(requirements.read_bytes()).hexdigest()
    progress(0.05, 'Preparing build tools')
    if not python.is_file():
        run(sys.executable, '-IB', '-m', 'venv', venv)
    if not deps_stamp.is_file() or deps_stamp.read_text() != digest:
        run(python, '-IB', '-m', 'pip', 'install', '--disable-pip-version-check', '-r', requirements)
        deps_stamp.write_text(digest)
    os.environ['PATH'] = str(python.parent) + os.pathsep + os.environ.get('PATH', os.defpath)
    run('bash', ROOT / 'tools/posix/build_deps.sh')

    progress(0.20, 'Building Strikers from your game files')
    setup = [python, '-IB', ROOT / 'scripts/setup.py']
    if selected and (not copied or sources != previous.get('sources')):
        setup += ['--exefs', sources[0], '--romfs', sources[1], '--from', 'dump']
    elif not previous:
        # A previously interrupted setup may have only copied the original files.
        run(python, '-IB', ROOT / 'installer/game_files.py', 'check', dump / 'exefs', dump / 'romfs')
        setup += ['--from', 'identify']
    run(*setup)
    if not executable.is_file() or not (dump / 'elf/main.elf').is_file():
        raise ValueError('Setup finished without a playable build. Open the setup log and report this failure.')
    pending = marker.with_suffix('.tmp')
    pending.write_text(json.dumps(stamp) + '\n')
    pending.replace(marker)
    progress(1, 'Ready to play')


def main():
    if sys.version_info < (3, 12):
        raise ValueError('Install Python 3.12 or newer and reopen RecompLauncher.')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prepare', action='store_true')
    parser.add_argument('--exefs', type=Path)
    parser.add_argument('--romfs', type=Path)
    args, play_args = parser.parse_known_args()
    if args.prepare and play_args:
        parser.error('unexpected setup arguments: ' + ' '.join(play_args))

    default = ('Library/Application Support/Strikers Recomp' if MACOS else '.local/share/strikers-recomp')
    data = Path(os.environ.get('RECOMPLAUNCHER_DATA') or Path.home() / default).expanduser().resolve()
    data.mkdir(parents=True, exist_ok=True)
    build = data / 'build'
    os.environ['STRIKERS_BUILD_DIR'] = str(build)
    os.environ['STRIKERS_DEPS'] = str(data / 'toolchain' / 'libraries')
    os.environ['PIP_CACHE_DIR'] = str(data / 'cache' / 'pip')
    os.environ['STRIKERS_USERDATA'] = str(data / 'userdata')
    executable = build / ('bin/Strikers.app/Contents/MacOS/strikers_native' if MACOS else 'bin/strikers')
    revision = (ROOT / 'release-build-id').read_text().strip()

    if args.prepare:
        with (data / 'build.lock').open('a') as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise ValueError('Close any other Strikers setup or game before building.') from None
            prepare(args, data, build, executable, revision)
        return

    marker = data / 'build-ready.json'
    if not marker.is_file() or json.loads(marker.read_text()).get('revision') != revision:
        raise ValueError('Build this release using Easy Setup, or run with --prepare --exefs PATH --romfs PATH.')
    with (data / 'build.lock').open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError('Wait for Strikers setup to finish before playing.') from None
        run(ROOT / 'scripts/play.sh', *play_args)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f'Strikers Recomp: {exc}', file=sys.stderr, flush=True)
        sys.exit(1)

# SPDX-License-Identifier: GPL-3.0-or-later
"""Package the committed source and native setup entry point without game files."""

import argparse
import hashlib
from pathlib import Path
import platform
import plistlib
import re
import subprocess
import tarfile
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ('LICENSE', 'README.md', 'requirements.txt', 'installer', 'runtime', 'scripts', 'tools', 'tests')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--version', required=True, help='Release version without the v prefix')
    parser.add_argument('--out-dir', type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r'\d+\.\d+\.\d+(?:-rc\.\d+)?', args.version):
        parser.error('use a version like 0.3.0 or 0.3.0-rc.2')
    target = {('Darwin', 'arm64'): 'macos-arm64', ('Linux', 'x86_64'): 'linux-x64'}.get(
        (platform.system(), platform.machine()))
    if target is None:
        parser.error('package on an Apple Silicon Mac or an x86-64 Linux system')

    def git(*command):
        return subprocess.check_output(['git', *command], cwd=ROOT)

    commit = git('rev-parse', 'HEAD').decode().strip()
    version = args.version.split('-')[0]
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    macos = target.startswith('macos')
    extension = 'zip' if macos else 'tar.gz'
    archive = out / f'StrikersRecomp-{args.version}-{target}.{extension}'
    if archive.exists():
        parser.error(f'{archive.name} already exists')
    source_archive = git('archive', commit, '--', *SOURCE)

    with tempfile.TemporaryDirectory(prefix='strikers-release-', dir=out) as temporary:
        stage = Path(temporary) / 'stage'
        stage.mkdir()
        app = stage / 'Strikers Recomp.app'
        if macos:
            contents = app / 'Contents'
            executable = contents / 'MacOS' / 'StrikersRecomp'
            executable.parent.mkdir(parents=True)
            source = contents / 'Resources' / 'project'
            (contents / 'Info.plist').write_bytes(plistlib.dumps({
                'CFBundleIdentifier': 'io.github.strikers-recomp.launcher',
                'CFBundleName': 'Strikers Recomp',
                'CFBundleExecutable': executable.name,
                'CFBundlePackageType': 'APPL',
                'CFBundleShortVersionString': version,
                'CFBundleVersion': version,
                'LSMinimumSystemVersion': '13.0',
            }))
        else:
            executable = stage / 'strikers-recomp'
            source = stage / 'project'
        source.mkdir(parents=True)
        subprocess.run(['tar', '-xf', '-', '-C', source], input=source_archive, check=True)
        (source / 'release-build-id').write_text(commit + '\n')
        (stage / 'recomplauncher.json').write_bytes(git('show', f'{commit}:recomplauncher.json'))
        (stage / 'README.md').write_bytes((source / 'README.md').read_bytes())
        compiler = 'clang' if macos else 'cc'
        flags = ['-arch', 'arm64', '-mmacosx-version-min=13.0'] if macos else []
        subprocess.run([compiler, '-O2', '-Wall', '-Wextra', '-Werror', *flags,
                        source / 'tools/posix/recomplauncher_main.c', '-o', executable], check=True)
        if macos:
            subprocess.run(['codesign', '--force', '-s', '-', app], check=True)
            subprocess.run(['codesign', '--verify', '--strict', app], check=True)
        pending = Path(temporary) / archive.name
        if macos:
            with zipfile.ZipFile(pending, 'w', zipfile.ZIP_DEFLATED) as zipped:
                for path in sorted(stage.rglob('*')):
                    if path.is_file():
                        zipped.write(path, path.relative_to(stage))
        else:
            with tarfile.open(pending, 'w:gz') as packed:
                for path in sorted(stage.iterdir()):
                    packed.add(path, arcname=path.name)
        pending.replace(archive)

    with archive.open('rb') as file:
        print(f'{hashlib.file_digest(file, "sha256").hexdigest()}  {archive}')


if __name__ == '__main__':
    main()

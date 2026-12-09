#!/usr/bin/env python3
"""Pack a native CLI on its build host or prepare checksums and package manager recipes."""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import subprocess
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROJECT = 'He-Jiahui/zr_vm'
PLATFORMS = [('windows', 'x64'), ('windows', 'arm64'), ('linux', 'x64'), ('linux', 'arm64'), ('macos', 'x64'), ('macos', 'arm64')]


def host():
    system = {'Linux': 'linux', 'Windows': 'windows', 'Darwin': 'macos'}[platform.system()]
    arch = {'amd64': 'x64', 'x86_64': 'x64', 'arm64': 'arm64', 'aarch64': 'arm64'}[platform.machine().lower()]
    return system, arch


def artifact(tag, system, arch):
    return f'zr-{tag}-{system}-{arch}.zip'


def checksum(path):
    digest = hashlib.sha256()
    with path.open('rb') as f:
        for piece in iter(lambda: f.read(1024 * 1024), b''):
            digest.update(piece)
    return digest.hexdigest()


def pack(tag, exe, out):
    system, arch = host()
    suffix = '.exe' if system == 'windows' else ''
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        for name in ('zr', 'zr_vm_cli'):
            shutil.copy2(exe, tmp / (name + suffix))
        # Verify the chosen build is relocatable before its archive can be uploaded.
        env = {k: v for k, v in os.environ.items() if k not in ('LD_LIBRARY_PATH', 'DYLD_LIBRARY_PATH')}
        env['ZR_VM_NO_CACHE'] = '1'
        env['PATH'] = os.pathsep.join(p for p in env.get('PATH', '').split(os.pathsep) if p and Path(p).resolve() != exe.parent.resolve())
        (tmp / 'hello.zr').write_text('let math = import("zr.math"); return 40 + 2;\n')
        result = subprocess.run([str(tmp / ('zr' + suffix)), 'run', str(tmp / 'hello.zr')], cwd=tmp, env=env, text=True, capture_output=True, check=True)
        if result.stdout.strip() != '42':
            raise RuntimeError(f'relocated run did not return 42: {result.stdout!r} {result.stderr!r}')
        (tmp / 'hello.zr').unlink()
        shutil.copy2(ROOT / 'LICENSE', tmp / 'LICENSE')
        for mod in ('zr_vm_core/third_party/zr_xx_hash/xxHash', 'zr_vm_core/third_party/zr_utf8proc/utf8proc', 'zr_vm_library/third_party/zr_c_json/cJSON', 'zr_vm_library/third_party/zr_tiny_dir/tinydir', 'zr_vm_lib_network/third_party/zr_libuv/libuv', 'zr_vm_lib_ffi/third_party/zr_libffi/libffi'):
            files = sorted(f for f in (ROOT / mod).iterdir() if f.is_file() and f.name.upper().startswith(('COPYING', 'LICENSE')))
            if not files: raise RuntimeError(f'missing redistribution notice: {mod}')
            for f in files:
                dest = tmp / 'licenses' / Path(mod).name / f.name
                dest.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(f, dest)
        archive = out / artifact(tag, system, arch)
        with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
            for f in sorted(tmp.rglob('*')):
                if f.is_file():
                    info = zipfile.ZipInfo(f.relative_to(tmp).as_posix(), (1980, 1, 1, 0, 0, 0))
                    info.create_system = 3
                    info.external_attr = (stat.S_IFREG | (0o755 if f.name in ('zr', 'zr_vm_cli') else 0o644)) << 16
                    z.writestr(info, f.read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
        print(archive, checksum(archive))


def recipes(tag, out):
    files = {(s, a): out / artifact(tag, s, a) for s, a in PLATFORMS}
    hashes = {sa: checksum(f) for sa, f in files.items()}
    (out / 'SHA256SUMS').write_text(''.join(f'{hashes[sa]}  {files[sa].name}\n' for sa in PLATFORMS))
    base = f'https://github.com/{PROJECT}/releases/download/{tag}/'
    version = tag[1:]
    def url(sa): return base + files[sa].name
    brew = ['class Zr < Formula', '  desc "ZR language runtime and tools"', f'  homepage "https://github.com/{PROJECT}"', f'  version "{version}"', '  license "MIT"']
    for os_name, block in [('macos','macos'),('linux','linux')]:
        brew += [f'  on_{block} do']
        for arch, kind in [('arm64','arm'),('x64','intel')]:
            sa = (os_name, arch)
            brew += [f'    on_{kind} do', f'      url "{url(sa)}"', f'      sha256 "{hashes[sa]}"', '    end']
        brew += ['  end']
    brew += ['  def install', '    bin.install "zr", "zr_vm_cli"', '    pkgshare.install "licenses"', '  end', 'end']
    (out / 'zr.rb').write_text('\n'.join(brew) + '\n')
    scoop = {'version':version, 'description':'ZR language runtime and tools', 'homepage':f'https://github.com/{PROJECT}', 'license':'MIT', 'bin':['zr.exe','zr_vm_cli.exe'], 'architecture':{}}
    for arch, key in [('x64','64bit'), ('arm64','arm64')]:
        sa = ('windows',arch); scoop['architecture'][key]={'url':url(sa),'hash':hashes[sa]}
    (out / 'zr.json').write_text(json.dumps(scoop,indent=2)+'\n')
    winget = ['PackageIdentifier: He-Jiahui.ZR', f'PackageVersion: {version}', 'PackageLocale: en-US', 'Publisher: He-Jiahui', 'PackageName: ZR', 'License: MIT', 'ShortDescription: ZR language runtime and CLI tools', 'InstallerType: zip', 'NestedInstallerType: portable', 'NestedInstallerFiles:', '- RelativeFilePath: zr.exe', '  PortableCommandAlias: zr', '- RelativeFilePath: zr_vm_cli.exe', '  PortableCommandAlias: zr_vm_cli', 'Installers:']
    for arch in ('x64','arm64'):
        sa = ('windows',arch); winget += [f'- Architecture: {arch}', f'  InstallerUrl: {url(sa)}', f'  InstallerSha256: {hashes[sa].upper()}']
    winget += ['ManifestType: singleton','ManifestVersion: 1.6.0']
    (out / 'He-Jiahui.ZR.yaml').write_text('\n'.join(winget)+'\n')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__); p.add_argument('action', choices=('pack','recipes')); p.add_argument('--tag',required=True); p.add_argument('--out',type=Path,required=True); p.add_argument('--exe',type=Path)
    a = p.parse_args()
    if not re.fullmatch(r'v(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)(?:-[0-9A-Za-z.-]+)?',a.tag): p.error('expected vMAJOR.MINOR.PATCH[-preview]')
    a.out.mkdir(exist_ok=True,parents=True)
    if a.action == 'pack':
        if not a.exe or not a.exe.is_file(): p.error('pack requires --exe')
        pack(a.tag,a.exe.resolve(),a.out)
    else: recipes(a.tag,a.out)

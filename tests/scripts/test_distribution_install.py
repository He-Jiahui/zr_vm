"""Install pinned, offline release fixtures through the real Unix installer."""
import hashlib
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import unittest
import zipfile

INSTALL = Path(__file__).resolve().parents[2] / 'scripts/distribution/install.sh'


class ReleaseInstall(unittest.TestCase):
    def test_bad_upgrade_preserves_both_names(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            prefix = root / 'prefix with spaces'
            tools = root / 'tools'
            tools.mkdir()
            curl = tools / 'curl'
            curl.write_text('#!/bin/sh\nwhile [ "$1" != -o ]; do url=$1; shift; done\n'
                            'cp "$FIXTURES/${url##*/}" "$2"\n')
            curl.chmod(0o755)
            system = {'Linux': 'linux', 'Darwin': 'macos'}.get(platform.system())
            arch = {'aarch64': 'arm64', 'arm64': 'arm64', 'x86_64': 'x64', 'amd64': 'x64'}.get(platform.machine().lower())
            if not (system and arch):
                self.skipTest('no release archive for this platform')
            asset = root / f'zr-v1.2.3-{system}-{arch}.zip'
            sums = root / 'SHA256SUMS'
            env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ['PATH'],
                       ZR_VERSION='v1.2.3', ZR_PREFIX=str(prefix), FIXTURES=td)

            def install(entries, verify=True):
                with zipfile.ZipFile(asset, 'w') as archive:
                    for name, body in entries.items():
                        archive.writestr(name, body)
                digest = hashlib.sha256(asset.read_bytes()).hexdigest() if verify else '0' * 64
                sums.write_text(f'{digest}  {asset.name}\n')
                return subprocess.run(['sh', str(INSTALL)], env=env, capture_output=True, text=True, timeout=15)

            previous = {'zr': b'#!/bin/sh\necho zr\n', 'zr_vm_cli': b'#!/bin/sh\necho legacy\n'}
            result = install(previous)
            self.assertEqual(result.returncode, 0, result.stderr)
            for name in previous:
                self.assertTrue(os.access(prefix / 'bin' / name, os.X_OK))
            for entries, verify in [({'zr': b'new'}, True), ({'zr': b'new', 'zr_vm_cli': b''}, True), (previous, False)]:
                result = install(entries, verify)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                installed = {f.name: f.read_bytes() for f in (prefix / 'bin').iterdir()}
                self.assertEqual(installed, previous)


if __name__ == '__main__':
    unittest.main()

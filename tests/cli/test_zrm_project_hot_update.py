"""Check that changing only project policy changes only the packed policy."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


cli = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
    root = Path(directory)
    (root / 'src').mkdir()
    (root / 'src/main.zr').write_text('return 7;\n')
    assembly = {'name': 'game.scripts', 'output': 'dist/game.zrm'}
    project = {'name': 'game', 'version': '1.0.0', 'entry': 'main', 'source': 'src', 'binary': 'bin', 'assembly': assembly}
    baseline = None
    for setting in (None, True, False):
        if setting is not None:
            assembly['allowHotUpdate'] = setting
        (root / 'game.zrp').write_text(json.dumps(project))
        subprocess.run([str(cli), '--compile', 'game.zrp', '--emit-zrm'], cwd=root, check=True)
        with zipfile.ZipFile(root / 'dist/game.zrm') as archive:
            manifest = json.loads(archive.read('META-INF/zrm.json'))
            actual = manifest['assembly'].pop('allowHotUpdate')
            if actual is not (setting is True):
                raise AssertionError(f'project setting {setting!r} packed as {actual!r}')
            contents = manifest, {n: archive.read(n) for n in archive.namelist() if n != 'META-INF/zrm.json'}
            if baseline is not None and contents != baseline:
                raise AssertionError('changing hot-update eligibility changed the module or its identity')
            baseline = contents
            print(f'project setting {setting!r}: packed {actual!r}')

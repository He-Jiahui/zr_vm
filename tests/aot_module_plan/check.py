"""Run every deployment in a fresh process with only its declared artifacts."""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

stage, host, *libraries = map(Path, sys.argv[1:])
keys = ('root', 'left', 'right', 'shared')
products = dict(zip(keys, libraries))
rows = json.loads((stage / 'bin/aot_c/placements.json').read_text())['modules']
hashes = {row['key']: row['zroHash'] for row in rows}
assert set(hashes) == set(keys)
assert all(row['placement'] == ('bytecode-fallback' if row['key'] == 'shared' else 'native-c') for row in rows)
assert not (stage / 'bin/aot_c/src/shared.c').exists()


def case(label, routes, fault=None):
    with tempfile.TemporaryDirectory(dir=stage) as tmp:
        p = Path(tmp)
        lib = p / 'bin/aot_c/lib'
        lib.mkdir(parents=True)
        manifest = p / 'probe.zrp'
        shutil.copyfile(stage / 'probe.zrp', manifest)
        args = []
        for key, placement in zip(keys, routes):
            file = lib / ('zrvm_aot_' + key + libraries[0].suffix)
            binary = stage / 'bin' / (key + '.zro')
            if placement == 1:
                shutil.copyfile(products[key], file)
            else:
                shutil.copyfile(binary, p / 'bin' / binary.name)
            if key == 'root' and fault:
                # A valid opposite artifact is deliberately present; it MUST NOT rescue a bad plan.
                if placement == 1:
                    shutil.copyfile(binary, p / 'bin' / binary.name)
                else:
                    shutil.copyfile(products[key], file)
                if fault == 'missing native':
                    file.unlink()
                if fault == 'wrong identity':
                    shutil.copyfile(products['left'], file)
                if fault == 'invalid library':
                    file.write_bytes(b'not a shared library')
                if fault == 'missing bytecode':
                    (p / 'bin' / binary.name).unlink()
            digest = '0' * 16 if key == 'root' and fault == 'stale native' else hashes[key]
            args.extend([key, str(placement), digest])
        rv = subprocess.run([host, manifest, '23', *args], cwd=p, text=True, capture_output=True, timeout=30)
        print(label, rv.returncode, rv.stdout.strip(), rv.stderr.strip(), flush=True)
        assert rv.returncode == (1 if fault else 0)
        evidence = {line.split()[1]: tuple(map(int, line.split()[2:]))
                    for line in rv.stdout.splitlines() if line.startswith('row ')}
        if fault:
            reasons = {'missing native': 'missing AOT artifacts', 'wrong identity': 'moduleName',
                       'invalid library': 'failed to load AOT library', 'stale native': 'native input hash mismatch',
                       'missing bytecode': 'planned bytecode missing'}
            assert reasons[fault] in rv.stdout and evidence['root'] == (routes[0], 0)
            assert 'result ' not in rv.stdout
        else:
            assert 'result 23\nresult 27' in rv.stdout
            assert evidence == {key: (route, 3 if route == 1 else 2) for key, route in zip(keys, routes)}


case('cold native caller -> interpreted callee + diamond', (1, 1, 2, 3))
case('cold bytecode caller -> native callee + diamond', (2, 1, 1, 3))
for defect in ('wrong identity', 'invalid library', 'missing native', 'stale native'):
    case(defect, (1, 2, 2, 2), defect)
case('missing planned bytecode', (3, 2, 2, 2), 'missing bytecode')

# Invalid plans fail before any project module is initialized.
for key, extra in [('duplicate', ['root', '1', hashes['root']]),
                   ('noncanonical', ['../left', '2', hashes['left']])]:
    rv = subprocess.run([host, stage / 'probe.zrp', '23', 'root', '1', hashes['root'], *extra],
                        text=True, capture_output=True, timeout=30)
    assert rv.returncode == 4 and 'invalid or duplicate' in rv.stdout, (key, rv.stdout)
    print(key, 'refused at plan construction')

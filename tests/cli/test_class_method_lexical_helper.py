"""Exercise method capture both before and after the project cache is populated."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


CLI = Path(sys.argv[1]).resolve()
HELPER = 'fn decode(bits: int): int { return bits + 1; }'
METHOD = 'pub fn read(bits: int): int { return decode(bits); }'
ENTRY = 'fn decode(bits: int): int { return 999; }\nlet codec = import("codec");\nreturn codec.test();'


def project(root, helper, method, *, late=False):
    reader = 'class Reader { pub @constructor() {}\n' + method + '\n}'
    exercise = 'pub fn test(): int { var reader = new Reader(); return reader.read(2); }'
    (root / 'src').mkdir()
    (root / 'bin').mkdir()
    (root / 'repro.zrp').write_text(json.dumps(dict(name='method_scope_repro', source='src', entry='main', binary='bin')))
    parts = [reader, helper] if late else [helper, reader]
    (root / 'src/codec.zr').write_text('\n'.join([*parts, exercise]))
    (root / 'src/main.zr').write_text(ENTRY)


def invoke(root, *args):
    return subprocess.run([str(CLI), *args, 'repro.zrp'], cwd=root, capture_output=True, text=True, timeout=30)


def check(label, helper, method, expected, **opts):
    with TemporaryDirectory(dir=Path.cwd()) as tmp:
        root = Path(tmp)
        project(root, helper, method, **opts)
        for phase in ('cold', 'cached'):
            run = invoke(root)
            if run.returncode or run.stdout.strip().splitlines()[-1:] != [str(expected)]:
                raise AssertionError(f'{label}/{phase}: {run.returncode}\n{run.stdout}\n{run.stderr}')
        print(f'{label}: cold and cached returned {expected}')


check('private', HELPER, METHOD, 3)
check('public', 'pub ' + HELPER, METHOD, 3)
check('inline control', HELPER, METHOD.replace('decode(bits)', 'bits + 1'), 3)
check('forward declaration', HELPER, METHOD, 3, late=True)
check('helper captures module local', 'let bias = 9;\n' + HELPER.replace('bits + 1', 'bits + bias'), METHOD, 11)
check('method parameter shadows helper', HELPER, 'pub fn read(decode: int): int { return decode + 5; }', 7)

# Swarm-style methods qualify a type with a module alias and shadow another
# alias locally. Neither use requires the declaration frame at runtime.
with TemporaryDirectory(dir=Path.cwd()) as tmp:
    root = Path(tmp)
    source = root / 'stateless.zr'
    source.write_text('''let exception = import("zr.system.exception");
let system = import("zr.system");
class Config {
    pub @constructor() {}
    pub fn configure(n: int): int {
        let system = import("zr.system");
        var args = system.process.arguments;
        if (n < 0) { throw new exception.RuntimeError("negative"); }
        return n + 1;
    }
}
var cfg = new Config();
return cfg.configure(41);
''')
    dump = root / 'entry.txt'
    run = subprocess.run([str(CLI), '--dump-bytecode', str(dump), str(source)], cwd=root,
                         capture_output=True, text=True, timeout=30)
    if run.returncode or run.stdout.strip().splitlines()[-1:] != ['42'] or 'CREATE_CLOSURE' in dump.read_text():
        raise AssertionError(f'stateless method captured module aliases: {run.stdout}\n{run.stderr}')
    print('stateless method: no capture for type qualifiers or shadowed imports')

# A same-named helper that exists only in the importer must never satisfy the method.
with TemporaryDirectory(dir=Path.cwd()) as tmp:
    root = Path(tmp)
    project(root, '', METHOD)
    run = invoke(root, '--compile')
    if run.returncode == 0 or "Identifier 'decode' not found" not in run.stdout + run.stderr:
        raise AssertionError(f'importer name leaked: {run.returncode}\n{run.stdout}\n{run.stderr}')
    print('importer-only helper: rejected')

"""Exercise method capture both before and after the project cache is populated."""
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


CLI = Path(sys.argv[1]).resolve()
HELPER = 'fn decode(bits: int): int { return bits + 1; }'
METHOD = 'pub fn read(bits: int): int { return decode(bits); }'
ENTRY = 'fn decode(bits: int): int { return 999; }\nlet codec = import("codec");\nreturn codec.test();'


def project(root, helper, method, *, late=False, importer=None):
    reader = ('pub ' if importer else '') + 'class Reader { pub @constructor() {}\n' + method + '\n}'
    exercise = 'pub fn test(): int { var reader = new Reader(); return reader.read(2); }'
    (root / 'src').mkdir()
    (root / 'bin').mkdir()
    (root / 'repro.zrp').write_text(json.dumps(dict(name='method_scope_repro', source='src', entry='main', binary='bin')))
    parts = [reader, helper] if late else [helper, reader]
    (root / 'src/codec.zr').write_text('\n'.join([*parts, exercise]))
    (root / 'src/main.zr').write_text(importer or ENTRY)


def invoke(root, *args, mode=None):
    command = [str(CLI), *args, 'repro.zrp']
    if mode:
        command.extend(['--execution-mode', mode])
    env = os.environ.copy()
    if '--compile' in args:
        # Expose stale inline method references when teardown scans class prototypes.
        if sys.platform == 'darwin':
            env.setdefault('MallocScribble', '1')
        elif sys.platform.startswith('linux'):
            env.setdefault('MALLOC_PERTURB_', '165')
    return subprocess.run(command, cwd=root, capture_output=True, text=True, timeout=30, env=env)


def check_phases(root, label, expected, phases):
    for phase in phases:
        if phase == 'binary':
            build = invoke(root, '--compile')
            if build.returncode:
                raise AssertionError(f'{label}/compile: {build.returncode}\n{build.stdout}\n{build.stderr}')
            (root / 'src').rename(root / 'hidden')
        run = invoke(root, mode='binary' if phase == 'binary' else None)
        if run.returncode or run.stdout.strip().splitlines()[-1:] != [str(expected)]:
            raise AssertionError(f'{label}/{phase}: {run.returncode}\n{run.stdout}\n{run.stderr}')
    print(f'{label}: {", ".join(phases)} returned {expected}')


def check(label, helper, method, expected, **opts):
    with TemporaryDirectory(dir=Path.cwd()) as tmp:
        root = Path(tmp)
        project(root, helper, method, **opts)
        phases = ('cold', 'cached', 'binary') if opts.get('importer') else ('cold', 'cached')
        check_phases(root, label, expected, phases)


check('private', HELPER, METHOD, 3)
check('public', 'pub ' + HELPER, METHOD, 3)
check('inline control', HELPER, METHOD.replace('decode(bits)', 'bits + 1'), 3)
check('forward declaration', HELPER, METHOD, 3, late=True)
check('helper captures module local', 'let bias = 9;\n' + HELPER.replace('bits + 1', 'bits + bias'), METHOD, 11)
check('method parameter shadows helper', HELPER, 'pub fn read(decode: int): int { return decode + 5; }', 7)

# Call the exported class from the consumer, not through codec.test(). The
# same-named consumer bindings must never substitute for the declaration frame.
IMPORTER = '''fn decode(bits: int): int { return 999; }
let bias = 100;
let codec = import("codec");
var reader = new codec.Reader();
reader.read(1);
return reader.read(2);'''
check('imported method helper', HELPER, METHOD, 3, importer=IMPORTER)
check('imported method local', 'let bias = 40;',
      METHOD.replace('decode(bits)', 'bits + bias'), 42, importer=IMPORTER)
check('repeated captured sibling', HELPER, '''
    pri fn inner(bits: int): int { return decode(bits); }
    pub fn read(bits: int): int { var result = this.inner(bits); return result; }
''', 3, importer=IMPORTER)


def check_same_name_imports(reverse):
    with TemporaryDirectory(dir=Path.cwd()) as tmp:
        root = Path(tmp)
        (root / 'src/pkg').mkdir(parents=True)
        (root / 'bin').mkdir()
        (root / 'repro.zrp').write_text(json.dumps(dict(name='same_name', source='src', entry='main', binary='bin')))
        for name, seed in [('left', 0), ('right', 120)]:
            (root / f'src/pkg/{name}.zr').write_text(
                f'var n: int = {seed}; pub class Box {{ pub fn read(): int {{ n = n + 1; return n; }} }}')
        imports = ['let p = import("pkg.left");', 'let q = import("pkg.right");']
        if reverse:
            imports.reverse()
        (root / 'src/main.zr').write_text('\n'.join(imports) + '''
var a = new p.Box(); var b = new q.Box();
var x = a.read(); var y = b.read(); var z = a.read();
return x * 100000 + y * 100 + z;''')
        check_phases(root, f'same-name classes (reverse={reverse})', 112102, ('cold', 'cached', 'binary'))


check_same_name_imports(False)
check_same_name_imports(True)


def check_recreated_receiver():
    with TemporaryDirectory(dir=Path.cwd()) as tmp:
        root = Path(tmp)
        (root / 'src').mkdir()
        (root / 'bin').mkdir()
        (root / 'repro.zrp').write_text(json.dumps(dict(name='receiver', source='src', entry='main', binary='bin')))
        (root / 'src/zircon.zr').write_text('pub class Component {}')
        (root / 'src/counter.zr').write_text('''let zircon = import("zircon");
let step = 7;
fn advance(value: int): int { return value + step; }
pub class Counter : zircon.Component {
    var value: int = 0;
    pub fn update(): int {
        this.value = advance(this.value);
        return this.value;
    }
}''')
        (root / 'src/main.zr').write_text('''let counter = import("counter");
let containers = import("zr.container");
let step = 100;
fn advance(value: int): int { return value + step; }
var live = new containers.Map<string, object>();
fn tick(key: string): int {
    var item = live[key];
    if (item == null) {
        item = new counter.Counter();
        live[key] = item;
    }
    return item.update();
}
if (tick("first") != 7) { return -1; }
if (tick("last") != 7) { return -2; }
if (tick("last") != 14) { return -3; }
if (!live.remove("last")) { return -4; }
if (live.containsKey("last")) { return -5; }
if (tick("last") != 7) { return -6; }
return tick("first");''')
        check_phases(root, 'recreated imported receiver', 14, ('cold', 'cached', 'binary'))


check_recreated_receiver()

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

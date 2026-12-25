"""Measure JIT modes on identical project copies. Use a Release CLI with ORC."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile
import time

CASES = {
    'numeric_loops': 793446923,
    'dispatch_loops': 320214929,
    'container_pipeline': 672287189,
    'map_object_access': 173458768,
    'object_field_hot': 487175651,
    'mixed_service_loop': 408679425,
}
KERNEL = '''let clock = import("zr.clock");
let system = import("zr.system");
fn kernel(n: int, x: int): int {
    var a = x;
    var j = 0;
    while (j < n) { a = a + j; j = j + 1; }
    return a;
}
var i = 0;
var acc = 0;
while (i < 250000) { acc = kernel(42, acc); i = i + 1; }
var measured = clock.monotonicMilliseconds();
i = 0;
while (i < 500000) { acc = kernel(42, acc); i = i + 1; }
system.console.printLine(clock.monotonicMilliseconds() - measured);
return acc;
'''


def summary(values):
    return {'median_ms': statistics.median(values),
            'cv': statistics.stdev(values) / statistics.mean(values)}


def run(cli, project, mode, checksum, execution_mode):
    args = [cli, str(project), "--execution-mode", execution_mode]
    if mode not in ('baseline', 'interpreter_build'):
        args += ['--jit', mode, '--jit-stats']
    start = time.perf_counter()
    child = subprocess.run(args, text=True, capture_output=True, timeout=120,
                           env=dict(os.environ, ZR_VM_NO_CACHE='1'))
    elapsed = 1000 * (time.perf_counter() - start)
    lines = child.stdout.strip().splitlines()
    if child.returncode or not lines or lines[-1] != str(checksum):
        raise RuntimeError((args, child.returncode, child.stdout, child.stderr))
    stats = {k: float(v) if '.' in v else int(v)
             for k, v in re.findall(r'(\w+)=(\d+(?:\.\d+)?)', child.stderr)}
    if mode in ('quick', 'tiered'):
        if stats.get('native_instructions') != sum(stats.get(f'tier{i}_instructions', 0) for i in (0, 1)):
            raise RuntimeError(('inconsistent native instruction counters', args, stats))
    record = {'process_ms': elapsed, 'stats': stats}
    if project.stem == 'scalar_kernel':
        record['warm_ms'] = int(lines[-2])
        if mode in ('quick', 'tiered') and not stats.get('tier0_calls'):
            raise RuntimeError('No baseline calls in scalar kernel')
        if mode == 'tiered' and not stats.get('tier1_calls'):
            raise RuntimeError('No optimized calls in scalar kernel')
    return record


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('cli')
    p.add_argument('--baseline', help='Pre-change CLI, without JIT flags')
    p.add_argument('--interpreter-build', help='Matching current CLI built without the host JIT')
    p.add_argument('--samples', type=int, default=7)
    selection = p.add_mutually_exclusive_group()
    selection.add_argument('--kernel-only', action='store_true')
    selection.add_argument('--case', choices=CASES, action='append', help='Repeat to select a subset')
    p.add_argument('--scale', type=int, default=4, help='Scale for registry workloads only')
    p.add_argument('--execution-mode', choices=('interp', 'binary'), default='interp')
    args = p.parse_args()
    if args.samples < 2:
        p.error('At least two samples are needed for the coefficient of variation')
    if args.scale < 1:
        p.error('Scale must be positive')
    cases = {} if args.kernel_only else {key: CASES[key] for key in args.case or CASES}
    if not args.case:
        cases['scalar_kernel'] = 645750000
    with tempfile.TemporaryDirectory() as tmp:
        for name, checksum in cases.items():
            root = Path(tmp) / name
            if name == 'scalar_kernel':
                (root / 'src').mkdir(parents=True)
                project = root / 'scalar_kernel.zrp'
                project.write_text(json.dumps(dict(name=name, source='src', binary='bin', entry='main')))
                (root / 'src/main.zr').write_text(KERNEL)
            else:
                shutil.copytree(Path(__file__).parent / 'cases' / name / 'zr', root)
                project, = root.glob('*.zrp')
                (root / 'src/bench_config.zr').write_text('pub fn scale(): int { return %d; }\n' % args.scale)
                if args.scale != 4:
                    reference = subprocess.run([args.cli, str(project), '--execution-mode', 'interp', '--jit', 'off'],
                                               env=dict(os.environ, ZR_VM_NO_CACHE='1'), timeout=120,
                                               check=True, capture_output=True, text=True)
                    if 'BENCH_' + name.upper() + '_PASS' not in reference.stdout:
                        raise RuntimeError(reference.stdout)
                    checksum = int(reference.stdout.strip().splitlines()[-1])
            if args.execution_mode == 'binary':
                subprocess.run([args.cli, '--compile', str(project)], check=True, capture_output=True, timeout=120)
            modes = ['off', 'quick', 'tiered']
            if args.baseline:
                modes.append('baseline')
            if args.interpreter_build:
                modes.append('interpreter_build')
            rows = {mode: [] for mode in modes}
            for _ in range(args.samples):
                for mode in modes:
                    cli = args.baseline if mode == 'baseline' else args.cli
                    if mode == 'interpreter_build':
                        cli = args.interpreter_build
                    rows[mode].append(run(cli, project, mode, checksum, args.execution_mode))
                modes = modes[1:] + modes[:1]
            for mode, samples in rows.items():
                row = {'case': name, 'mode': mode, 'execution_mode': args.execution_mode,
                       'scale': None if name == 'scalar_kernel' else args.scale, 'checksum': checksum, 'samples': samples,
                       'process': summary([s['process_ms'] for s in samples])}
                if name == 'scalar_kernel':
                    row['warm'] = summary([s['warm_ms'] for s in samples])
                print(json.dumps(row), flush=True)


if __name__ == '__main__':
    main()

"""Measure compiling and running a layered import graph. Print raw samples as JSONL.

Every module in a layer imports every module in the layer below it, so a shared
module is reachable through many paths. Each sample starts a fresh process.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import resource
import statistics
import subprocess
import tempfile
import time


def module_source(layer, index, width, functions):
    lines = []
    if layer:
        for below in range(width):
            lines.append(f'let dep{below} = import("l{layer - 1}_m{below}");')
    lines.append(f'pub class Node{layer}_{index} {{')
    lines.append('    pub var value: int;')
    lines.append('    pub @constructor(value: int) {')
    lines.append('        this.value = value;')
    lines.append('    }')
    lines.append('    pub fn step(delta: int): int {')
    lines.append('        this.value = (this.value * 31 + delta) % 1000003;')
    lines.append('        return this.value;')
    lines.append('    }')
    lines.append('}')
    for number in range(functions):
        lines.append(f'pub fn work{number}(seed: int): int {{')
        lines.append(f'    var total = seed + {layer * 7 + index + number};')
        lines.append('    var i = 0;')
        lines.append('    while (i < 3) {')
        lines.append('        if (total % 2 == 0) {')
        lines.append('            total = total / 2 + i;')
        lines.append('        } else {')
        lines.append('            total = total * 3 + 1;')
        lines.append('        }')
        lines.append('        i = i + 1;')
        lines.append('    }')
        lines.append('    return total % 1000003;')
        lines.append('}')
    lines.append('pub fn run(seed: int): int {')
    lines.append(f'    var node = new Node{layer}_{index}(seed);')
    lines.append('    var total = node.step(1);')
    for number in range(functions):
        lines.append(f'    total = total + work{number}(total);')
    if layer:
        for below in range(width):
            lines.append(f'    total = total + dep{below}.work0(total);')
    lines.append('    return total % 1000003;')
    lines.append('}')
    return '\n'.join(lines) + '\n'


def write_project(root, layers, width, functions):
    (root / 'src').mkdir()
    for layer in range(layers):
        for index in range(width):
            text = module_source(layer, index, width, functions)
            (root / 'src' / f'l{layer}_m{index}.zr').write_text(text)
    main = [f'let top{i} = import("l{layers - 1}_m{i}");' for i in range(width)]
    main.append('var total = 0;')
    main += [f'total = total + top{i}.run({i + 1});' for i in range(width)]
    main.append('return "GRAPH_PASS\\n" + <string> total;')
    (root / 'src' / 'main.zr').write_text('\n'.join(main) + '\n')
    manifest = dict(name='import_graph', source='src', binary='bin', entry='main')
    project = root / 'import_graph.zrp'
    project.write_text(json.dumps(manifest, indent=2) + '\n')
    return project


def sample(command, env):
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.perf_counter()
    run = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, timeout=600)
    elapsed = time.perf_counter() - start
    if run.returncode:
        raise RuntimeError(f'{command}: exited {run.returncode}: {run.stdout}{run.stderr}')
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime
    return elapsed, cpu, run.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('cli', type=Path)
    p.add_argument('--layers', type=int, nargs='+', default=[2, 4, 6])
    p.add_argument('--width', type=int, default=2)
    p.add_argument('--functions', type=int, default=8)
    p.add_argument('--repeat', type=int, default=5)
    args = p.parse_args()
    if min(args.layers) < 1 or args.width < 1 or args.functions < 1 or args.repeat < 1:
        p.error('counts must be positive')
    cli = args.cli.resolve(strict=True)
    env = dict(os.environ, ZR_VM_NO_CACHE='1')
    for layers in args.layers:
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            project = write_project(root, layers, args.width, args.functions)
            for mode in ('run', 'compile'):
                command = [cli, project] if mode == 'run' else [cli, '--compile', project]
                times = []
                cpus = []
                for number in range(args.repeat):
                    shutil.rmtree(root / 'bin', ignore_errors=True)
                    elapsed, cpu, output = sample(command, env)
                    times.append(elapsed)
                    cpus.append(cpu)
                    print(json.dumps(dict(layers=layers, width=args.width, mode=mode, sample=number + 1,
                                          seconds=round(elapsed, 6), cpu_seconds=round(cpu, 6))))
                print(json.dumps(dict(layers=layers, width=args.width, mode=mode,
                                      median_seconds=round(statistics.median(times), 6),
                                      median_cpu_seconds=round(statistics.median(cpus), 6),
                                      last_output=output.strip().splitlines()[-1:])), flush=True)


if __name__ == '__main__':
    main()

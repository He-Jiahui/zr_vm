"""Measure interpreter entry preparation, excluding script execution. Print raw samples as JSONL."""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import shutil
import tempfile
import subprocess


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('cli', type=Path)
    p.add_argument('--cases', type=Path, default=Path('tests/benchmarks/cases'))
    p.add_argument('--repeat', type=int, default=5)
    args = p.parse_args()
    cli = args.cli.resolve(strict=True)
    projects = sorted(args.cases.glob('*/zr/*.zrp'))
    if not projects or args.repeat < 1: p.error('need benchmark projects and a positive repeat count')
    env = dict(os.environ, ZR_VM_MEASURE_STARTUP='1', ZR_VM_NO_CACHE='1')
    for project in projects:
        shares = []
        # As in the benchmark runner, supply its generated scale module. Use
        # source only: recorded binaries or caches would skip the measured compile.
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            staged = root / project.name
            shutil.copyfile(project, staged)
            shutil.copytree(project.parent / 'src', root / 'src')
            (root / 'src' / 'bench_config.zr').write_text('pub fn scale(): int { return 1; }\n')
            for i in range(args.repeat):
                run = subprocess.run([cli, staged], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                     text=True, env=env, timeout=120)
                if run.returncode:
                    raise RuntimeError(f"{project}: CLI exited {run.returncode}: {run.stderr}")
                matches = re.findall(r'^zr\.startup entry_ready_us=(\d+) parse_compile_us=(\d+)$', run.stderr, re.M)
                if len(matches) != 1: raise RuntimeError(f'{project}: expected one timing record, got {matches}')
                ready, compile_us = map(int, matches[0])
                if not 0 < compile_us <= ready: raise ValueError(matches[0])
                shares.append(compile_us / ready)
                print(json.dumps(dict(project=str(project), sample=i+1, entry_ready_us=ready, parse_compile_us=compile_us)))
        print(json.dumps(dict(project=str(project), median_compile_share=statistics.median(shares))))


if __name__ == '__main__': main()

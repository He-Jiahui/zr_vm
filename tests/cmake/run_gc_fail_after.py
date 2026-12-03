"""Measure the path's allocation count, then fail all allocations after N successes."""
import argparse
import re
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('exe')
parser.add_argument('phase', choices=('init', 'gc', 'minor'))
parser.add_argument('--limit', type=int, help='exercise only the first N cutoffs')
args = parser.parse_args()


def run(cutoff):
    result = subprocess.run([args.exe, args.phase, str(cutoff)], capture_output=True,
                            timeout=30, text=True, errors='replace')
    count = re.search(r'^calls=(\d+) live=0 status=\d+$', result.stdout, re.M)
    if result.returncode or not count:
        raise SystemExit(f'{args.phase} after {cutoff} allocations: exit {result.returncode}\n'
                         + result.stderr[-3000:] + result.stdout[-500:])
    return int(count[1])


count = run(2**63 - 1)
if not count:
    raise SystemExit('allocator did not observe the selected phase')
tested = count if args.limit is None else min(count, args.limit)
if tested <= 0:
    raise SystemExit('expected a positive cutoff count')
for cutoff in range(tested):
    if run(cutoff) <= cutoff:
        raise SystemExit(f'{args.phase} cutoff {cutoff} was never exercised')
print(f'{args.phase}: passed {tested}/{count} measured cutoffs (0..{tested - 1})')

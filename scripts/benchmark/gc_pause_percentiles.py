"""Report observations from a single producer's bounded GC pause window."""
import argparse
import json
from pathlib import Path


def summarize(profile):
    pause = profile['pause']
    samples = pause['samples_us']
    if not isinstance(samples, list) or not samples:
        raise ValueError('no measured GC pauses; enable memory profiling and run a collection')
    numbers = [pause['count'], pause['total_us'], pause['max_us'], *samples]
    if any(type(value) is not int or value < 0 for value in numbers):
        raise ValueError('expected unsigned integral counts and microseconds')
    if (pause['count'] < len(samples) or pause['max_us'] < max(samples)
            or pause['total_us'] < sum(samples) or pause['total_us'] < pause['max_us']):
        raise ValueError('inconsistent pause totals or window')
    ordered = sorted(samples)
    return {'observed_count': pause['count'], 'window_count': len(samples),
            'lifetime_max_us': pause['max_us'], 'window_max_us': ordered[-1],
            **{f'window_p{p}_us': ordered[(p * len(ordered) + 99) // 100 - 1]
               for p in (50, 95, 99)}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('profile', type=Path)
    parser.add_argument('--max-p99-us', type=int, help='explicit threshold for this measured workload')
    args = parser.parse_args()
    if args.max_p99_us is not None and args.max_p99_us < 0:
        parser.error('--max-p99-us must be nonnegative')
    try:
        result = summarize(json.loads(args.profile.read_text(encoding='utf8')))
    except (ValueError, TypeError, OSError, KeyError) as exc:
        parser.exit(2, f'invalid GC pause evidence: {exc}\n')
    print(json.dumps(result, sort_keys=True))
    return int(args.max_p99_us is not None and result['window_p99_us'] > args.max_p99_us)


if __name__ == '__main__':
    raise SystemExit(main())

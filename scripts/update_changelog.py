"""Render merged PR titles between two local Git revisions; no API or tags needed."""
import argparse
import re
import subprocess


def merged_titles(start, end):
    log = subprocess.check_output(['git', 'log', '--first-parent', '--merges',
                                   '--format=%s%x00%b%x1e', f'{start}..{end}'], text=True)
    for record in log.split('\x1e'):
        subject, _, body = record.strip().partition('\x00')
        match = re.match(r'Merge pull request #(\d+) from ', subject)
        if match and body.strip():
            yield f'- #{match[1]}: {body.strip().splitlines()[0]}'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('start'); parser.add_argument('end', default='HEAD', nargs='?')
    args = parser.parse_args()
    print('\n'.join(merged_titles(args.start, args.end)))

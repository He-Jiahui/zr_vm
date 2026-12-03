#!/usr/bin/env python3
"""Index marked review comments in tracked product sources, without scanning the archives."""
import argparse
import csv
import hashlib
import io
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEST = ROOT / 'docs/code-review/bug-notes.tsv'
DECISIONS = ROOT / 'docs/code-review/bug-triage.tsv'
MARK = re.compile(r'(?<!\w)BUG:\s*')


def notes():
    paths = subprocess.check_output(['git', 'ls-files', '-z'], cwd=ROOT).decode().split('\0')
    seen = {}
    for name in sorted(paths):
        parts = name.split('/')
        if (len(parts) < 3 or not parts[0].startswith('zr_vm_') or
                parts[0] in ('zr_vm_aot', 'zr_vm_lib_task') or
                parts[1] not in ('src', 'include', 'rust') or
                Path(name).suffix not in ('.h', '.c', '.cpp', '.rs', '.ts', '.js')):
            continue
        lines = (ROOT / name).read_text(encoding='utf-8-sig').splitlines()
        for i, line in enumerate(lines):
            match = MARK.search(line)
            if not match:
                continue
            if match.start() and line[match.start()-1] == '`':
                continue
            prefix = line[:match.start()]
            if not (prefix.lstrip().startswith(('*', '//', '/*')) or '/*' in prefix or '//' in prefix):
                continue
            text = [line[match.end():].partition('*/')[0].strip()]
            if '*/' not in line[match.end():]:
                for extra in lines[i + 1:]:
                    clean = extra.strip()
                    if clean in ('*', '//') or clean.startswith(('* #', '* - ', '* @', '* TODO:', '* BUG:', '*/')):
                        break
                    if prefix.lstrip().startswith('//') and clean.startswith('//'):
                        if MARK.search(clean):
                            break
                        text.append(clean[2:].strip())
                        continue
                    if not clean.startswith('*'):
                        break
                    text.append(clean[1:].partition('*/')[0].strip())
                    if '*/' in clean:
                        break
            note = ' '.join(' '.join(text).split())
            key = (name, note)
            seen[key] = seen.get(key, 0) + 1
            digest = hashlib.sha256(f'{name}\0{note}\0{seen[key]}'.encode()).hexdigest()[:16]
            yield digest, name, i + 1, note


def render(rows, decisions):
    out = io.StringIO()
    w = csv.writer(out, delimiter='\t', lineterminator='\n')
    w.writerow(('id', 'severity', 'unit', 'path', 'line', 'note'))
    for key, path, line, note in rows:
        severity, unit = decisions[key]
        w.writerow((key, severity, unit, path, line, note))
    return out.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    rows = list(notes())
    decisions = {}
    for row in csv.DictReader(DECISIONS.read_text().splitlines(), delimiter='\t'):
        key, severity, unit = row['id'], row['severity'], row['unit']
        if key in decisions or severity not in {'S1', 'S2', 'S3'} or not unit:
            raise SystemExit(f'invalid or duplicate triage: {key}')
        decisions[key] = (severity, unit)
    keys = {r[0] for r in rows}
    if keys != decisions.keys():
        raise SystemExit(f'new notes (triage): {sorted(keys - decisions.keys())}; removed: {sorted(decisions.keys() - keys)}')
    data = render(rows, decisions)
    if args.check:
        if DEST.read_text() != data:
            raise SystemExit('bug-notes.tsv is stale; regenerate with scripts/quality/bug_notes.py')
    else:
        DEST.write_text(data)
    print(f'{len(rows)} triaged notes')


if __name__ == '__main__':
    main()

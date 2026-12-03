#!/usr/bin/env python3
"""Extract complete Markdown zr fences and compile each in its own disposable project."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FENCE = re.compile(r'^ {0,3}(`{3,}|~{3,})([^\n]*)$')


def blocks(path):
    marker = None
    project = None
    want_project = False
    test_counts = None
    for line, raw in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
        if marker is None:
            directive = re.fullmatch(r'<!-- zr-example-test passed=([1-9]\d*) skipped=(0|[1-9]\d*) -->', raw)
            if directive:
                if test_counts is not None: raise ValueError(f'{path}:{line}: duplicate test context')
                test_counts = tuple(map(int, directive.groups()))
                continue
            if raw == '<!-- zr-example-project -->':
                if want_project or project is not None or test_counts is not None:
                    raise ValueError(f'{path}:{line}: duplicate project context')
                want_project = True
                continue
            m = FENCE.match(raw)
            if m:
                marker, lang = m[1], m[2].strip()
                start, body = line + 1, []
                if test_counts is not None and lang != 'zr': raise ValueError(f'{path}:{line}: expected test source')
                if want_project and lang != 'json' or project is not None and lang != 'zr':
                    raise ValueError(f'{path}:{line}: expected a project JSON fence followed by a zr fence')
        elif re.fullmatch(r' {0,3}' + re.escape(marker[0]) + '{' + str(len(marker)) + r',}\s*', raw):
            if lang == 'zr':
                yield start, '\n'.join(body) + '\n', project, test_counts
                test_counts = None
                project = None
            elif want_project:
                project = json.loads('\n'.join(body))
                if not isinstance(project, dict) or set(project) != {'build'}:
                    raise ValueError(f'{path}:{start}: project context must contain a build configuration')
                want_project = False
            marker = None
        else:
            body.append(raw)
    if marker and lang == 'zr':
        raise ValueError(f'{path}:{start}: unterminated zr fence')
    if want_project or project is not None or test_counts is not None:
        raise ValueError(f'{path}: project context without an example')


def main():
    p = argparse.ArgumentParser(description=__doc__); p.add_argument('--cli', type=Path); p.add_argument('--list', action='store_true')
    p.add_argument('--page', type=Path, help='check one Markdown page under docs/wiki'); args = p.parse_args()
    if not args.list and not args.cli: p.error('supply --cli or --list')
    cli = args.cli.resolve() if args.cli else None
    expected = json.loads((ROOT/'tests/fixtures/wiki-expected-errors.json').read_text(encoding='utf-8'))
    wiki = ROOT/'docs/wiki'
    if args.page:
        page = args.page.resolve()
        if wiki not in page.parents or page.suffix != '.md' or not page.is_file(): p.error('--page must name an existing wiki Markdown page')
        pages = [page]
        expected = {key: spec for key, spec in expected.items() if key.partition('#')[0] == page.relative_to(ROOT).as_posix()}
    else:
        pages = sorted(wiki.rglob('*.md'))
    seen, errors, total = set(), [], 0
    with tempfile.TemporaryDirectory(prefix='zr-wiki-') as temp:
        for path in pages:
            for line, source, context, test_counts in blocks(path):
                total += 1
                relative = path.relative_to(ROOT).as_posix(); loc = f'{relative}:{line}'
                key = relative + '#' + hashlib.sha256(source.encode()).hexdigest()
                spec = expected.get(key)
                if spec:
                    if key in seen or not spec.get('reason') or not spec.get('diagnostic'): errors.append(loc + ': invalid expected-error record')
                    seen.add(key)
                if spec and test_counts: raise ValueError(f'{loc}: example cannot be both a test and an expected compile failure')
                if args.list:
                    print(loc, 'expected-error' if spec else 'test' if test_counts else 'compile'); continue
                project = Path(temp) / str(total)
                # A declared module must live at its matching path in the project.
                module = re.match(r'\s*module\s+([A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*)\s*;', source, re.ASCII)
                entry = module[1].replace('.', '/') if module else 'main'
                source_path = project / 'src' / (entry + '.zr')
                source_path.parent.mkdir(parents=True)
                source_path.write_text(source, encoding='utf-8')
                manifest = project/'example.zrp'
                cfg = dict(name='wiki', source='src', binary='bin', entry=entry)
                if context: cfg.update(manifestVersion=2, version='1.0.0', kind='application', **context)
                manifest.write_text(json.dumps(cfg), encoding='utf-8')
                try:
                    run = subprocess.run([str(cli), 'test' if test_counts else '--compile', str(manifest)], cwd=project, env={**os.environ,'ZR_VM_NO_CACHE':'1'}, stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,errors='replace',timeout=20)
                except subprocess.TimeoutExpired:
                    errors.append(loc + ': compiler timed out'); continue
                image = project / 'bin' / (entry + '.zro')
                if test_counts:
                    passed, skipped = test_counts
                    expectation = f'test-result: passed={passed} failed=0 skipped={skipped} timedout=0 crashed=0'
                    ok = run.returncode == 0 and any(line.startswith(expectation + ' ') for line in run.stdout.splitlines())
                elif spec:
                    # A crash, wrong diagnostic or published entry is not an expected rejection.
                    ok = (run.returncode == 1 and spec['diagnostic'].casefold() in run.stdout.casefold()
                          and not image.exists())
                    expectation = f'diagnostic {spec["diagnostic"]!r} and no entry bytecode'
                else:
                    ok = run.returncode == 0 and image.is_file() and image.stat().st_size > 0
                    expectation = f'successful compilation and nonempty bin/{entry}.zro'
                if not ok: errors.append(f'{loc}: status {run.returncode}; expected {expectation}\n{run.stdout[-700:]}')
    if not total: errors.append('no zr fences found in docs/wiki')
    errors += ['stale expected-error entry: ' + key for key in sorted(expected.keys()-seen)]
    if errors: print('\n'.join(errors))
    print(f'{total} wiki examples; {len(seen)} intentionally invalid; {len(errors)} errors')
    return int(bool(errors))

if __name__ == '__main__':
    raise SystemExit(main())

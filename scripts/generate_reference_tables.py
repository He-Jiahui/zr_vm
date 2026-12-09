"""Update checked-in ABI and keyword reference values from their owning sources."""
import argparse
import ast
from pathlib import Path
import re


HEADERS = [
    'zr_vm_common/include/zr_vm_common/zr_abi_conf.h',
    'zr_vm_common/include/zr_vm_common/zr_aot_abi.h',
    'zr_vm_common/include/zr_vm_common/zr_ffi_contract.h',
    'zr_vm_core/include/zr_vm_core/artifact_schema.h',
    'zr_vm_core/include/zr_vm_core/type_layout.h',
    'zr_vm_core/include/zr_vm_core/call_binding.h',
    'zr_vm_parser/include/zr_vm_parser/test_contract.h',
    'zr_vm_cli/src/zr_vm_cli/project/project.c',
    'zr_vm_library/include/zr_vm_library/zrm.h',
]


def generated(root):
    defines = {}
    for header in HEADERS:
        defines.update(re.findall(r'^#define (\w+) (.+)$', (root / header).read_text(), re.M))
    abi = root / 'docs/wiki/06-reference/abi-compatibility-reference.md'
    def replacement(match):
        name = match[1]
        literal = re.fullmatch(r'(?:\(\(TZrUInt\d+\))?(\d+)[uU]?\)?', defines[name])
        if not literal:
            raise ValueError(f'unexpected {name}: {defines[name]}')
        return f'`{name} = {literal[1]}`'
    text = abi.read_text()
    begin = text.index('| native runtime ABI |'); end = text.index('\n\n', begin)
    table = re.sub(r'`([A-Z_0-9]+) = \d+`', replacement, text[begin:end])
    table = re.sub(r'`zr\.zrm/v\d+`', '`'+defines['ZR_LIBRARY_ZRM_FORMAT'].strip('"')+'`', table)
    yield abi, text[:begin] + table + text[end:]
    grammar = root / 'docs/wiki/02-language/grammar-reference.md'
    lexer = (root / 'zr_vm_parser/src/zr_vm_parser/syntax/lexer_tokens.c').read_text()
    keywords = re.findall(r'\{"(\w+)",\s*ZR_TK_', lexer.split('} zr_keywords[] = {')[1].split('};')[0])
    if not keywords or len(set(keywords)) != len(keywords): raise ValueError('invalid lexer keyword table')
    text = grammar.read_text(); start = '<!-- BEGIN generated keywords -->'; stop = '<!-- END generated keywords -->'
    a = text.index(start) + len(start); b = text.index(stop, a)
    yield grammar, text[:a] + '\n\nLexer keywords: '+', '.join(f'`{k}`' for k in keywords)+'.\n\n'+text[b:]

    yield from diagnostic_catalog(root)


def diagnostic_catalog(root):
    directory = root / 'zr_vm_parser/src/zr_vm_parser/diagnostics'
    definitions = (directory / 'diagnostic_registry.c').read_text()
    english = (directory / 'diagnostic_messages.c').read_text()
    rows = re.findall(r'ZR_DIAGNOSTIC_DESCRIPTOR\(\s*(\d+),\s*"([\w.]+)",\s*'
                      r'ZR_STRUCTURED_DIAGNOSTIC_(\w+),\s*ZR_LINT_CATEGORY_(\w+)\)', definitions)
    literal = r'("(?:[^"\\]|\\.)*")'
    pairs = re.findall(r'ZR_DIAGNOSTIC_MESSAGE_PAIR\(\s*"([\w.]+)",\s*' + literal + r',\s*' + literal + r'\s*\)', english)
    messages = {key: (ast.literal_eval(title), ast.literal_eval(message)) for key, title, message in pairs}
    keys = {row[1] for row in rows}
    if (len(keys) != len(rows) or len({row[0] for row in rows}) != len(rows) or keys != messages.keys()
            or len(rows) != definitions.count('ZR_DIAGNOSTIC_DESCRIPTOR(') - 1):
        raise ValueError(f'diagnostic registry/catalog mismatch: {sorted(keys ^ messages.keys())}')
    page = root / 'docs/wiki/06-reference/error-catalog.md'
    text = page.read_text(); start = '<!-- BEGIN generated diagnostics -->'; end = '<!-- END generated diagnostics -->'
    a = text.index(start) + len(start); b = text.index(end, a)
    lines = ['']
    for number, key, severity, category in rows:
        title, msg = messages[key]
        lines += [f'### {key}', '', f'**{title}.** {severity.lower()}, {category.lower()}, ID {number}.', '',
                  msg.replace('|', r'\|'), '']
    yield page, text[:a] + '\n' + '\n'.join(lines) + '\n' + text[b:]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--check', action='store_true'); p.add_argument('--root', type=Path, default=Path('.'))
    args = p.parse_args(); ok = True
    for path, expected in generated(args.root):
        if expected == path.read_text(): continue
        if args.check:
            print(f'{path}: stale reference; run scripts/generate_reference_tables.py'); ok = False
        else: path.write_text(expected)
    return 0 if ok else 1


if __name__ == '__main__':
    raise SystemExit(main())

"""Check document outline ownership and positions over the real stdio transport."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from lsp_host_catalog_stdio import catalog, packet


SOURCE = '''let zircon = import("zircon");
/* 🚲 */ class FirstComponent:zircon.Component {
    fn start() {}
    /* 🚲 */ fn update() {
        let localValue = zircon.math.combine(1, 2);
    }
}
class SecondComponent:zircon.Component {
    pri var ticks: int = 0;
    fn update() {}
}
'''


def probe(root, hierarchical, encoding):
    uri = (root / 'src/main.zr').as_uri()
    doc = {'uri': uri}
    capabilities = {'general': {'positionEncodings': [encoding]}}
    if hierarchical:
        capabilities['textDocument'] = {'documentSymbol': {'hierarchicalDocumentSymbolSupport': True}}
    edited = SOURCE.replace('    fn start() {}\n', '').replace('SecondComponent', 'MovedComponent')
    queries = [
        ('initialize', {'rootUri': root.as_uri(), 'capabilities': capabilities}, 1),
        ('initialized', {}, None),
        ('textDocument/didOpen', {'textDocument': dict(doc, text=SOURCE, languageId='zr', version=1)}, None),
        ('textDocument/documentSymbol', {'textDocument': doc}, 2),
        ('textDocument/didChange', {'textDocument': dict(doc, version=2), 'contentChanges': [{'text': edited}]}, None),
        ('textDocument/documentSymbol', {'textDocument': doc}, 3),
        ('textDocument/didClose', {'textDocument': doc}, None),
        ('textDocument/documentSymbol', {'textDocument': doc}, 4),
        ('shutdown', None, 5), ('exit', None, None),
    ]
    result = subprocess.run([sys.argv[1]], input=b''.join(packet(*q) for q in queries),
                            capture_output=True, timeout=30, check=True)
    replies = {}
    wire = result.stdout
    while wire:
        header, data = wire.split(b'\r\n\r\n', 1)
        size = int(header.split(b':', 1)[1].strip())
        reply = json.loads(data[:size])
        wire = data[size:]
        if 'id' in reply:
            replies[reply['id']] = reply['result']
    assert replies[1]['capabilities']['positionEncoding'] == encoding
    if not (root / 'src/main.zr').exists():
        assert replies[4] == [], replies[4]
    else:
        assert replies[4] == replies[2], (replies[4], replies[2])
    for request, source, second, shift in [(2, SOURCE, 'SecondComponent', 0), (3, edited, 'MovedComponent', 1)]:
        symbols = replies[request]
        if not hierarchical:
            assert all(s['location']['uri'] == uri and 'children' not in s for s in symbols)
            assert [s['containerName'] for s in symbols if s['name'] == 'update'] == ['FirstComponent', second]
            continue
        rows = source.splitlines()

        def at(line, column):
            prefix = rows[line][:column]
            units = len(prefix.encode('utf-16-le')) // 2 if encoding == 'utf-16' else len(prefix.encode())
            return {'line': line, 'character': units}

        def check(item, kind, name, line, keyword, last):
            assert 'location' not in item and 'containerName' not in item, item
            assert (item['name'], item['kind']) == (name, kind), item
            col = rows[line].index(name)
            assert item['selectionRange'] == {'start': at(line, col), 'end': at(line, col + len(name))}, item
            assert item['range'] == {'start': at(line, rows[line].index(keyword)),
                                     'end': at(last, len(rows[last]))}, item

        assert [s['name'] for s in symbols] == ['zircon', 'FirstComponent', second], symbols
        imported, first, other = symbols
        assert imported['selectionRange'] == {'start': at(0, 4), 'end': at(0, 10)}, imported
        assert imported['range']['end']['character'] >= 10, imported
        check(first, 5, 'FirstComponent', 1, 'class', 6 - shift)
        check(other, 5, second, 7 - shift, 'class', 10 - shift)
        assert [s['name'] for s in first['children']] == (['start', 'update'] if not shift else ['update'])
        if not shift:
            check(first['children'][0], 6, 'start', 2, 'fn', 2)
        check(first['children'][-1], 6, 'update', 3 - shift, 'fn', 5 - shift)
        field, update = other['children']
        check(field, 8, 'ticks', 8 - shift, 'var', 8 - shift)
        check(update, 6, 'update', 9 - shift, 'fn', 9 - shift)
        assert 'localValue' not in json.dumps(symbols)
    print('PASS', 'hierarchical' if hierarchical else 'flat', encoding, 'two owners, field, edit, close',
          'disk' if (root / 'src/main.zr').exists() else 'never saved')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        (root / 'src').mkdir()
        (root / 'project.zrp').write_text(json.dumps(dict(manifestVersion=1, name='demo', version='1.0.0',
                                                           source='src', binary='bin', entry='main')))
        (root / 'zircon-project.toml').touch()
        folder = root / '.zircon/zr-language'
        folder.mkdir(parents=True)
        (folder / 'interfaces.json').write_bytes(catalog('combine'))
        probe(root, True, 'utf-16')
        (root / 'src/main.zr').write_text(SOURCE)
        probe(root, True, 'utf-8')
        probe(root, False, 'utf-16')

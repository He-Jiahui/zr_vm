const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');
const { StdioProtocolClient } = require('./stdio_protocol_client');

async function main() {
    const [server, cli, scratch] = process.argv.slice(2);
    const root = fs.mkdtempSync(path.join(scratch, 'zr lint '));
    const run = (status, ...args) => {
        const result = spawnSync(cli, args, { cwd: root, encoding: 'utf8', timeout: 5000 });
        assert.equal(result.status, status, `${args.join(' ')}: ${result.stderr}`);
        return result.stderr;
    };
    let client;
    try {
        const source = path.join(root, 'src', 'main.zr');
        const config = path.join(root, '.zrlint');
        fs.mkdirSync(path.dirname(source));
        const text = 'fn main(): int {\r\nreturn 1; // \u{1f680}  \r\n}';
        const pretty = 'fn main(): int {\r\n  return 1; // \u{1f680}\r\n}\r\n';
        fs.writeFileSync(source, text);
        fs.writeFileSync(config, '{"tabSize":2}');
        const issues = run(1, 'lint', '--check', source);
        for (const rule of ['indentation', 'trailingWhitespace', 'finalNewline']) {
            assert.ok(issues.includes(`zrlint.${rule}`), issues);
        }
        assert.equal(fs.readFileSync(source, 'utf8'), text);
        run(2, 'lint', '--fix', '--check', source);
        run(0, 'lint', '--fix');
        assert.equal(fs.readFileSync(source, 'utf8'), pretty);
        run(0, 'lint', 'src');
        run(0, 'lint', source, '--fix');
        assert.equal(fs.readFileSync(source, 'utf8'), pretty);
        const nested = path.join(root, 'src', '.zrlint');
        fs.writeFileSync(nested, '{"insertSpaces":false,"insertFinalNewline":false,"trimTrailingWhitespace":false}');
        fs.writeFileSync(source, text);
        run(0, 'fmt', source);
        assert.equal(fs.readFileSync(source, 'utf8'), text.replace('return', '\treturn'));
        fs.writeFileSync(path.join(root, 'team.zrlint'), '{"tabSize":2,"maxLineLength":10}');
        assert.match(run(1, 'lint', '--config', 'team.zrlint', '--fix', source), /zrlint.maxLineLength/);
        assert.equal(fs.readFileSync(source, 'utf8'), pretty);
        for (const invalid of ['[]', '{}x', '{"tabSize":0}', '{"tabSize":02}', '{"tabSize":2.}',
            '{"tabSize":2,"tabSize":4}', '{"unknown":false}', '{"insertSpaces":1}',
            '{"tabSize\\u0000":4}', '{"tabSize":4,}', '{}\0', ' '.repeat(65537)]) {
            fs.writeFileSync(nested, invalid);
            assert.match(run(1, 'lint', '--fix', source), /\.zrlint/);
            assert.equal(fs.readFileSync(source, 'utf8'), pretty);
        }
        fs.unlinkSync(nested);
        const literal = path.join(root, 'src', 'literal.zr');
        const original = 'let t = `hello  \n   world  \n}`;\n/* {\n   }  \n*/\n' +
            'let s = "escaped\\\n  x=y,z";\n';
        fs.writeFileSync(literal, original);
        run(0, 'lint', '--fix', literal);
        assert.equal(fs.readFileSync(literal, 'utf8'), original);
        const tight = 'let a=call(1,2,"x=y,z"); // x=y,z\nif (a==2) { a+=1; }\nlet f=(x)=>x>=2;\n';
        fs.writeFileSync(literal, tight);
        const spacing = run(1, 'lint', literal);
        assert.match(spacing, /zrlint.spaceAfterComma/);
        assert.match(spacing, /zrlint.spaceAroundAssignment/);
        run(0, 'lint', '--fix', literal);
        assert.equal(fs.readFileSync(literal, 'utf8'),
            'let a = call(1, 2, "x=y,z"); // x=y,z\nif (a==2) { a+=1; }\nlet f = (x)=>x>=2;\n');
        run(0, 'lint', literal);

        const uri = pathToFileURL(source).href;
        const textDocument = { uri };
        const rootUri = pathToFileURL(root).href;
        client = new StdioProtocolClient(server);
        const request = (method, params) => client.requestWithId(method, params, 5000).promise;
        await request('initialize', { processId: null, rootUri, workspaceFolders: [{ uri: rootUri, name: 'lint' }], capabilities: {} });
        client.notify('initialized', {});
        client.notify('textDocument/didOpen', { textDocument: { uri, languageId: 'zr', version: 1, text } });
        const push = () => client.waitForNotification('textDocument/publishDiagnostics', 5000);
        const lint = items => items.filter(item => String(item.code).startsWith('zrlint.'));
        const first = await push();
        assert.equal(lint(first.diagnostics).length, 3, JSON.stringify(first));
        const report = await request('textDocument/diagnostic', { textDocument });
        assert.deepEqual(lint(report.items), lint(first.diagnostics));
        const trailing = report.items.find(item => item.code === 'zrlint.trailingWhitespace');
        assert.deepEqual(trailing.range.start, { line: 1, character: 'return 1; // \u{1f680}'.length });
        const actions = await request('textDocument/codeAction', { textDocument, range: trailing.range,
            context: { diagnostics: [trailing], only: ['quickfix'] } });
        assert.ok(actions.some(action => action.title === 'Remove trailing whitespace'), JSON.stringify(actions));
        const all = await request('textDocument/codeAction', { textDocument, range: trailing.range,
            context: { diagnostics: [], only: ['source.fixAll.zr'] } });
        assert.deepEqual(all.map(action => action.kind), ['source.fixAll.zr']);
        const fix = all[0].edit;
        assert.equal((fix.documentChanges?.[0].edits ?? fix.changes[uri])[0].newText, pretty);
        const options = { tabSize: 8, insertSpaces: false };
        const edits = await request('textDocument/formatting', { textDocument, options });
        assert.equal(edits[0].newText, pretty);
        const range = await request('textDocument/rangeFormatting', { textDocument, options, range: trailing.range });
        assert.equal(range[0].newText, pretty.split('\r\n')[1] + '\r\n');
        const notifyConfig = type => client.notify('workspace/didChangeWatchedFiles', {
            changes: [{ uri: pathToFileURL(config).href, type }],
        });
        fs.writeFileSync(config, '{"tabSize":false}');
        notifyConfig(2);
        assert.equal(lint((await push()).diagnostics)[0].code, 'zrlint.config');
        assert.deepEqual(await request('textDocument/formatting', { textDocument, options }), []);
        fs.unlinkSync(config);
        notifyConfig(3);
        assert.equal(lint((await push()).diagnostics).length, 0);
        const cleared = await request('textDocument/diagnostic', { textDocument, previousResultId: report.resultId });
        assert.equal(cleared.kind, 'full');
        assert.equal(lint(cleared.items).length, 0);
        assert.equal(fs.readFileSync(source, 'utf8'), pretty);
    } finally {
        try { await client?.terminate(); } finally { fs.rmSync(root, { recursive: true, force: true }); }
    }
}

main().catch(error => { console.error(error); process.exitCode = 1; });

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { StdioProtocolClient } = require('./stdio_protocol_client');

async function main() {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'zr-import-probe-'));
    const uri = file => pathToFileURL(path.join(root, file)).toString();
    let client;
    try {
        fs.writeFileSync(path.join(root, 'plugin.zrp'), JSON.stringify({
            name: 'probe', source: '.', binary: 'bin', entry: 'main',
        }));
        const text = 'let host = import("host");\n' + Array.from({ length: 12 }, (_, i) =>
            `pub fn use${i}(): int { return host.value(); }\n`).join('');
        const broken = 'let api = import("missing_api");\npub fn value(): int { return api.read(); }\n';
        fs.writeFileSync(path.join(root, 'main.zr'), text);
        fs.writeFileSync(path.join(root, 'host.zr'), broken);
        // Count real compiles, not the type lookups that share a failed probe.
        const previousTrace = process.env.ZR_VM_TRACE_PROJECT_STARTUP;
        try {
            process.env.ZR_VM_TRACE_PROJECT_STARTUP = '1';
            client = new StdioProtocolClient(process.argv[2]);
        } finally {
            if (previousTrace === undefined) delete process.env.ZR_VM_TRACE_PROJECT_STARTUP;
            else process.env.ZR_VM_TRACE_PROJECT_STARTUP = previousTrace;
        }
        const request = (method, params) => client.requestWithId(method, params, 10000).promise;
        await request('initialize', {
            processId: null, rootUri: uri('.'), workspaceFolders: [{ uri: uri('.'), name: 'probe' }], capabilities: {},
            initializationOptions: { zrDeferDiagnostics: true, zrSelectedProjectUri: uri('plugin.zrp') },
        });
        client.notify('initialized', {});
        const textDocument = { uri: uri('main.zr') };
        client.notify('textDocument/didOpen', { textDocument: { ...textDocument, languageId: 'zr', version: 1, text } });
        const symbols = await request('textDocument/documentSymbol', { textDocument });
        assert(symbols.some(s => s.name === 'use11'));
        const initial = await request('textDocument/diagnostic', { textDocument });
        assert(initial.items.some(item => item.message.includes("import metadata for module 'host'")),
            'a failed probe must still produce a structured diagnostic');
        client.notify('textDocument/didOpen', { textDocument: {
            uri: uri('host.zr'), languageId: 'zr', version: 1, text: 'pub fn value(): int { return 42; }\n',
        } });
        client.notify('textDocument/didChange', {
            textDocument: { ...textDocument, version: 2 }, contentChanges: [{ text: text + '\n' }],
        });
        const fixed = await request('textDocument/diagnostic', { textDocument, previousResultId: initial.resultId });
        assert.equal(fixed.kind, 'full');
        assert.deepEqual(fixed.items, [], 'the unsaved dependency must be probed again');
        await client.terminate();
        const failedProbe = `source compile start name='host' len=${Buffer.byteLength(broken)}`;
        assert.equal(client.stderr().split(failedProbe).length - 1, 1,
            'the 12 uses of the same failed import must share the probe within one analysis');
        assert.doesNotMatch(client.stderr(), /compiler_error|Compilation error at statement|Compilation Summary/);
    } finally {
        try { if (client && !client.closed) { await client.terminate(); } }
        finally { fs.rmSync(root, { recursive: true, force: true }); }
    }
}

main().catch(error => { console.error(error); process.exitCode = 1; });

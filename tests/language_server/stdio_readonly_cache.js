const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { execFile } = require('child_process');
const run = require('util').promisify(execFile);
const { pathToFileURL } = require('url');
const { StdioProtocolClient } = require('./stdio_protocol_client');

async function main() {
    const [server, cli] = process.argv.slice(2);
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'zr-cache-reader-'));
    const project = path.join(root, 'test.zrp');
    const source = path.join(root, 'src', 'main.zr');
    const lib = path.join(root, 'src', 'lib.zr');
    const cache = path.join(root, '.zrcache');
    const uri = pathToFileURL(project).href;
    delete process.env.ZR_VM_NO_CACHE;
    delete process.env.ZR_VM_CACHE_DIR;
    const client = new StdioProtocolClient(server);
    const request = (method, params) => client.requestWithId(method, params, 10000).promise;
    const modules = async (includeBytecodeMetadata = true) => {
        const rows = await request('zr/projectModules', { uri, includeBytecodeMetadata });
        const entry = rows.find(row => row.moduleName === 'main');
        const dependency = rows.find(row => row.moduleName === 'lib');
        assert(entry && dependency, JSON.stringify(rows));
        return { entry, dependency };
    };
    try {
        fs.mkdirSync(path.dirname(source));
        fs.writeFileSync(project, JSON.stringify({name:'cache_test', source:'src', binary:'bin', entry:'main'}));
        fs.writeFileSync(source, 'let lib = import("lib"); return lib.value();\n');
        fs.writeFileSync(lib, 'pub fn value(): int { return 7; }\n');
        await request('initialize', { processId: null, rootUri: pathToFileURL(root).href, capabilities: {} });
        client.notify('initialized', {});
        assert.strictEqual((await modules()).entry.compiledInterfaceHash, undefined);
        assert(!fs.existsSync(cache), 'LSP created a cache on miss');

        // Independent processes race on the same pair of output paths. The subsequent warm reader must
        // validate and reuse a complete entry, including the importer's transitive dependency stamp.
        const runRelative = () => run(cli, ['test.zrp'], {cwd:root});
        const cold = await Promise.all([runRelative(), runRelative(), runRelative()]);
        for (const result of cold) assert.strictEqual(result.stdout.trim(), '7');
        await runRelative();
        // The same cache entry must survive switching from the CLI's relative path to an absolute editor URI.
        const warm = await run(cli, [project], { env: {...process.env, ZR_VM_TRACE_PROJECT_STARTUP:'1'} });
        assert(warm.stderr.includes('bytecode cache hit: main'), warm.stderr);
        const valid = await modules();
        assert.match(valid.entry.compiledInterfaceHash, /^[0-9a-f]{16}$/);
        assert(valid.dependency.compiledExportCount > 0, JSON.stringify(valid));
        assert.strictEqual((await modules(false)).dependency.compiledExportCount, undefined);
        const manifest = fs.readFileSync(project, 'utf8');
        fs.writeFileSync(project, manifest + '\n');
        assert.strictEqual((await modules()).entry.compiledInterfaceHash, undefined);
        fs.writeFileSync(project, manifest);

        const tag = fs.readdirSync(cache).find(p => fs.statSync(path.join(cache, p)).isDirectory());
        const image = path.join(cache, tag, 'main.zro');
        const bytes = fs.readFileSync(image);
        fs.writeFileSync(image, 'truncated');
        assert.strictEqual((await modules()).entry.compiledInterfaceHash, undefined);
        assert.strictEqual(fs.readFileSync(image, 'utf8'), 'truncated', 'LSP repaired a corrupt image');
        fs.writeFileSync(image, bytes);
        const before = fs.readFileSync(lib, 'utf8');
        fs.writeFileSync(lib, before.replace('7', '8'));
        const stale = await modules();
        assert.strictEqual(stale.entry.compiledInterfaceHash, undefined);
        assert.strictEqual(stale.dependency.compiledExportCount, undefined);
        fs.writeFileSync(lib, before);
        assert.strictEqual((await modules()).entry.compiledInterfaceHash, valid.entry.compiledInterfaceHash);
        client.notify('textDocument/didOpen', {textDocument:{uri:pathToFileURL(lib).href,
            languageId:'zr', version:1, text:before.replace('7', '9')}});
        const overlaid = await modules();
        assert.strictEqual(overlaid.entry.compiledInterfaceHash, undefined);
        assert.strictEqual(overlaid.dependency.compiledExportCount, undefined);
        await request('shutdown', {});
        client.notify('exit', {});
        assert.strictEqual(await client.waitForExit(5000), 0);
    } finally {
        await client.terminate();
        fs.rmSync(root, {recursive:true, force:true});
    }
}
main().catch(error => { console.error(error); process.exitCode = 1; });

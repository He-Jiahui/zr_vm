// Runs the command line that Emscripten built, the way an engine cooks scripts for a page:
// it compiles a project against a linked-in host module and writes ordinary files.
// Usage: node <this> <zr_vm_cli.js> <zr_vm_runtime.js>
'use strict';

const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const FIXTURE = path.join(__dirname, 'fixtures', 'cli');
const [cli, runtime] = process.argv.slice(2).map((name) => path.resolve(name));

function run(cwd, ...args) {
    const result = spawnSync(process.execPath, [cli, ...args], { cwd, encoding: 'utf8' });
    const output = result.stdout + result.stderr;
    assert.equal(result.status, 0, `${args.join(' ')}\n${output}`);
    return output;
}

async function main() {
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'zr-wasm-cli-'));
    try {
        fs.cpSync(FIXTURE, directory, { recursive: true });
        const project = path.join(directory, 'tool.zrp');
        run(directory, '--compile', project, '--intermediate');
        const artifact = fs.readFileSync(path.join(directory, 'bin', 'main.zro'));
        assert(fs.existsSync(path.join(directory, 'bin', 'main.zri')));

        // Only the compiled file is left.
        fs.rmSync(path.join(directory, 'src'), { recursive: true });
        assert.match(run(directory, '--project', project, '-m', 'main', '--execution-mode', 'binary'), /scaled 70/);

        // The page's module has no host_demo, so it gets a script that needs no host module.
        const plain = path.join(directory, 'plain');
        const source = fs.readFileSync(path.join(__dirname, 'fixtures', 'result.zr'), 'utf8');
        fs.mkdirSync(path.join(plain, 'src'), { recursive: true });
        fs.writeFileSync(path.join(plain, 'src', 'result.zr'), `module result;\n${source}`);
        fs.writeFileSync(path.join(plain, 'plain.zrp'),
            JSON.stringify({ name: 'plain', source: 'src', binary: 'bin', entry: 'result' }));
        run(plain, '--compile', path.join(plain, 'plain.zrp'));
        const compiled = fs.readFileSync(path.join(plain, 'bin', 'result.zro'));

        const vm = await require(runtime)();
        assert.equal(vm._ZrWasmRuntime_PointerBytes(), 4);
        const bytes = vm._malloc(compiled.length);
        vm.HEAPU8.set(compiled, bytes);
        const text = vm.ccall('ZrWasmRuntime_RunArtifact', 'number', ['number', 'number', 'string'],
            [bytes, compiled.length, 'result']);
        const result = JSON.parse(vm.UTF8ToString(text));
        assert.equal(result.status, 'ok', JSON.stringify(result));
        assert.equal(result.value, 'fib=610 total=16 spare=2 wide=12884901888');
        console.log(`PASS cli: main.zro=${artifact.length} bytes`);
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
}

main().catch((error) => {
    console.error(error);
    process.exitCode = 1;
});

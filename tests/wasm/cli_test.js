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

        // Only the compiled file is left, and the page's module accepts its pointer width.
        fs.rmSync(path.join(directory, 'src'), { recursive: true });
        assert.match(run(directory, '--project', project, '-m', 'main', '--execution-mode', 'binary'), /scaled 70/);
        const vm = await require(runtime)();
        assert.equal(vm._ZrWasmRuntime_PointerBytes(), 4);
        const bytes = vm._malloc(artifact.length);
        vm.HEAPU8.set(artifact, bytes);
        const text = vm.ccall('ZrWasmRuntime_RunArtifact', 'number', ['number', 'number', 'string'],
            [bytes, artifact.length, 'main']);
        const result = JSON.parse(vm.UTF8ToString(text));
        // This module has no host_demo, so the script can't finish, but its file must load.
        assert.notEqual(result.status, 'load_error', JSON.stringify(result));
        console.log(`PASS cli: main.zro=${artifact.length} bytes`);
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
}

main().catch((error) => {
    console.error(error);
    process.exitCode = 1;
});

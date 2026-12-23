// Runs each fixture in the wasm32 runtime and in the native reference program,
// then requires the same outcome. Usage: node <this> <zr_vm_runtime.js> <reference>
const assert = require('node:assert');
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const FIXTURES = ['result', 'number', 'thrown', 'gc_loop'];

async function main() {
    const [modulePath, referencePath] = process.argv.slice(2);
    assert(modulePath && referencePath, 'expected the runtime module and the reference program');
    const runtime = await require(path.resolve(modulePath))();
    const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'zr-wasm-parity-'));

    /** Copies bytes into wasm memory, runs them and frees both allocations. */
    const run = (bytes, name) => {
        const pointer = runtime._malloc(bytes.length);
        assert(pointer, 'out of wasm memory');
        runtime.HEAPU8.set(bytes, pointer);
        const text = runtime.ccall('ZrWasmRuntime_RunArtifact', 'number',
            ['number', 'number', 'string'], [pointer, bytes.length, name]);
        runtime._free(pointer);
        assert(text, 'runtime returned no result');
        const result = JSON.parse(runtime.UTF8ToString(text));
        runtime.ccall('ZrWasmRuntime_FreeText', null, ['number'], [text]);
        return result;
    };

    try {
        assert.strictEqual(runtime.ccall('ZrWasmRuntime_PointerBytes', 'number', [], []), 4);
        for (const name of FIXTURES) {
            const fixture = path.join(__dirname, 'fixtures', `${name}.zr`);
            const nativeArtifact = path.join(scratch, `${name}.zro`);
            const native = JSON.parse(execFileSync(
                path.resolve(referencePath), [fixture, name, nativeArtifact], { encoding: 'utf8' }));

            const compiled = runtime.ccall('ZrWasmRuntime_Compile', 'number',
                ['string', 'string', 'string'], [fs.readFileSync(fixture, 'utf8'), name, `/${name}.zro`]);
            assert.strictEqual(compiled, 1, `${name}: wasm compile failed`);
            const heapBytes = runtime.HEAPU8.length;
            const started = performance.now();
            const wasm = run(runtime.FS.readFile(`/${name}.zro`), name);
            const elapsed = performance.now() - started;

            for (const field of ['status', 'type', 'value', 'error']) {
                assert.strictEqual(wasm[field], native[field], `${name}: ${field} differs from native`);
            }
            if (name === 'thrown') assert.match(wasm.error, /boom/);
            if (name === 'gc_loop') {
                assert(wasm.collections > 0 && native.collections > 0, 'gc_loop must collect on both sides');
                // The loop drops over 30 MiB, so keeping it all would have to grow the heap.
                assert(heapBytes < 32 * 1024 * 1024, 'gc_loop no longer outgrows the initial heap');
                assert.strictEqual(runtime.HEAPU8.length, heapBytes, 'gc_loop retained dropped objects');
            }
            // A desktop artifact has 64-bit frame layouts and must fail cleanly, not misread.
            const foreign = run(fs.readFileSync(nativeArtifact), name);
            assert.strictEqual(foreign.status, 'load_error', `${name}: accepted a 64-bit artifact`);
            console.log(`PASS ${name}: ${wasm.status} ${wasm.type} ${JSON.stringify(wasm.value)} ` +
                `collections=${wasm.collections}/${native.collections} run=${elapsed.toFixed(1)}ms`);
        }
    } finally {
        fs.rmSync(scratch, { recursive: true, force: true });
    }
}

main().catch((error) => {
    console.error(error);
    process.exitCode = 1;
});

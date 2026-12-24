// Connects a wasm32-unknown-unknown Rust module to the VM module and runs its checks.
// Usage: node <this> <zr_vm_runtime.js> <zr_vm_browser_binding_test.wasm>
const assert = require('node:assert');
const fs = require('node:fs');
const path = require('node:path');

const BRIDGE = path.join(__dirname, '..', '..', 'zr_vm_rust_binding', 'web', 'zr_vm_browser.js');
const CALLS = 100_000;

async function main() {
    const [modulePath, rustPath] = process.argv.slice(2);
    assert(modulePath && rustPath, 'expected the runtime module and the Rust module');
    // The bridge is a browser module in a .js file, so load its text as one.
    const source = fs.readFileSync(BRIDGE, 'utf8');
    const bridge = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const vm = await require(path.resolve(modulePath))();

    // Every function of the C API is forwarded, except the two that take a Rust allocator.
    const functions = Object.keys(vm).filter((name) => name.startsWith('_ZrRustBinding_')).map((name) => name.slice(1));
    assert(functions.length > 80, `only ${functions.length} functions exported`);
    const missing = functions.filter((name) => !(name in bridge) && !name.endsWith('Ex'));
    assert.deepStrictEqual(missing, []);

    const rustModule = await WebAssembly.instantiate(fs.readFileSync(rustPath), { './zr_vm_browser.js': bridge });
    const rust = rustModule.instance.exports;
    const message = () => Buffer.from(rust.memory.buffer, rust.message(), rust.message_length()).toString('utf8');
    const check = (name, ...args) => {
        let passed;
        try {
            passed = rust[name](...args);
        } catch (error) {
            throw new Error(`${name}: ${message() || error.stack}`);
        }
        assert(passed, `${name}: ${message()}`);
    };

    assert(!rust.connected());
    bridge.connect(vm, rust);
    assert(rust.connected());
    assert.throws(() => bridge.connect(vm, rust), /already connected/);
    check('run');

    check('prepare_calls');
    check('script_calls', 1000);
    const start = performance.now();
    check('script_calls', CALLS);
    const nanoseconds = (performance.now() - start) * 1e6 / CALLS;
    console.log(`PASS browser binding: ${functions.length} functions, ${nanoseconds.toFixed(0)} ns per host call`);
}

main().catch((error) => {
    console.error(error);
    process.exitCode = 1;
});

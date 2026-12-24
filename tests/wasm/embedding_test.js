// Checks that C code linked in with ZR_WASM_EMBEDDING_SOURCES can use the VM and be called.
'use strict';

const assert = require('node:assert/strict');
const path = require('node:path');

async function main() {
    const createZrRuntimeModule = require(path.resolve(process.argv[2]));
    const vm = await createZrRuntimeModule();
    const entity = 9007199254740993n; // Not exact as a JavaScript number.
    assert.equal(vm._zr_wasm_embedding_probe(entity), entity);
    console.log('PASS embedding');
}

main().catch((error) => {
    console.error(error);
    process.exit(1);
});

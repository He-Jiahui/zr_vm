// Compiles a project in one runtime, then runs it in a fresh one that holds only the
// project file and .zro files, the way a page does after fetching them.
// Usage: node <this> <zr_vm_runtime.js>
const assert = require('node:assert');
const fs = require('node:fs');
const path = require('node:path');

const FIXTURE = path.join(__dirname, 'fixtures', 'project');
const PROJECT = '/game/game.zrp';
const SOURCES = ['src/main.zr', 'src/game/score.zr'];
const ARTIFACTS = ['bin/main.zro', 'bin/game/score.zro'];
const OK = 0;
const NOT_FOUND = 3;
const RUNTIME_ERROR = 7;
const BINARY_MODE = 1;

/** One VM module with the few helpers a page needs around the C API. */
class Host {
    constructor(module) {
        this.module = module;
        this.scaled = [];
    }

    view() {
        return new DataView(this.module.HEAPU8.buffer);
    }

    /** Allocates wasm32 words; the test process ends before leaks matter. */
    words(...values) {
        const pointer = this.module._malloc(Math.max(4, values.length * 4));
        assert(pointer, 'out of wasm memory');
        values.forEach((value, index) => this.view().setUint32(pointer + index * 4, value, true));
        return pointer;
    }

    text(value) {
        const bytes = Buffer.from(value + '\0', 'utf8');
        const pointer = this.module._malloc(bytes.length);
        assert(pointer, 'out of wasm memory');
        this.module.HEAPU8.set(bytes, pointer);
        return pointer;
    }

    write(name, bytes) {
        const target = path.posix.join('/game', name);
        this.module.FS.mkdirTree(path.posix.dirname(target));
        this.module.FS.writeFile(target, bytes);
    }

    lastError() {
        const pointer = this.module._malloc(516);
        this.module._ZrRustBinding_GetLastErrorInfo(pointer);
        return this.module.UTF8ToString(pointer + 4);
    }

    /** Calls a function whose last parameter returns a handle. */
    create(name, ...args) {
        const out = this.words(0);
        const status = this.module['_ZrRustBinding_' + name](...args, out);
        assert.strictEqual(status, OK, `${name}: ${this.lastError()}`);
        return this.view().getUint32(out, true);
    }

    check(name, ...args) {
        const status = this.module['_ZrRustBinding_' + name](...args);
        assert.strictEqual(status, OK, `${name}: ${this.lastError()}`);
    }

    /** Registers host_demo.scale(points), which multiplies by ten in JavaScript. */
    registerHostModule(runtime) {
        const visitor = this.module.addFunction((argument, out) =>
            this.module._ZrRustBinding_NativeArgumentView_ReadInt(argument, out), 'iii');
        const callback = this.module.addFunction((context, userData, outResult) => {
            const points = this.module._malloc(8);
            const status = this.module._ZrRustBinding_NativeCallContext_WithArgument(context, 0, visitor, points);
            if (status !== OK) return status;
            this.scaled.push([userData, this.view().getBigInt64(points, true)]);
            return this.module._ZrRustBinding_Value_NewInt(this.view().getBigInt64(points, true) * 10n, outResult);
        }, 'iiii');
        const builder = this.create('NativeModuleBuilder_New', this.text('host_demo'));
        const parameter = this.words(this.text('points'), this.text('int'), 0);
        // ZrRustBindingNativeFunctionDescriptor; both argument counts share the second word.
        this.check('NativeModuleBuilder_AddFunction', builder, this.words(
            this.text('scale'), 1 | (1 << 16), callback, 42, 0, this.text('int'), 0, parameter, 1, 0, 0, 0));
        const module = this.create('NativeModuleBuilder_Build', builder);
        this.check('NativeModuleBuilder_Free', builder);
        const registration = this.create('Runtime_RegisterNativeModule', runtime, module);
        this.check('NativeModule_Free', module);
        return registration;
    }

    callText(session, moduleName, exportName, ...args) {
        const result = this.create('ProjectSession_CallModuleExport', session,
            this.text(moduleName), this.text(exportName), this.words(...args), args.length);
        const buffer = this.module._malloc(256);
        this.check('Value_ReadString', result, buffer, 256);
        this.check('Value_Free', result);
        return this.module.UTF8ToString(buffer);
    }

    /** Status of a call that must fail. */
    callStatus(session, moduleName, exportName) {
        return this.module._ZrRustBinding_ProjectSession_CallModuleExport(session,
            this.text(moduleName), this.text(exportName), 0, 0, this.words(0));
    }
}

async function main() {
    const modulePath = process.argv[2];
    assert(modulePath, 'expected the runtime module');
    const createModule = require(path.resolve(modulePath));
    const read = (name) => fs.readFileSync(path.join(FIXTURE, name));

    const builder = new Host(await createModule());
    for (const name of ['game.zrp', ...SOURCES]) builder.write(name, read(name));
    const buildRuntime = builder.create('Runtime_NewStandard', 0);
    builder.registerHostModule(buildRuntime);
    const buildWorkspace = builder.create('Project_Open', builder.text(PROJECT));
    const compiled = builder.create('Project_Compile', buildRuntime, buildWorkspace, builder.words(0));
    const counts = [builder.words(0), builder.words(0), builder.words(0)];
    builder.check('CompileResult_GetCounts', compiled, ...counts);
    assert.strictEqual(builder.view().getUint32(counts[0], true), SOURCES.length);
    const artifacts = ARTIFACTS.map((name) => [name, builder.module.FS.readFile(`/game/${name}`)]);

    const page = new Host(await createModule());
    page.write('game.zrp', read('game.zrp'));
    for (const [name, bytes] of artifacts) page.write(name, bytes);
    assert(!page.module.FS.analyzePath('/game/src').exists, 'the page must not hold sources');
    const runtime = page.create('Runtime_NewStandard', 0);
    const registration = page.registerHostModule(runtime);
    const workspace = page.create('Project_Open', page.text(PROJECT));
    const session = page.create('ProjectSession_Start', runtime, workspace, page.words(BINARY_MODE, 0, 0, 0));

    // Both modules keep their state between calls, and the host function sees each one.
    const five = page.create('Value_NewInt', 5n);
    assert.strictEqual(page.callText(session, 'main', 'update', five), 'frame 1 score 50');
    assert.strictEqual(page.callText(session, 'main', 'update', five), 'frame 2 score 100');
    assert.deepStrictEqual(page.scaled, [[42, 5n], [42, 5n]]);

    // A script error returns to the page, and the session goes on.
    assert.strictEqual(page.callStatus(session, 'main', 'fail'), RUNTIME_ERROR);
    assert.match(page.lastError(), /main\.fail/);
    assert.strictEqual(page.callStatus(session, 'main', 'missing'), NOT_FOUND);
    assert.strictEqual(page.callText(session, 'main', 'update', five), 'frame 3 score 150');

    page.check('Value_Free', five);
    page.check('ProjectSession_Free', session);
    page.check('ProjectWorkspace_Free', workspace);
    page.check('RuntimeNativeModuleRegistration_Free', registration);
    page.check('Runtime_Free', runtime);

    // Without its imported module the project must fail to start instead of trapping.
    const partial = new Host(await createModule());
    partial.write('game.zrp', read('game.zrp'));
    partial.write(...artifacts[0]);
    const partialRuntime = partial.create('Runtime_NewStandard', 0);
    partial.registerHostModule(partialRuntime);
    const partialWorkspace = partial.create('Project_Open', partial.text(PROJECT));
    assert.strictEqual(partial.module._ZrRustBinding_ProjectSession_Start(partialRuntime, partialWorkspace,
        partial.words(BINARY_MODE, 0, 0, 0), partial.words(0)), RUNTIME_ERROR);
    console.log(`PASS project: ${artifacts.map(([name, bytes]) => `${name}=${bytes.length}`).join(' ')} bytes`);
}

main().catch((error) => {
    console.error(error);
    process.exitCode = 1;
});

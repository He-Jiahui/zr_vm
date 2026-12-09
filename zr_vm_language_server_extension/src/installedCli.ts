import * as fs from 'node:fs';
import * as path from 'node:path';

export function isExecutableFile(candidate: string): boolean {
    try {
        if (!fs.statSync(candidate).isFile()) return false;
        fs.accessSync(candidate, process.platform === 'win32' ? fs.constants.F_OK : fs.constants.X_OK);
        return true;
    } catch { return false; }
}

export function findInstalledCli(search: string): string | undefined {
    const dirs = search.split(path.delimiter).map(entry => entry.replace(/^"(.*)"$/, '$1')).filter(dir => path.isAbsolute(dir));
    const suffix = process.platform === 'win32' ? '.exe' : '';
    for (const name of ['zr', 'zr_vm_cli']) {
        for (const dir of dirs) {
            const candidate = path.join(dir, name + suffix);
            if (isExecutableFile(candidate)) return candidate;
        }
    }
    return undefined;
}

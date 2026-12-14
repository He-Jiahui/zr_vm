import * as vscode from 'vscode';

// Read only the fixed config name above an open source, within its workspace.
export async function readWebLintConfig({ uri }: { uri: string }): Promise<string | null> {
    const source = vscode.workspace.textDocuments.find(document => document.uri.toString() === uri)?.uri;
    if (!source?.path.endsWith('.zr')) { return null; }
    const folder = vscode.workspace.getWorkspaceFolder(source);
    if (!folder) { return null; }
    let directory = vscode.Uri.joinPath(source, '..');
    while (directory.path.length >= folder.uri.path.length) {
        const config = vscode.Uri.joinPath(directory, '.zrlint');
        try {
            if ((await vscode.workspace.fs.stat(config)).size > 65536) { return ''; }
            const bytes = await vscode.workspace.fs.readFile(config);
            if (bytes.byteLength > 65536) { return ''; }
            return new TextDecoder('utf-8', { fatal: true }).decode(bytes);
        } catch (error) {
            if (!(error instanceof vscode.FileSystemError) || error.code !== 'FileNotFound') {
                return ''; // Invalid/unreadable configuration must not fall back to defaults.
            }
        }
        const parent = vscode.Uri.joinPath(directory, '..');
        if (directory.path === parent.path) { break; }
        directory = parent;
    }
    return null;
}

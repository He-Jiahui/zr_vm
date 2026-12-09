# Install ZR

Release archives are produced for x64 and arm64 Windows, Linux and macOS. These instructions require an actual published release with the corresponding archive; a branch build does not create one. Once a release is available, on macOS or Linux:

```sh
curl -fsSLo install-zr.sh https://github.com/He-Jiahui/zr_vm/releases/latest/download/install.sh && sh install-zr.sh
```

On Windows, use PowerShell:

```powershell
Invoke-WebRequest https://github.com/He-Jiahui/zr_vm/releases/latest/download/install.ps1 -OutFile install-zr.ps1; ./install-zr.ps1
```

Both installers compare the archive with that release's SHA-256 listing. Use `ZR_VERSION=vX.Y.Z` to select a specific release. The Unix installer uses `$HOME/.local/bin` by default (`ZR_PREFIX` changes the prefix); the Windows installer uses `%LOCALAPPDATA%/Programs/ZR/bin` (`-Prefix` changes the binary directory). Add that directory to PATH. Run `zr help` and then `zr run hello.zr`. `zr_vm_cli` remains available for existing scripts.

For packaging maintainers: build only `zr_vm_cli_executable` with static product libraries and standard providers. `scripts/distribution/release.py pack` smoke-tests the relocated CLI and includes the project and third-party notices. After all six platform archives exist, `release.py recipes` writes the hash listing and version-specific Homebrew, Scoop and winget recipes. These release assets can be imported into the corresponding personal tap/bucket or installed from the local manifest; generating them does not submit anything to an external catalog.

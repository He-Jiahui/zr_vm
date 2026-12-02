#!/bin/sh
# Install one official release under the current user's prefix.
set -eu
base=https://github.com/He-Jiahui/zr_vm/releases
if [ -n "${ZR_VERSION:-}" ]; then tag=$ZR_VERSION; else
    latest=$(curl --proto '=https' --proto-redir '=https' -fsSL -o /dev/null -w '%{url_effective}' "$base/latest")
    tag=${latest##*/}
fi
case "$tag" in v[0-9]*.[0-9]*.[0-9]*) ;; *) echo 'No installable ZR release was found.' >&2; exit 1;; esac
case "$tag" in *[!A-Za-z0-9.-]*) echo 'Invalid release tag' >&2; exit 1;; esac
case $(uname -s) in Darwin) os=macos;; Linux) os=linux;; *) echo 'Use the Windows PowerShell installer.' >&2; exit 2;; esac
case $(uname -m) in arm64|aarch64) arch=arm64;; x86_64|amd64) arch=x64;; *) echo 'Unsupported architecture.' >&2; exit 2;; esac
asset=zr-$tag-$os-$arch.zip
tmp=$(mktemp -d); stage=
trap 'rm -rf "$tmp"; if [ -n "$stage" ]; then rm -rf "$stage"; fi' EXIT
trap 'exit 1' HUP INT TERM
fetch() { curl --proto '=https' --proto-redir '=https' -fsSL "$base/download/$tag/$1" -o "$tmp/$1"; }
fetch "$asset"; fetch SHA256SUMS
expected=$(awk -v f="$asset" '$2==f {print $1}' "$tmp/SHA256SUMS")
if command -v sha256sum >/dev/null; then actual=$(sha256sum "$tmp/$asset"); else actual=$(shasum -a 256 "$tmp/$asset"); fi
[ "$expected" = "${actual%% *}" ] || { echo 'Release checksum mismatch' >&2; exit 1; }
prefix=${ZR_PREFIX:-"$HOME/.local"}; mkdir -p "$prefix/bin"
stage=$(mktemp -d "$prefix/bin/.zr-install.XXXXXX")
# Validate both commands before replacing either installed version.
for name in zr zr_vm_cli; do
    [ ! -d "$prefix/bin/$name" ] || { echo "Install destination is a directory: $name" >&2; exit 1; }
    unzip -p "$tmp/$asset" "$name" >"$stage/$name" && [ -s "$stage/$name" ] || { echo "Invalid release executable: $name" >&2; exit 1; }
    chmod 755 "$stage/$name"
done
for name in zr zr_vm_cli; do
    mv -f "$stage/$name" "$prefix/bin/$name"
done
printf 'Installed %s in %s/bin. Add that directory to PATH, then run zr --version.\n' "$tag" "$prefix"

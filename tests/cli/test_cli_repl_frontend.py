"""Drive the real CLI REPL pipe protocol after the frontend split."""
from __future__ import annotations

import argparse
import subprocess
import tempfile
from pathlib import Path


def run_repl(cli: Path, source: str, cwd: Path | None = None) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(
        [str(cli)],
        input=source.encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=20,
        check=False,
        cwd=None if cwd is None else str(cwd),
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)

    session = run_repl(
        cli,
        "\n".join(
            [
                ":help",
                "var seed = 2;",
                "",
                ":bindings",
                "1 +",
                "",
                "seed + 3",
                "",
                ":history",
                ":reset",
                ":bindings",
                ":search",
                ":quit",
                "",
            ]
        ),
    )
    output = session.stdout.replace(b"\r\n", b"\n")
    assert session.returncode == 0, output
    assert b"ZR VM REPL" in output, output
    assert b":bindings" in output, output
    assert b":workspace" in output, output
    assert b"seed: int" in output, output
    assert b"missing_right_operand" in output, output
    assert b"\n5\n" in output, output
    assert b"history:" in output, output
    assert b"bindings: empty" in output, output
    assert b"usage: :search <query>" in output, output

    with tempfile.TemporaryDirectory() as raw_root:
        root = Path(raw_root)
        source = root / "cell.zr"
        source.write_bytes(b"return 7;\n")
        workspace = run_repl(
            cli,
            "\n".join(
                [
                    f":workspace {root.as_posix()}",
                    ":files",
                    f":open {source.as_posix()}",
                    "",
                    ":quit",
                    "",
                ]
            ),
        )
        workspace_output = workspace.stdout.replace(b"\r\n", b"\n")
        assert workspace.returncode == 0, workspace_output
        assert b"workspace:" in workspace_output, workspace_output
        assert b"cell.zr" in workspace_output, workspace_output
        assert b"opened " in workspace_output, workspace_output
        assert b"\n7\n" in workspace_output, workspace_output

    # Redirected stdin must keep the original pipe protocol even if --tui is requested.
    tui = subprocess.run(
        [str(cli), "--tui"],
        input=b"1 + 2\n\n:quit\n",
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=20,
        check=False,
    )
    tui_output = tui.stdout.replace(b"\r\n", b"\n")
    assert tui.returncode == 0, tui_output
    assert b"TUI needs an interactive terminal" in tui_output, tui_output
    assert b"\n3\n" in tui_output, tui_output
    print("repl frontend pipe protocol: commands, bindings, history, workspace, tui fallback")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

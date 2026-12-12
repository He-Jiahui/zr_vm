"""Exercise the stdio server against different live and offline project catalogs."""

import json
from pathlib import Path
import socketserver
import subprocess
import sys
import tempfile
import threading


def catalog(name):
    return json.dumps(
        {
            "schema_version": 1,
            "modules": [
                {
                    "owning_plugin": "MathPlugin",
                    "module": {
                        "name": "zircon.math",
                        "version": "1",
                        "functions": [
                            {
                                "name": name,
                                "documentation": "fixture " + name,
                                "parameters": [],
                                "return_type": {"type_name": "Integer"},
                            }
                        ],
                        "types": [],
                    },
                }
            ],
        }
    ).encode()


class CatalogServer(socketserver.StreamRequestHandler):
    def handle(self):
        if self.rfile.readline(10) == b"manifest\n":
            self.wfile.write(catalog("live_probe") + b"\n")


def probe(root, name, via_root=False):
    text = (
        'let math = import("zircon.math");\npub fn test(): int { return math.'
        + name
        + "(); }\n"
    )
    if via_root:
        text = text.replace(
            'let math = import("zircon.math")', 'let z = import("zircon")'
        ).replace("return math.", "return z.math.")
    src = root / "src/main.zr"
    src.write_text(text)
    uri = src.as_uri()
    doc = {"uri": uri}
    pos = {"line": 1, "character": text.splitlines()[1].index(name)}
    messages = [
        ("initialize", {"rootUri": root.as_uri(), "capabilities": {}}, 1),
        ("initialized", {}, None),
        (
            "textDocument/didOpen",
            {"textDocument": dict(doc, text=text, languageId="zr", version=1)},
            None,
        ),
        ("textDocument/completion", {"textDocument": doc, "position": pos}, 2),
        (
            "textDocument/hover",
            {
                "textDocument": doc,
                "position": dict(pos, character=pos["character"] + 2),
            },
            3,
        ),
        ("shutdown", None, 4),
        ("exit", None, None),
    ]
    wire = b""
    for method, params, i in messages:
        obj = dict(jsonrpc="2.0", method=method, params=params)
        if params is None:
            del obj["params"]
        if i is not None:
            obj["id"] = i
        data = json.dumps(obj).encode()
        wire += f"Content-Length: {len(data)}\r\n\r\n".encode() + data
    result = subprocess.run([sys.argv[1]], input=wire, capture_output=True, timeout=30)
    assert result.returncode == 0, (
        result.returncode,
        result.stderr[-2000:],
        result.stdout[-2000:],
    )
    wire = result.stdout
    responses = {}
    while wire:
        head, body = wire.split(b"\r\n\r\n", 1)
        size = int(head.split(b":")[1].strip())
        o = json.loads(body[:size])
        wire = body[size:]
        responses[o.get("id")] = o
    assert "fixture " + name in json.dumps(responses[2]["result"]), responses[2]
    assert "fixture " + name in json.dumps(responses[3]["result"]), responses[3]
    print(name, "completion and hover passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        (root / "src").mkdir()
        (root / "project.zrp").write_text(
            json.dumps(
                dict(
                    manifestVersion=1,
                    name="sample",
                    version="1.0.0",
                    source="src",
                    binary="bin",
                    entry="main",
                )
            )
        )
        (root / "zircon-project.toml").touch()
        d = root / ".zircon/zr-language"
        d.mkdir(parents=True)
        (d / "interfaces.json").write_bytes(catalog("saved_probe"))
        nested = root / "scripts" / "assembly"
        (nested / "src").mkdir(parents=True)
        (nested / "project.zrp").write_bytes((root / "project.zrp").read_bytes())
        with socketserver.TCPServer(("127.0.0.1", 0), CatalogServer) as srv:
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            (d / "endpoint").write_text("127.0.0.1:" + str(srv.server_address[1]))
            probe(root, "live_probe")
            probe(nested, "live_probe", True)
            srv.shutdown()
        probe(root, "saved_probe")
        probe(nested, "saved_probe", True)

#!/usr/bin/env python3
"""The LSP types member access on the native APIs that a host publishes."""
import json
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

from lsp_host_catalog_stdio import packet

GRAPH = "studio.scene.graph"
SHAPES = "studio.shapes"


def typed(name):
    return dict(type_name=name)


def fn(name, returns, *parameters, **extra):
    return dict(name=name, return_type=typed(returns), documentation=f"{name} help",
                parameters=[dict(name=p, type_ref=typed(t), documentation=f"{p} help") for p, t in parameters],
                **extra)


def field(name, type_name):
    return dict(name=name, type_ref=typed(type_name), documentation=f"{name} help")


def catalog(position_type="Vector"):
    graph = dict(
        name=GRAPH, version="1", module_links=[dict(name="shapes", module_name=SHAPES)],
        functions=[fn("camera", "Camera"), fn("cameras", "Series<Camera>")],
        constants=[dict(name="LIMIT", value_kind="int", value="9007199254740993", type_ref=typed("int"))],
        types=[
            dict(name="Vector", prototype_kind="struct", fields=[field("x", "float"), field("y", "float")],
                 methods=[fn("length", "float")]),
            dict(name="Projection", prototype_kind="enum", fields=[], enum_value_type="int",
                 enum_members=[dict(name=n, value_kind="int", value=str(i), documentation=f"{n} help")
                               for i, n in enumerate(["Perspective", "Orthographic"])]),
            dict(name="Node", prototype_kind="class", extends=f"{SHAPES}.Shape", implements=["Labeled"],
                 fields=[field("name", "string")],
                 methods=[fn("child", "Node", ("index", "int")), fn("root", "Node", is_static=True)]),
            dict(name="Labeled", prototype_kind="interface", fields=[], methods=[fn("label", "string")]),
            dict(name="Camera", prototype_kind="class", extends="Node",
                 fields=[field("position", position_type), field("mode", "Projection")],
                 methods=[fn("zoom", "Vector", ("factor", "float"), ("steps", "int"))]),
            dict(name="Series", prototype_kind="class", generic_parameters=[dict(name="T", constraints=[])],
                 fields=[field("head", "T")], methods=[fn("first", "T")]),
        ])
    shapes = dict(name=SHAPES, version="1", functions=[], types=[
        dict(name="Shape", prototype_kind="class", fields=[field("area", "int")], methods=[])])
    studio = dict(name="studio", version="1", functions=[], types=[],
                  module_links=[dict(name="graph", module_name=GRAPH)])
    return json.dumps(dict(schema_version=1, modules=[dict(owning_plugin="studio", module=m)
                                                      for m in (studio, graph, shapes)]))


SOURCE = '''let graph = import("studio.scene.graph");
let studio = import("studio");
pub fn test(): int {
    let cam = graph.camera();
    let pos = cam.position;
    let px = cam.position.x;
    let zoomed = cam.zoom(2.0, 1);
    let len = cam.zoom(2.0, 1).length();
    let title = cam.name;
    let text = cam.label();
    let kid = cam.child(0);
    let area = cam.area;
    let list = graph.cameras();
    let one = graph.cameras().first();
    let deep = graph.cameras().first().position.y;
    let mode = graph.Projection.Orthographic;
    let linked = studio.graph.camera().position;
    let limit = graph.LIMIT;
    let top = graph.Node.root();
    return 0;
}
fn take(node: graph.Camera): float {
    return node.position.x;
}
'''
LINES = SOURCE.splitlines()

INFERRED = dict(cam="Camera", pos="Vector", px="double", zoomed="Vector", len="double", title="string", text="string",
                kid="Node", area="int", list="Series<Camera>", one="Camera", deep="double", mode="Projection",
                linked="Vector", limit="int", top="Node")

# line, name after the dot, hover kind, type or return type, documentation, module that declares it
MEMBERS = [
    (4, "position", "field", "Vector", "position help", GRAPH),
    (5, "x", "field", "float", "x help", GRAPH),
    (6, "zoom", "method", "Vector", "zoom help", GRAPH),
    (7, "length", "method", "double", "length help", GRAPH),
    (8, "name", "field", "string", "name help", GRAPH),
    (9, "label", "method", "string", "label help", GRAPH),
    (10, "child", "method", "Node", "child help", GRAPH),
    (11, "area", "field", "int", "area help", SHAPES),
    (13, "first", "method", "Camera", "first help", GRAPH),
    (14, "y", "field", "float", "y help", GRAPH),
    (15, "Orthographic", "enum member", "Projection", "Orthographic help", GRAPH),
    (15, "Projection", "enum", "Projection", "", GRAPH),
    (16, "position", "field", "Vector", "position help", GRAPH),
    (18, "root", "method", "Node", "root help", GRAPH),
    (21, "Camera", "class", "Camera", "", GRAPH),
    (22, "x", "field", "float", "x help", GRAPH),
]

CAMERA = {"position", "mode", "zoom", "name", "child", "label", "area"}
VECTOR = {"x", "y", "length"}
COMPLETIONS = [
    ("cam.", CAMERA),
    ("cam.position.", VECTOR),
    ("cam.zoom(1.0, (1)).", VECTOR),
    ("graph.cameras().", {"head", "first"}),
    ("graph.cameras().first().", CAMERA),
    ("graph.Projection.", {"Perspective", "Orthographic"}),
    ("graph.Node.", {"root"}),
    ("studio.graph.camera().position.", VECTOR),
]


class Client:
    def __init__(self, server):
        self.process = subprocess.Popen([server], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.id = 0
        self.diagnostics = []
        self.timer = threading.Timer(60, self.process.kill)
        self.timer.daemon = True
        self.timer.start()

    def notify(self, method, params=None):
        self.process.stdin.write(packet(method, params))
        self.process.stdin.flush()

    def request(self, method, params=None):
        self.id += 1
        self.process.stdin.write(packet(method, params, self.id))
        self.process.stdin.flush()
        while True:
            header = self.process.stdout.readline()
            assert header.startswith(b"Content-Length"), (method, header)
            self.process.stdout.readline()
            reply = json.loads(self.process.stdout.read(int(header.split(b":")[1])))
            if reply.get("method") == "textDocument/publishDiagnostics":
                self.diagnostics = reply["params"]["diagnostics"]
            if reply.get("id") == self.id:
                assert "error" not in reply, reply
                return reply["result"]


def main(server):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory).resolve()
        (root / "src").mkdir()
        (root / "sample.zrp").write_text(json.dumps(dict(
            manifestVersion=1, name="sample", version="1.0.0", source="src", binary="bin", entry="main")))
        saved = root / ".zircon/zr-language/interfaces.json"
        saved.parent.mkdir(parents=True)
        saved.write_text(catalog())
        script = root / "src/main.zr"
        script.write_text(SOURCE)
        document = dict(uri=script.as_uri())
        client = Client(server)

        def at(method, line, column, **extra):
            return client.request("textDocument/" + method, dict(
                textDocument=document, position=dict(line=line, character=column), **extra))

        def hover(line, column):
            value = at("hover", line, column)
            assert value, (line, column)
            return value["contents"]["value"]

        version = 1

        def change(text):
            nonlocal version
            version += 1
            client.notify("textDocument/didChange", dict(
                textDocument=dict(document, version=version), contentChanges=[dict(text=text)]))

        client.request("initialize", dict(rootUri=root.as_uri(), capabilities={}))
        client.notify("initialized", {})
        client.notify("textDocument/didOpen", dict(
            textDocument=dict(document, text=SOURCE, languageId="zr", version=version)))

        for line, text in enumerate(LINES):
            name = text.strip().split(" ")[1] if text.startswith("    let ") else None
            if name:
                value = hover(line, text.index(name))
                assert f"Type: {INFERRED[name]}\n" in value + "\n", (name, value)
        assert not client.diagnostics, client.diagnostics

        for line, name, kind, type_name, documentation, module in MEMBERS:
            column = LINES[line].rindex("." + name) + 1
            value = hover(line, column)
            assert value.startswith(f"**{kind}** `{name}`"), value
            assert type_name in value and documentation in value, value
            (target,) = at("definition", line, column)
            declared = client.request("zr/nativeDeclarationDocument", dict(uri=target["uri"]))
            assert f'native extern("{module}")' in declared, declared
            start = target["range"]["start"]
            assert declared.splitlines()[start["line"]][start["character"]:].startswith(name), (name, target)
            found = at("references", line, column, context=dict(includeDeclaration=True))
            assert target in found, (name, found)
            assert dict(uri=document["uri"], range=dict(
                start=dict(line=line, character=column),
                end=dict(line=line, character=column + len(name)))) in found, (name, found)

        column = LINES[6].index("zoom(") + len("zoom(")
        for offset, active in ((0, 0), (len("2.0, "), 1)):
            help_ = at("signatureHelp", 6, column + offset)
            (signature,) = help_["signatures"]
            assert signature["label"] == "fn zoom(factor: double, steps: int): Vector", signature
            assert "steps help" in signature["parameters"][1]["documentation"]["value"], signature
            assert help_["activeParameter"] == active, help_

        # The statement is unfinished while a member name is being typed, so the syntax tree is the previous one.
        for receiver, expected in COMPLETIONS:
            change(SOURCE.replace("    let top = graph.Node.root();", "    let top = " + receiver))
            items = at("completion", 18, len("    let top = " + receiver))
            items = items if isinstance(items, list) else items["items"]
            details = {item["label"]: item.get("detail", "") for item in items}
            assert set(details) == expected, (receiver, details)
            if "head" in details:
                assert details["head"].startswith("field Camera") and "Camera" in details["first"], details

        change(SOURCE.replace("cam.area", "cam.volume"))
        at("hover", 3, LINES[3].index("cam"))
        assert any("volume" in d["message"] for d in client.diagnostics), client.diagnostics

        # The host does not publish this module. A type from it is tried while the import error is still pending.
        change('let sound = import("studio.sound");\n'
               "pub fn play(clip: sound.Clip): int { return clip.length; }\n")
        at("hover", 1, 5)
        messages = [d["message"] for d in client.diagnostics]
        assert "failed to load import metadata for module 'studio.sound'" in messages, messages
        change(SOURCE)

        # A new description retypes the open document. Nothing was edited.
        saved.write_text(catalog(position_type="Projection"))
        client.notify("workspace/didChangeWatchedFiles", dict(changes=[dict(uri=saved.as_uri(), type=2)]))
        assert "Type: Projection" in hover(4, LINES[4].index("pos ="))
        client.request("shutdown")
        client.notify("exit")
        assert client.process.wait() == 0
        client.timer.cancel()
    print("host member types passed")


if __name__ == "__main__":
    main(sys.argv[1])

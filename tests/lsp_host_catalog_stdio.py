"""Exercise the stdio server against different live and offline project catalogs."""

import json
from itertools import count
from pathlib import Path
import socketserver
import subprocess
import sys
import tempfile
import threading
from urllib.parse import quote, unquote, urlsplit


def catalog(name, value_type="Integer"):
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
                                "parameters": [
                                    {
                                        "name": arg,
                                        "type_ref": {"type_name": value_type},
                                        "documentation": f"{name} {arg} parameter",
                                    }
                                    for arg in ("left", "right")
                                ],
                                "return_type": {"type_name": value_type},
                            }
                        ],
                        "types": [{"name": "SampleValue", "prototype_kind": "class",
                                   "documentation": "published sample type"}],
                    },
                }
            ],
        }
    ).encode()


def component_catalog(base_name, prototype="class"):
    def category(name, function, parameters, result):
        return dict(owning_plugin="zr_vm:project", module=dict(
            name=name, version="1", types=[], functions=[dict(
                name=function, parameters=[dict(name=p, type_ref=dict(type_name=t)) for p, t in parameters],
                return_type=dict(type_name=result))]))

    modules = [
        dict(owning_plugin="zr_vm:project", module=dict(
            name="zircon", version="1.0.0", functions=[], types=[dict(name=base_name, prototype_kind=prototype)])),
        category("zircon.reflection", "resolve", [("type_path", "String"), ("member_name", "String")], "Integer"),
        category("zircon.extensions", "register_system",
                 [(p, "string") for p in ("system_id", "stage_name", "module_name", "function_name")], "null"),
    ]
    return json.dumps(dict(schema_version=1, modules=modules)).encode()


class CatalogServer(socketserver.StreamRequestHandler):
    def handle(self):
        if self.rfile.readline(10) == b"manifest\n":
            self.wfile.write(self.server.payload + b"\n")


def packet(method, params=None, request_id=None):
    obj = dict(jsonrpc="2.0", method=method)
    if params is not None:
        obj["params"] = params
    if request_id is not None:
        obj["id"] = request_id
    data = json.dumps(obj).encode()
    return f"Content-Length: {len(data)}\r\n\r\n".encode() + data


def refresh_probe(root, nested, directory, server, hierarchical=False):
    # Edit one unsaved component, then refresh the catalog without further edits.
    text = '''let zircon = import("zircon");
let math = import("zircon.math");
class SampleComponent:zircon.Component {
    fn update() {
        zircon.math.live_probe(11 /* not, yet */ , 22);
        math.saved_probe(11, 22);
    }
    fn direct() {
        math.live_probe(11, 22);
    }
    fn local(math: LocalMath) {
        math.saved_probe(11);
    }
}
class LocalMath {
    pub fn saved_probe(value: int): int {
        return value;
    }
}
'''
    doc = {"uri": (nested / "src/main.zr").as_uri()}
    with subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        def send(method, params=None, request_id=None):
            proc.stdin.write(packet(method, params, request_id))
            proc.stdin.flush()
            if request_id is None:
                return
            while True:
                header = proc.stdout.readline()
                assert header.startswith(b"Content-Length:"), header
                size = int(header.split(b":")[1])
                separator = proc.stdout.readline()
                assert separator == b"\r\n", separator
                reply = json.loads(proc.stdout.read(size))
                if reply.get("id") == request_id:
                    return reply["result"]

        def changed(path, kind):
            send("workspace/didChangeWatchedFiles", {"changes": [{"uri": path.as_uri(), "type": kind}]})

        def signature_at(document, line, marker):
            position = {"line": line, "character": text.splitlines()[line].index(marker) + len(marker)}
            return send("textDocument/signatureHelp", {
                "textDocument": document, "position": position,
            }, next(ids))

        def definition(document, line, member, offset=1):
            position = {"line": line, "character": text.splitlines()[line].index(member) + offset}
            return send("textDocument/definition", {"textDocument": document, "position": position}, next(ids))

        def declaration(uri):
            return send("zr/nativeDeclarationDocument", {"uri": uri}, next(ids))

        def host_symbols(query):
            symbols = send("workspace/symbol", {"query": query}, next(ids))
            return [item for item in symbols if item["location"]["uri"].startswith("zr-decompiled:")]

        def outline(uri):
            return send("textDocument/documentSymbol", {"textDocument": {"uri": uri}}, next(ids))

        def with_identity(uri, **changes):
            identity = json.loads(unquote(urlsplit(uri).query))
            wire = json.dumps(dict(identity, **changes), separators=(",", ":"), ensure_ascii=False)
            return uri.split("?")[0] + "?" + quote(wire, safe="")

        def virtual_hover(target, offset=0):
            start = target["range"]["start"]
            return send("textDocument/hover", {
                "textDocument": {"uri": target["uri"]},
                "position": dict(start, character=start["character"] + offset),
            }, next(ids))

        def references(target, include=False):
            return send("textDocument/references", {
                "textDocument": {"uri": target["uri"]}, "position": target["range"]["start"],
                "context": {"includeDeclaration": include},
            }, next(ids)) or []

        def expect_references(target, expected):
            def key(location):
                span = location["range"]
                return (unquote(location["uri"]), span["start"]["line"], span["start"]["character"],
                        span["end"]["line"], span["end"]["character"])

            for include in (False, True):
                actual = sorted(map(key, references(target, include)))
                wanted = sorted(expected + ([key(target)] if include else []))
                assert actual == wanted, (actual, wanted)

        def occurrence(document, source, line, member, last=False):
            row = source.splitlines()[line]
            offset = row.rindex(member) if last else row.index(member)
            start = len(row[:offset].encode("utf-16-le")) // 2
            return (unquote(document["uri"]), line, start, line, start + len(member))

        def check_definition(document, line, member, value_type):
            (location,) = definition(document, line, member)
            uri = location["uri"]
            target = urlsplit(uri)
            assert target.scheme == "zr-decompiled" and target.path == "/zircon.math.zr", uri
            identity = json.loads(unquote(target.query))
            project = document["uri"].rsplit("/src/", 1)[0] + "/project.zrp"
            assert unquote(identity["project"]) == unquote(project), identity
            assert identity["origin"].startswith("zr-host-catalog:/"), identity
            content = declaration(uri)
            assert content, location
            start, end = location["range"]["start"], location["range"]["end"]
            row = content.splitlines()[start["line"]]
            assert start["line"] == end["line"] and row[start["character"]:end["character"]] == member, location
            assert f"pub fn {member}(left: {value_type}, right: {value_type}): {value_type}" in row, row
            symbols = outline(uri)
            matches = [item for item in host_symbols(member.upper()) if item["location"]["uri"] == uri]
            assert len(matches) == 1 and matches[0]["location"] == location, matches
            assert matches[0]["containerName"] == "zircon.math"
            if hierarchical:
                (module,) = symbols
                assert (module["kind"], module["name"]) == (2, "zircon.math"), module
                rows = content.splitlines()
                assert module["range"] == {"start": {"line": 0, "character": 0},
                                           "end": {"line": len(rows) - 1, "character": 1}}, module
                function, value = module["children"]
                assert (function["kind"], function["name"]) == (12, member), function
                assert function["selectionRange"] == location["range"]
                assert function["range"] == {"start": dict(start, character=row.index("pub")),
                                             "end": dict(end, character=len(row))}, function
                assert (value["kind"], value["name"]) == (5, "SampleValue"), value
                type_row = value["selectionRange"]["start"]["line"]
                assert rows[type_row].strip() == "pub class SampleValue {", rows
                assert value["range"]["end"] == {"line": type_row + 1, "character": len(rows[type_row + 1])}
            else:
                assert [(item["kind"], item["name"]) for item in symbols] == [
                    (2, "zircon.math"), (12, member), (5, "SampleValue")], symbols
                assert all(item["location"]["uri"] == uri for item in symbols)
                assert matches == [symbols[1]] and symbols[2]["containerName"] == "zircon.math"
            # No didOpen or source overlay for the generated document. Hover
            # must match the name cell, not the closed caret used by definition.
            for offset in (0, len(member) // 2, len(member) - 1):
                hover = virtual_hover(location, offset)
                assert hover and hover["range"] == location["range"], (location, hover)
                markdown = hover["contents"]["value"]
                assert f"Signature: {member}(left: {value_type}, right: {value_type}): {value_type}" in markdown, hover
                assert f"fixture {member}" in markdown, hover
            for offset in (-1, len(member), len(member) + 1):
                assert virtual_hover(location, offset) is None, (member, offset)
            return uri

        def check(name, document=doc, value_type="Integer"):
            target = None
            for line, member in [(4, "live_probe"), (5, "saved_probe")]:
                if name == member:
                    target = check_definition(document, line, member, value_type)
                else:
                    assert not definition(document, line, member), member
                start = text.splitlines()[line].index(member)
                for method, offset in [("completion", 0), ("hover", 1)]:
                    response = send("textDocument/" + method, {
                        "textDocument": document, "position": {"line": line, "character": start + offset}
                    }, next(ids))
                    result = json.dumps(response)
                    for candidate in ["live_probe", "saved_probe"]:
                        expected = candidate == name and (method == "completion" or member == name)
                        assert ("fixture " + candidate in result) == expected, (name, member, method, result[:500])
                separator = "*/ ," if line == 4 else ","
                positions = [("(", 0), ("1", 0), (separator, 1), ("2", 1)]
                if line == 4:
                    positions.append(("*/ ", 0))
                    assert not signature_at(document, line, "not,")
                for marker, index in positions:
                    help_result = signature_at(document, line, marker)
                    if member != name:
                        assert not help_result, (name, member, help_result)
                        continue
                    assert help_result and help_result["activeParameter"] == index, (member, index, help_result)
                    (signature,) = help_result["signatures"]
                    expected = f"{member}(left: {value_type}, right: {value_type}): {value_type}"
                    assert signature["label"] == expected, signature
                    assert signature["documentation"]["value"] == "fixture " + member, signature
                    assert len(signature["parameters"]) == 2, signature
                    for parameter, key in zip(signature["parameters"], ("left", "right")):
                        assert parameter["label"] == f"{key}: {value_type}", parameter
                        assert f"{member} {key} parameter" in parameter["documentation"]["value"], parameter
            shadowed = signature_at(document, 11, "11")
            assert shadowed["signatures"][0]["label"] == "fn saved_probe(value: int): int", shadowed

            local = definition(document, 11, "saved_probe")
            assert len(local) == 1 and local[0]["uri"] == document["uri"], local
            if name == "live_probe":
                assert definition(document, 8, name) == definition(document, 4, name)
            return target

        def component_bases():
            source = '''let zircon = import("zircon");
let ext = import("zircon.extensions");
class First:zircon.Component {
    fn update() {
        zircon.reflection.resolve("T", "field");
        ext.register_system("id", "update", "mod", "callback");
    }
}
class Second:zircon.Component {}
class Unrelated:other.Component {}
class Offline:zircon.SavedBase {}
let z = import("zircon");
class Aliased:z.Component {}
'''
            endpoint = directory / "endpoint"
            saved = directory / "interfaces.json"
            address, original, payload = endpoint.read_bytes(), saved.read_bytes(), server.payload

            def at(method, line, name, offset=1):
                column = source.splitlines()[line].index(name) + offset
                return send("textDocument/" + method, dict(
                    textDocument=doc, position=dict(line=line, character=column)), next(ids))

            def check_base(line, name):
                (location,) = at("definition", line, name)
                assert urlsplit(location["uri"]).path == "/zircon.zr", location
                (symbol,) = [s for s in host_symbols(name) if s["name"] == name]
                assert symbol["kind"] == 5 and symbol["location"] == location, symbol
                (module,) = outline(location["uri"])
                (child,) = [c for c in module["children"] if c["name"] == name]
                assert child["selectionRange"] == location["range"] and child["kind"] == 5
                start = source.splitlines()[line].index(name)
                for offset in (0, len(name) - 1):
                    hover = at("hover", line, name, offset)
                    assert hover and name in hover["contents"]["value"], hover
                    assert hover["range"] == dict(start=dict(line=line, character=start),
                                                  end=dict(line=line, character=start + len(name))), hover
                assert not at("prepareRename", line, name)
                return location

            try:
                saved.write_bytes(component_catalog("SavedBase"))
                server.payload = component_catalog("Component")
                changed(saved, 2)
                send("textDocument/didChange", dict(textDocument=dict(doc, version=2),
                                                     contentChanges=[dict(text=source)]))
                for line, name, category in [(4, "resolve", "zircon.reflection"),
                                             (5, "register_system", "zircon.extensions")]:
                    (target,) = at("definition", line, name)
                    assert urlsplit(target["uri"]).path == f"/{category}.zr"
                    assert any(item["label"] == name for item in at("completion", line, name, 0))
                    signature = at("signatureHelp", line, name, len(name) + 1)["signatures"][0]["label"]
                    assert signature.startswith(name + "(") and signature in at("hover", line, name)["contents"]["value"]
                    assert any(s["location"] == target for s in host_symbols(name))
                    assert outline(target["uri"])[0]["children"][0]["selectionRange"] == target["range"]
                live = check_base(2, "Component")
                assert at("definition", 8, "Component") == [live]
                assert not at("definition", 9, "Component") and not at("definition", 10, "SavedBase")
                assert at("definition", 12, "Component") == [live]
                expect_references(live, [occurrence(doc, source, i, "Component") for i in (2, 8, 12)])
                endpoint.unlink()
                changed(endpoint, 3)
                assert not at("definition", 2, "Component") and not at("hover", 2, "Component")
                assert not outline(live["uri"]) and not references(live, True)
                offline = check_base(10, "SavedBase")
                expect_references(offline, [occurrence(doc, source, 10, "SavedBase")])
                saved.write_bytes(component_catalog("SavedBase", "struct"))
                changed(saved, 2)
                assert not at("definition", 10, "SavedBase") and not at("hover", 10, "SavedBase")
                assert not references(offline, True)
                print("published class bases: hover, definition, references and socket/file refresh passed")
            finally:
                server.payload = payload
                saved.write_bytes(original)
                endpoint.write_bytes(address)

        versions = count(1)

        def partial_calls():

            def query(position):
                return send("textDocument/signatureHelp", {"textDocument": doc, "position": position}, next(ids))

            def edit(call, expected, *, parameter="", imports='let math = import("zircon.math");'):
                marked = (f'let zircon = import("zircon");\n{imports}\n'
                          'class SampleComponent:zircon.Component {\n'
                          f'    fn update({parameter}) {{\n        {call}\n    }}\n}}\n')
                prefix, suffix = marked.split("|")
                source = prefix + suffix
                version = next(versions)
                if version == 1:
                    send("textDocument/didOpen", {"textDocument": dict(
                        doc, text=source, languageId="zr", version=version)})
                else:
                    send("textDocument/didChange", {"textDocument": dict(doc, version=version),
                                                    "contentChanges": [{"text": source}]})
                position = {"line": prefix.count("\n"),
                            "character": len(prefix.rsplit("\n", 1)[1].encode("utf-16-le")) // 2}
                response = query(position)
                if expected is None:
                    assert not response, (call, response)
                    return
                assert response and response["activeParameter"] == expected, (call, response)
                (item,) = response["signatures"]
                assert item["label"] == "live_probe(left: Integer, right: Integer): Integer", item
                key = ("left", "right")[expected]
                assert f"live_probe {key} parameter" in item["parameters"][expected]["documentation"]["value"], item
                return position

            # First open has no valid previous tree. Then edit a complete call back to a prefix.
            edit("zircon.math.live_probe(|", 0)
            edit("math.live_probe(1,|", 1)
            edit("math.live_probe(1, 2|);", 1)
            edit("math.live_probe(1, |", 1)
            edit("math.live_probe(1, |);", 1)
            edit("math.live_probe(1 /* , ) */ |", 0)
            edit('math.live_probe("🐾,)" ,\n        |', 1)
            edit("math.live_probe(1, /* , | */", None)
            edit('math.live_probe("a,b|c"', None)
            edit("math.live_probe(zircon.math.live_probe(1, |", 1)
            edit("math.live_probe(zircon.math.live_probe(1, 2)|", 0)
            edit("math.live_probe(1, 2)|;", None)
            edit("math.live_probe(1, 2);|", None)
            edit("math.live_probe(1, |", None, parameter="math: LocalMath")
            edit("math.live_probe(1, |", None, imports='let math = import("zircon.unknown");')
            edit("math.live_probe(|", None, imports="")
            edit("math.missing(|", None)
            edit("zircon.math.live_probe(math.live_probe(|", None, parameter="math: LocalMath")
            edit("let math = 1; math.live_probe(|", None)
            edit("math.live_probe(1 /* , */ ,|);", 1)
            edit("math.live_probe(1, 2); math.missing(|", None)
            # Keep the incomplete buffer unchanged while the active host disappears and returns.
            caret = edit("math.live_probe(1, |", 1)
            endpoint = directory / "endpoint"
            address = endpoint.read_bytes()
            endpoint.unlink()
            changed(endpoint, 3)
            assert not query(caret)
            endpoint.write_bytes(address)
            changed(endpoint, 1)
            assert query(caret)["activeParameter"] == 1
            send("textDocument/didChange", {"textDocument": dict(doc, version=next(versions)),
                                            "contentChanges": [{"text": text}]})
            print("partial calls: cold open, edits, nested calls, dismissal and import identity passed")

        timer = threading.Timer(30, proc.kill)
        timer.start()
        ids = count(1)
        try:
            capabilities = {"textDocument": {"documentSymbol": {"hierarchicalDocumentSymbolSupport": hierarchical}}}
            send("initialize", {"rootUri": root.as_uri(), "capabilities": capabilities}, next(ids))
            send("initialized", {})
            if hierarchical:
                send("textDocument/didOpen", {"textDocument": dict(doc, text=text, languageId="zr", version=1)})
                live_uri = check_definition(doc, 4, "live_probe", "Integer")
                (category,) = host_symbols("math")
                assert category["name"] == "zircon.math" and category["location"]["uri"] == live_uri
                (root_module,) = [s for s in host_symbols("zircon") if s["name"] == "zircon"]
                (tree,) = outline(root_module["location"]["uri"])
                assert tree["selectionRange"] == root_module["location"]["range"]
                assert [(s["kind"], s["name"]) for s in tree["children"]] == [(2, "math")], tree
                assert not host_symbols("left"), "parameters are not exported symbols"
                (value,) = host_symbols("samplevalue")
                assert virtual_hover(value["location"])["range"] == value["location"]["range"]
                assert len(host_symbols("")) == 4, "only one result per published module, type and function"
                component_bases()
                send("shutdown", None, next(ids))
                send("exit")
                proc.stdin.close()
                assert proc.wait() == 0
                print("host symbols: hierarchical module, category link, type and function extents passed")
                return
            partial_calls()
            live_uri = check("live_probe")
            literal = '"zircon.math"'
            column = text.splitlines()[1].index(literal)
            source_hover = send("textDocument/hover", {
                "textDocument": doc, "position": {"line": 1, "character": column + 2},
            }, next(ids))
            assert source_hover and source_hover["range"] == {
                "start": {"line": 1, "character": column},
                "end": {"line": 1, "character": column + len(literal)},
            }, source_hover
            assert declaration(live_uri.split("?")[0]) is None
            assert declaration(live_uri.replace("zr-host-catalog", "zr-host-catalog-invalid")) is None
            for offset in (0, len("live_probe")):
                (edge,) = definition(doc, 4, "live_probe", offset)
                assert edge["uri"] == live_uri, edge
            assert not send("textDocument/prepareRename", {
                "textDocument": doc, "position": {"line": 4, "character": text.splitlines()[4].index("live_probe") + 1}
            }, next(ids))
            (live,) = definition(doc, 4, "live_probe")
            # Check the other declarations using the actual rendered rows.
            rows = declaration(live_uri).splitlines()
            for token, expected in [("zircon.math", "module <zircon.math>"),
                                    ("SampleValue", "published sample type")]:
                ((line, row),) = [(i, row) for i, row in enumerate(rows) if token in row]
                start = {"line": line, "character": row.index(token)}
                end = dict(start, character=start["character"] + len(token))
                location = {"uri": live_uri, "range": {"start": start, "end": end}}
                hover = virtual_hover(location)
                assert hover and hover["range"] == location["range"], (location, hover)
                assert expected in hover["contents"]["value"], hover
                assert virtual_hover(location, len(token)) is None
            identity = json.loads(unquote(urlsplit(live_uri).query))
            for invalid in (
                live_uri.split("?")[0],
                with_identity(live_uri, generation=str(int(identity["generation"]) + 1)),
                with_identity(live_uri, origin=identity["origin"] + "0"),
                with_identity(live_uri, project=(root / "missing.zrp").as_uri()),
            ):
                assert virtual_hover(dict(live, uri=invalid)) is None, invalid
                assert not outline(invalid), invalid
            local_hits = [occurrence(doc, text, line, "live_probe") for line in (4, 8)]
            expect_references(live, local_hits)
            for method, extra in [("prepareRename", {}), ("rename", {"newName": "rewritten"})]:
                assert not send("textDocument/" + method, {
                    "textDocument": {"uri": live_uri}, "position": live["range"]["start"], **extra
                }, next(ids))
            # Do not reuse the old declaration at the same coordinates when the
            # prior import was removed and an incomplete call retained the old AST.
            edited = text.replace('import("zircon")', 'import("otherx")').replace('22);', '')
            send("textDocument/didChange", {"textDocument": dict(doc, version=next(versions)),
                                            "contentChanges": [{"text": edited}]})
            assert not definition(doc, 4, "live_probe"), "old import leaked into edited buffer"
            assert not references(live), "fallback AST supplied stale references"
            send("textDocument/didChange", {"textDocument": dict(doc, version=next(versions)),
                                            "contentChanges": [{"text": text}]})
            # Another ZE project in the workspace has its own publication boundary.
            other = root / "other"
            (other / "src").mkdir(parents=True)
            (other / "zircon-project.toml").touch()
            settings = json.loads((nested / "project.zrp").read_bytes())
            (other / "project.zrp").write_text(json.dumps(dict(settings, name="other")))
            (other / "src/main.zr").write_text("// disk version without imports\n")
            other_doc = {"uri": (other / "src/main.zr").as_uri()}
            other_saved = other / ".zircon/zr-language/interfaces.json"
            other_saved.parent.mkdir(parents=True)
            other_saved.write_bytes(catalog("live_probe"))
            send("textDocument/didOpen", {"textDocument": dict(other_doc, text=text, languageId="zr", version=1)})
            other_uri = check("live_probe", other_doc)
            assert other_uri != live_uri
            hits = host_symbols("live_probe")
            assert sorted(item["location"]["uri"] for item in hits) == sorted([live_uri, other_uri]), hits
            # A component outside the entry graph, an open-only buffer, and a
            # nested project with the same catalog but a different owner.
            component = '''let zircon = import("zircon");
let api = import("zircon.math");
class OtherComponent:zircon.Component {
    fn update() {
        /* 🚲 */ let n = api.live_probe(1, 2) + api.live_probe(3, 4);
        // api.live_probe(1, 2);
        let label = "api.live_probe";
    }
    fn localReceiver() {
        let api = 1;
        api.live_probe(1, 2);
    }
}
'''
            src = nested / "src"
            (src / "absent.zr").write_text("// no matching import\n")
            sibling = src / "unopened.zr"
            sibling.write_text(component)
            child = src / "child"
            (child / "src").mkdir(parents=True)
            (child / "project.zrp").write_text(json.dumps(dict(settings, name="child")))
            (child / "src/main.zr").write_text(component)
            unsaved = {"uri": (src / "unsaved.zr").as_uri()}
            send("textDocument/didOpen", {"textDocument": dict(unsaved, text=component, languageId="zr", version=1)})
            extras = [occurrence(document, component, 4, "live_probe", last)
                      for document in ({"uri": sibling.as_uri()}, unsaved) for last in (False, True)]
            expect_references(live, local_hits + extras)
            # A malformed method can lose its lexical scope during parser recovery.
            send("textDocument/didChange", {"textDocument": dict(unsaved, version=2),
                                            "contentChanges": [{"text": component.replace("localReceiver", "shadow")}]})
            expect_references(live, local_hits + extras[:2])
            send("textDocument/didChange", {"textDocument": dict(unsaved, version=3),
                                            "contentChanges": [{"text": component}]})
            sibling.write_text("// no remaining uses\n")
            changed(sibling, 2)
            expect_references(live, local_hits + extras[2:])
            (other_live,) = definition(other_doc, 4, "live_probe")
            expect_references(other_live, [occurrence(other_doc, text, line, "live_probe") for line in (4, 8)])
            other_saved.write_bytes(catalog("saved_probe"))
            endpoint = directory / "endpoint"
            live_address = endpoint.read_bytes()
            endpoint.unlink()
            changed(endpoint, 3)
            saved_uri = check("saved_probe")
            print("host definition: live root and saved direct import select the declared function name")
            assert declaration(live_uri) is None
            assert not references(live, True)
            assert virtual_hover(live) is None
            assert not outline(live_uri)
            assert [item["location"]["uri"] for item in host_symbols("live_probe")] == [other_uri]
            (saved_target,) = definition(doc, 5, "saved_probe")
            # The method parameter named math at line 11 shadows the import.
            expect_references(saved_target, [occurrence(doc, text, 5, "saved_probe")])
            assert declaration(other_uri)
            assert virtual_hover(other_live), "another project's current publication was lost"
            swapped = with_identity(saved_uri, project=json.loads(unquote(urlsplit(other_uri).query))["project"])
            assert swapped != saved_uri and virtual_hover(dict(saved_target, uri=swapped)) is None
            check("live_probe", other_doc)
            changed(other_saved, 2)
            other_saved_uri = check("saved_probe", other_doc)
            saved = directory / "interfaces.json"
            saved.write_bytes(catalog("saved_probe", "Float"))
            changed(saved, 2)
            float_uri = check("saved_probe", value_type="Float")
            assert float_uri != saved_uri and declaration(saved_uri) is None
            assert not references(saved_target, True)
            assert virtual_hover(saved_target) is None
            assert not outline(saved_uri)
            assert saved_uri not in [item["location"]["uri"] for item in host_symbols("saved_probe")]
            (float_target,) = definition(doc, 5, "saved_probe")
            expect_references(float_target, [occurrence(doc, text, 5, "saved_probe")])
            saved.write_text('{"schema_version":1,"modules":[]}')
            changed(saved, 2)
            check(None)
            assert declaration(float_uri) is None
            assert not references(float_target, True)
            assert virtual_hover(float_target) is None
            assert not outline(float_uri)
            assert [item["location"]["uri"] for item in host_symbols("saved_probe")] == [other_saved_uri]
            print("host symbols: flat declaration ranges, per-project search, refresh and removal passed")
            print("host declaration hover: exact names, refreshed signatures, stale and disabled URI checks passed")
            print("host references: scoped disk and overlay calls, shadowing, read-only and stale checks passed")
            print("host definition: stale, disabled and unscoped documents rejected; nested projects isolated")
            saved.write_bytes(catalog("saved_probe"))
            changed(saved, 2)
            check("saved_probe")
            saved.unlink()
            changed(saved, 3)
            check(None)
            saved.write_bytes(catalog("saved_probe"))
            changed(saved, 1)
            check("saved_probe")
            endpoint.write_bytes(live_address)
            changed(endpoint, 1)
            check("live_probe")
            send("shutdown", None, next(ids))
            send("exit")
            proc.stdin.close()
            code = proc.wait()
            assert code == 0, code
        finally:
            timer.cancel()
            if proc.poll() is None:
                proc.kill()
    print("open component: completion, hover and signatures refreshed; nested project and local method isolated")


def probe(root, name, via_root=False):
    text = (
        'let math = import("zircon.math");\npub fn test(): int { return math.'
        + name
        + "(11, 22); }\n"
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
    wire = b"".join(packet(*message) for message in messages)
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
            srv.payload = catalog("live_probe")
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            (d / "endpoint").write_text("127.0.0.1:" + str(srv.server_address[1]))
            probe(root, "live_probe")
            probe(nested, "live_probe", True)
            refresh_probe(root, nested, d, srv, hierarchical=True)
            refresh_probe(root, nested, d, srv)
            srv.shutdown()
        probe(root, "saved_probe")
        probe(nested, "saved_probe", True)

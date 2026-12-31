#!/usr/bin/env python3
"""Run the interpreter probes as native AOT programs and compare both.

Each probe is compiled with --emit-aot-object and linked with the platform linker; no C
or LLVM source is involved. With --llvm-compiler each probe is written as LLVM text instead
and built with that clang. Both modes run in the same runner, which times only the
program. Results must match the known checksum. Use a Release build for timings.
"""
import argparse
import json
import re
import shutil
import statistics
import subprocess
import sys
from pathlib import Path

from run_interpreter_probes import expected_checksum

CASES = "calls,fib,methods,loop_lt,floatloop,closure,fields,arrays,strcat,intloop,objauto,strdrop"
# Language features that no timed probe uses, with their results. They run with --smoke.
CHECKS = {"asynctasks": 121560, "arraycalls": 931329, "arrayliterals": 585636, "autogc": 1352500, "calleechoice": 10, "caughterrors": 1111113977, "classprops": 1503500, "closuresites": 9724913, "closurereturns": 36490, "constfield": 115, "defaultargs": 752236057, "fieldsites": 61352303, "libcalls": 1461501, "manyobjects": 1188138, "methodsites": 27712156, "nestedifs": 24024, "newinstances": 293843, "numbercalls": 205891145376570, "firstfieldwrites": 786507, "importedbase": 97718, "inheritedimport": 61421, "objectliterals": 791336, "staticconstants": 14240702, "staticfields": 8461511, "packages": 428588, "operatorerrors": 15300111, "refargs": 125042736, "restspread": 1217900174, "samenames": 914211, "structreturn": 909048477, "structslots": 12305666741, "structs": 916657, "superargs": 262220, "ownmethods": 504794848, "ownvirtuals": 115650810, "propertysites": 11712130, "virtualcalls": 246921916, "virtualsites": 418809761, "openmembers": 20961285323675, "resetslots": 76135, "genericstructargs": 3501338253, "genericstructs": 7299071691, "nestedstructcalls": 630896, "structfieldmethods": 179664, "conststructmethods": 433542, "genericstructviews": 35096, "structargumentorder": 51209, "structarrays": 73787, "structelementmethods": 410555, "structproperties": 654437, "assignmentvalues": 462802, "declaredtypes": 378981, "referenceloads": 307793, "arrayelements": 42, "casts": 866358968, "generics": 427208, "interfaces": 636444, "importedtypes": 672856, "structarguments": 366602, "importedreferences": 978436, "importedstructs": 797302, "capturedstructs": 1125024, "importedlayouts": 964219, "blocknames": 993413, "nestedrefs": 366207, "propertystructs": 634759, "importedproperties": 274553, "closurereferences": 709718, "functionvalues": 274724, "constructorreferences": 853775, "referencefunctions": 358197, "loopclosures": 310999, "closeerrors": 508955, "leavetry": 669359, "genericfunctions": 388495, "importedgenerics": 780992, "importedinit": 5359926, "importedarrays": 2158950, "unionpayloads": 4815941, "nullabletypearguments": 4646642, "destructuredvalues": -13758, "nullablenumbers": 286866, "fielddefaults": 509722, "modulevalues": 918513, "enumvalues": 298939, "nullablestructs": 3979211, "importedunions": 174378, "declarationorder": 941826, "mutualtypes": 277999, "laterproperties": 715097, "destructuredimports": 644453, "importedvariadic": 965775, "importedgenerictypes": 509936, "structconstructors": 623667, "functionoverloads": 227919, "operatortypes": -753320, "variadicmethods": 358751, "genericmethods": 1734530, "constrainedmembers": 268759, "conditionalarrays": 965446, "classconstructors": 530292, "conditionaltypes": 708990, "uniontypearguments": 770259}
# The interpreter does not resume correctly after an error inside an operator.
NATIVE_ONLY = {"operatorerrors"}
LOOP_TRIPS = (20000000, 10000000, 5000000, 3000000, 2000000, 300000, 200000)


def run(command, timeout=300):
    return subprocess.run([str(c) for c in command], capture_output=True, text=True, timeout=timeout)


def link_command(linker, obj, library, runtime):
    if sys.platform == "win32":
        return [linker, "/NOLOGO", "/DLL", "/NOENTRY", f"/OUT:{library}", obj, *runtime]
    # The runner has already loaded the runtime libraries, so no search path is needed.
    return [linker, "-dynamiclib" if sys.platform == "darwin" else "-shared", "-o", library, obj, *runtime]


def llvm_command(compiler):
    """Start of the command that builds LLVM text with this clang."""
    version = re.search(r"version (\d+)", run([compiler, "--version"]).stdout)
    # Clang 14 reads the type "ptr" only on request; later versions always do.
    pointers = ["-mllvm", "-opaque-pointers"] if version and int(version[1]) < 15 else []
    return [compiler, "-O2", "-fPIC", "-Wno-override-module", *pointers]


def prepare(args, name):
    directory = "native" if name in CHECKS else "interpreter"
    probe = Path(__file__).parent / "probes" / directory / name
    project = args.work_dir.resolve() / name
    manifest = project / f"{name}.zrp"
    if (probe / manifest.name).is_file():
        # A complete project, with the packages it depends on.
        files = {path.relative_to(probe): path.read_text() for path in probe.rglob("*.zr*")}
    else:
        # A directory holds a program of several modules; the first one is main.zr.
        modules = {path.relative_to(probe): path.read_text() for path in probe.rglob("*.zr")}
        if not modules:
            source = probe.with_suffix(".zr").read_text()
            if args.smoke and name not in CHECKS:
                for trips in LOOP_TRIPS:
                    source = source.replace(str(trips), "20000" if name == "objauto" else "2000")
            modules = {Path("main.zr"): source}
        files = {Path("src") / path: text for path, text in modules.items()}
        files[Path(manifest.name)] = json.dumps(dict(name=name, source="src", binary="bin", entry="main"))
    shutil.rmtree(project / "bin", ignore_errors=True)
    for path, text in files.items():
        (project / path).parent.mkdir(parents=True, exist_ok=True)
        (project / path).write_text(text)

    def step(title, command):
        done = run(command)
        if done.returncode:
            raise RuntimeError(f"{title} failed: {(done.stderr + done.stdout).strip()[-600:]}")

    step("compile", [*args.emulator, args.cli.resolve(), "--compile", manifest,
                     "--emit-aot-llvm" if args.llvm_compiler else "--emit-aot-object"])
    extension = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")
    runtime = [path.resolve() for path in args.runtime_library]
    # Every package keeps its compiled modules in its own directory.
    for sources in project.rglob(f"{args.mode}/src"):
        (sources.parent / "lib").mkdir(exist_ok=True)
        for item in sources.rglob("*.ll" if args.llvm_compiler else "*.o"):
            module = "_".join(item.relative_to(sources).with_suffix("").parts)
            library = sources.parent / "lib" / f"zrvm_aot_{module}{extension}"
            step(f"link {module}", [*args.llvm_command, *link_command("", item, library, runtime)[1:]]
                 if args.llvm_compiler else link_command(args.linker, item, library, runtime))
    return manifest


def sample(args, name, manifest, mode):
    done = run([*args.emulator, args.runner.resolve(), mode, manifest])
    if done.returncode:
        raise RuntimeError(f"{mode} run failed: {(done.stderr + done.stdout).strip()[-600:]}")
    fields = dict(line.split("=", 1) for line in done.stdout.splitlines() if "=" in line)
    expected = str(CHECKS[name] if name in CHECKS else expected_checksum(name, args.smoke))
    if fields.get("result") != expected or fields.get("executed_via") != mode:
        raise RuntimeError(f"{mode}: expected {expected} via {mode}, got {done.stdout[-300:]!r}")
    return float(fields["run_ms"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", required=True, type=Path)
    parser.add_argument("--runner", required=True, type=Path, help="zr_vm_aot_project_runner")
    parser.add_argument("--runtime-library", required=True, type=Path, action="append",
                        help="zr_vm_library and zr_vm_core; on Windows their import libraries")
    parser.add_argument("--linker", default="link" if sys.platform == "win32" else "cc", help="Linker, or a C compiler as its driver")
    parser.add_argument("--llvm-compiler", help="Run LLVM text built with this clang instead of native objects")
    parser.add_argument("--emulator", action="append", default=[],
                        help="Command that runs programs of a cross build; repeat it for each argument")
    parser.add_argument("--work-dir", required=True, type=Path)
    parser.add_argument("--cases", help="Default: every timed probe, and with --smoke the language checks too")
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--smoke", action="store_true", help="Reduce loop trips; checks results only")
    args = parser.parse_args()
    args.mode = "aot_llvm" if args.llvm_compiler else "aot_native"
    if args.llvm_compiler:
        args.llvm_command = llvm_command(args.llvm_compiler)

    results, failures = {}, []
    cases = args.cases or (",".join([CASES, *CHECKS]) if args.smoke else CASES)
    for name in cases.split(","):
        try:
            manifest = prepare(args, name)
            times = {mode: [] for mode in ("interp", args.mode) if mode == args.mode or name not in NATIVE_ONLY}
            for index in range(args.repeat):
                for mode in list(times)[:: 1 if index % 2 else -1]:
                    times[mode].append(sample(args, name, manifest, mode))
        except (RuntimeError, subprocess.TimeoutExpired) as error:
            failures.append(name)
            results[name] = dict(error=str(error))
            print(f"{name}: FAILED {error}", flush=True)
            continue
        if name in NATIVE_ONLY:
            results[name] = dict(samples=times)
            print(f"{name}: {args.mode} {statistics.median(times[args.mode]):.1f} ms, not run interpreted", flush=True)
            continue
        interp, native = (statistics.median(times[mode]) for mode in ("interp", args.mode))
        results[name] = {"interp_ms": interp, f"{args.mode}_ms": native, "speedup": interp / native, "samples": times}
        print(f"{name}: interp {interp:.1f} ms, {args.mode} {native:.1f} ms, {interp / native:.2f}x", flush=True)
    speedups = [row["speedup"] for row in results.values() if "speedup" in row]
    if speedups:
        print(f"geometric mean over {len(speedups)} cases: {statistics.geometric_mean(speedups):.2f}x")
    (args.work_dir / "native_aot_results.json").write_text(json.dumps(results, indent=2) + "\n")
    if failures:
        raise SystemExit("failed: " + ", ".join(failures))


if __name__ == "__main__":
    main()

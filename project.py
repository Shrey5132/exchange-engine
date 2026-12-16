#!/usr/bin/env python3
"""Configure, build, run, test and benchmark the exchange. Prerequisites: README.md."""

import argparse
import ast
import csv
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import socket
import statistics
import subprocess
import sys
import time

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
os.environ.setdefault("CMAKE_BUILD_PARALLEL_LEVEL", "2")
ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"
TEST_FILES = {
    "matching": "tests/test_matching.cpp",
    "cancel_replies": "tests/test_cancel_replies.cpp",
    "announce": "tests/test_announce.cpp",
    "end_to_end": "tests/test_server.py",
    "accept_reset": "tests/test_accept_reset.py",
    "client": "tests/test_client.py",
    "client_core": "tests/test_client_core.cpp",
}


def run(command, **kwargs):
    command = list(map(str, command))
    display = subprocess.list2cmdline(command) if os.name == "nt" else shlex.join(command)
    print("\n> " + display, flush=True)
    return subprocess.run(command, cwd=ROOT, check=True, **kwargs)


def check_server_port():
    with socket.socket() as probe:
        probe.settimeout(0.25)
        if probe.connect_ex(("127.0.0.1", 9000)) == 0:
            raise RuntimeError("Port 9000 is already in use. Stop the server first.")


def build_settings():
    cache = BUILD / "CMakeCache.txt"
    if not cache.is_file():
        raise RuntimeError("Run python3 project.py setup first.")
    settings = {}
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and "=" in line:
            key, value = line.split("=", 1)
            settings[key.split(":", 1)[0]] = value
    return settings


def build(*targets):
    build_settings()
    command = ["cmake", "--build", BUILD, "--config", "Release"]
    if targets:
        command += ["--target", *targets]
    run(command)


def executable(name):
    directory = BUILD / "Release" if build_settings().get("CMAKE_CONFIGURATION_TYPES") else BUILD
    return directory / (name + (".exe" if os.name == "nt" else ""))


def test_cases(suite):
    source = ROOT / TEST_FILES[suite]
    text = source.read_text(encoding="utf-8")
    if source.suffix == ".cpp":
        return re.findall(r"^void (test_\w+)\(", text, re.MULTILINE)
    return [node.name for node in ast.parse(text).body
            if isinstance(node, ast.FunctionDef) and node.name.startswith("test_")]


def test(args):
    if args.case and (not args.suite or args.list):
        raise RuntimeError("A case needs a suite and cannot be combined with --list.")
    if args.list:
        for suite in [args.suite] if args.suite else TEST_FILES:
            print(suite + ":\n  " + "\n  ".join(test_cases(suite)))
        return
    if args.case:
        if not args.case.startswith("test_"):
            args.case = "test_" + args.case
        if args.case not in test_cases(args.suite):
            raise RuntimeError(f"Unknown test case. Use test {args.suite} --list.")
    if not __debug__ or os.environ.get("PYTHONOPTIMIZE") not in (None, "", "0"):
        raise RuntimeError("Tests require Python assertions. Remove -O/-OO and PYTHONOPTIMIZE.")
    check_server_port()
    build()
    if args.case:
        if TEST_FILES[args.suite].endswith(".cpp"):
            run([executable("test_" + args.suite), args.case], timeout=120)
        else:
            run([sys.executable, "-B", ROOT / TEST_FILES[args.suite], executable("server"),
                 "--test", args.case, "--output-dir", BUILD / "test-results" / args.case], timeout=300)
    else:
        command = ["ctest", "--test-dir", BUILD, "-C", "Release",
                   "--output-on-failure", "--no-tests=error"]
        if args.suite:
            command += ["-R", "^" + args.suite + "$"]
        run(command)


def environment_snapshot():
    details = {"platform": platform.platform(), "architecture": platform.machine(),
               "cpu": platform.processor(), "logical_cpus": os.cpu_count()}
    if hasattr(os, "getloadavg"):
        details["load_average"] = os.getloadavg()
    if sys.platform == "darwin":
        for name, command in {
            "cpu": ["sysctl", "-n", "machdep.cpu.brand_string"],
            "memory_bytes": ["sysctl", "-n", "hw.memsize"],
            "power": ["pmset", "-g", "batt"],
            "thermal": ["pmset", "-g", "therm"],
        }.items():
            result = subprocess.run(command, capture_output=True, text=True)
            details[name] = result.stdout.strip() if result.returncode == 0 else "unavailable"
    return details


def bench(args):
    check_server_port()
    target = args.mode + "_latency"
    sources = ["server.cpp", f"benchmarks/{target}.cpp", "project.py", "CMakeLists.txt"]
    if args.mode == "roundtrip":
        sources.append("benchmarks/run_roundtrip.py")
    hashes = {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest() for name in sources}
    build(target, *(["server"] if args.mode == "roundtrip" else []))
    command = [executable(target)]
    if args.mode == "roundtrip":
        command = [sys.executable, "-B", ROOT / "benchmarks/run_roundtrip.py",
                   "--server", executable("server"), "--client", *command]
    if args.case:
        command += ["--case", args.case]
    if args.list or args.verify:
        run([*command, "--list" if args.list else "--verify"], timeout=180)
        return

    output = BUILD / "benchmarks" / args.mode
    output.mkdir(parents=True, exist_ok=True)
    for name in ("results.md", "samples-summary.csv", "metadata.json"):
        (output / name).unlink(missing_ok=True)
    csv_path = output / "samples-summary.csv"
    command += ["--samples", args.samples, "--warmup", args.warmup,
                "--repetitions", args.repetitions, "--output", csv_path]
    settings = {key: value for key, value in build_settings().items()
                if re.match(r"^(CMAKE_BUILD_TYPE|CMAKE_CONFIGURATION_TYPES|CMAKE_CXX_COMPILER|CMAKE_CXX_FLAGS.*|CMAKE_GENERATOR|Boost_DIR)$", key)}
    compiler = settings.get("CMAKE_CXX_COMPILER")
    if compiler:
        version = subprocess.run([compiler] if os.name == "nt" else [compiler, "--version"],
                                 capture_output=True, text=True)
        settings["compiler_version"] = (version.stdout + version.stderr).strip()
    metadata = {
        "started_utc": datetime.now(timezone.utc).isoformat(), "status": "running",
        "commit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
        "working_tree": subprocess.check_output(["git", "status", "--porcelain"], cwd=ROOT, text=True).splitlines(),
        "source_sha256": hashes, "mode": args.mode, "build": settings,
        "samples_per_case_per_run": args.samples, "warmup_per_case_per_run": args.warmup,
        "repetitions": args.repetitions, "case": args.case,
        "environment_before": environment_snapshot(),
        "measurement": ("client: immediately before async_write to first/final complete reply callback"
                        if args.mode == "roundtrip" else "direct handle_msg call, including TCP/UDP initiation; completion excluded"),
    }
    metadata_path = output / "metadata.json"
    metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    try:
        print(f"\nSettling for 5 seconds. Local results: {output}", flush=True)
        time.sleep(5)
        run(command)
        if any(hashlib.sha256((ROOT / name).read_bytes()).hexdigest() != digest
               for name, digest in hashes.items()):
            raise RuntimeError("Sources changed during the run; discard these measurements.")
        with csv_path.open(newline="", encoding="utf-8") as file:
            rows = list(csv.DictReader(file))
        report = [f"# {args.mode.capitalize()} latency", "",
                  "Nanoseconds; medians of per-run percentiles, not pooled percentiles.", "",
                  "| Case | p50 ns | p99 ns | p50 range across runs (ns) |",
                  "| --- | ---: | ---: | ---: |"]
        for case in sorted({row["case"] for row in rows} - {"clock_pair"}):
            selected = [row for row in rows if row["case"] == case]
            medians = [float(row["p50_ns"]) for row in selected]
            tails = [float(row["p99_ns"]) for row in selected]
            report.append(f"| {case} | {statistics.median(medians):.0f} | {statistics.median(tails):.0f} | "
                          f"{min(medians):.0f}–{max(medians):.0f} |")
        (output / "results.md").write_text("\n".join(report) + "\n", encoding="utf-8")
        metadata["status"] = "success"
    finally:
        if metadata["status"] == "running":
            metadata["status"] = "failed_or_interrupted"
        metadata["finished_utc"] = datetime.now(timezone.utc).isoformat()
        metadata["environment_after"] = environment_snapshot()
        metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    print(f"\nSaved {output / 'results.md'}")


def count(text):
    value = int(text)
    if value < 0:
        raise argparse.ArgumentTypeError("Expected a nonnegative integer")
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("setup", help="Configure and build using installed prerequisites")
    commands.add_parser("build", help="Rebuild all targets")
    commands.add_parser("run", help="Build and start the server")
    terminal = commands.add_parser("terminal", help="Build and start the trading terminal")
    terminal.add_argument("host", nargs="?", default="127.0.0.1", help="Numeric IP address")
    terminal.add_argument("port", nargs="?", type=int, default=9000)
    tests = commands.add_parser("test", help="Run all tests, a suite, or a case")
    tests.add_argument("suite", nargs="?", choices=list(TEST_FILES))
    tests.add_argument("case", nargs="?", help="Case name; test_ prefix is optional")
    tests.add_argument("--list", action="store_true", help="List cases without building")
    benchmark = commands.add_parser("bench", help="Measure handler or client-observed latency")
    benchmark.add_argument("mode", nargs="?", choices=["handler", "roundtrip"], default="handler")
    benchmark.add_argument("case", nargs="?", help="One workload; omitted means all")
    action = benchmark.add_mutually_exclusive_group()
    action.add_argument("--list", action="store_true", help="List workloads")
    action.add_argument("--verify", action="store_true", help="Validate workloads without timing reports")
    benchmark.add_argument("--samples", type=count, default=100)
    benchmark.add_argument("--warmup", type=count, default=10)
    benchmark.add_argument("--repetitions", type=count, default=3)
    args = parser.parse_args()
    if args.command in ("setup", "build", "run"):
        check_server_port()
    if args.command == "setup":
        run(["cmake", "-S", ROOT, "-B", BUILD, "-DBUILD_TESTING=ON",
             f"-DPython3_EXECUTABLE={sys.executable}"])
        build()
    elif args.command == "build":
        build()
    elif args.command == "run":
        build("server")
        run([executable("server")])
    elif args.command == "terminal":
        if not 1 <= args.port <= 65535:
            parser.error("port must be between 1 and 65535")
        build("terminal")
        run([executable("terminal"), args.host, args.port])
    elif args.command == "test":
        test(args)
    elif args.command == "bench":
        if not args.samples or not args.repetitions:
            parser.error("samples and repetitions must be positive")
        if args.case and args.list:
            parser.error("Use either a case or --list")
        bench(args)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.SubprocessError) as error:
        print(f"Error: {error}", file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\nStopped.")
        sys.exit(130)

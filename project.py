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



def record_benchmarks(mode=None, rows=None, metadata=None):
    """Keep one recorded dataset and Markdown report across all benchmark modes."""
    directory = ROOT / "benchmarks"
    csv_path = directory / "results.csv"
    metadata_path = directory / "metadata.json"
    with csv_path.open(newline="", encoding="utf-8") as file:
        reader = csv.DictReader(file)
        fields, combined = list(reader.fieldnames), list(reader)
    recorded = json.loads(metadata_path.read_text(encoding="utf-8"))
    if mode is not None:
        replaced = {mode, "udp"} if mode == "server" else {mode}
        combined = [row for row in combined if row["mode"] not in replaced]
        if mode == "server":
            recorded["runs"].pop("udp", None)
        combined += [dict(mode=mode, **row) for row in rows]
        for row in combined:
            for field in row:
                if field not in fields:
                    fields.append(field)
        with csv_path.open("w", newline="", encoding="utf-8") as file:
            writer = csv.DictWriter(file, fieldnames=fields, lineterminator="\n")
            writer.writeheader()
            writer.writerows(combined)
        recorded["runs"][mode] = metadata
        recorded["recorded_date"] = metadata["finished_utc"][:10]
        recorded["description"] = "Latest successful run per mode; see results.md for dates and boundaries."
        metadata_path.write_text(json.dumps(recorded, indent=2) + "\n", encoding="utf-8")

    def statistic(category, case, column="p50_ns"):
        values = [float(row[column]) for row in combined
                  if row["mode"] == category and row["case"] == case]
        return statistics.median(values) if values else None

    def latency(category, case, column="p50_ns"):
        value = statistic(category, case, column)
        return f"{value / 1000:,.2f}" if value is not None else "—"

    runs = recorded["runs"]
    latest = max(runs.values(), key=lambda run: run["started_utc"])
    host = latest["environment_before"]
    report = ["# Benchmark results", "",
              f"{host.get('cpu')}; {int(host['memory_bytes']) // (1024 ** 3)} GiB RAM; "
              f"{host['platform']}; Release build. All latencies are **µs**.", "",
              "Values are medians of per-run p50s, except columns labelled p99. "
              "[CSV](results.csv) retains all workloads, per-run statistics and ranges; "
              "[metadata](metadata.json) records exact sources, build flags and conditions.", "",
              "| Boundary | Timed interval |", "| --- | --- |",
              "| Handler | Message processing, output queueing and initial send initiation; completions excluded |",
              "| Server | Read callback entry → completion of writes containing the first/last relevant response |",
              "| Roundtrip | Client submission → receipt of the first/last relevant response |", "",
              "Server measurements use a generated server copy with timing hooks and a dedicated event-loop thread. "
              "Requests sharing a read callback share its start time; replies sharing a write share its completion time. "
              "Local send completion does not imply subscriber delivery.", "",
              "## Runs", "",
              "| Mode | Started (UTC) | Samples | Warmups | Repetitions | AC before/after |",
              "| --- | --- | ---: | ---: | ---: | --- |"]
    for category in ("handler", "server", "roundtrip", "load"):
        if category not in runs:
            continue
        run = runs[category]
        power = all("AC Power" in run[key].get("power", "")
                    for key in ("environment_before", "environment_after"))
        report.append(f"| {category} | {run['started_utc'][:19]} | {run['samples_per_case_per_run']:,} | "
                      f"{run['warmup_per_case_per_run']:,} | {run['repetitions']} | {'yes' if power else 'see metadata'} |")
    report += ["", "Samples/warmups are per case, or per client for load. "
               "At 100 samples, isolated p99 estimates are coarse.", "", "## TCP response latency", "",
               "Server and roundtrip columns concern the incoming client's private replies. "
               "The standalone roundtrip harness uses a separate unmodified server process. "
               "These are separate experiments; subtracting columns does not isolate network cost.", "",
               "| Operation | Handler | Server first | Server last | Roundtrip first | Roundtrip last |",
               "| --- | ---: | ---: | ---: | ---: | ---: |"]
    for side in ("buy", "sell"):
        for case, handler in [(f"{side}_rest", f"{side}_rest_empty"),
                              (f"cancel_{side}", f"cancel_{side}_only"),
                              *[(f"{side}_match_{n}", f"{side}_match_{n}") for n in (1, 100, 1000)]]:
            report.append(f"| {case} | {latency('handler', handler)} | "
                          f"{latency('server', case + '_tcp_first')} | {latency('server', case + '_tcp_last')} | "
                          f"{latency('roundtrip', case + '_first_reply')} | {latency('roundtrip', case + '_final_reply')} |")
    report += ["", "Additional handler workloads (partial fills, account operations and validation) remain in the CSV.",
               "", "## UDP announcement latency", "",
               "Server and subscriber timings below come from the same instrumented run. "
               "Every expected trade and both private fill streams are validated; "
               "a missing/duplicate/reordered announcement, send error or timeout fails the run.", "",
               "| Operation | Server first | Server last | Roundtrip first | Roundtrip last |",
               "| --- | ---: | ---: | ---: | ---: |"]
    for side in ("buy", "sell"):
        for count in (1, 100, 1000):
            case = f"{side}_match_{count}"
            report.append(f"| {case} | " + " | ".join(latency("server", case + suffix) for suffix in
                          ("_udp_first", "_udp_last", "_roundtrip_udp_first", "_roundtrip_udp_last")) + " |")
    details = runs.get("server", {}).get("server", {})
    if details:
        report += ["", f"Validated {details['measured_announcements']:,} measured announcements; "
                   f"missing {details['missing']}, duplicates {details['duplicates']}, "
                   f"reordered {details['reordered']}, send errors {details['send_errors']}. "
                   f"Default receive buffer: {details['udp_receive_buffer_bytes']:,} bytes. "
                   "No UDP batching or sender-thread offload."]
    report += ["", "## Multi-client load", "",
               "Actual client.hpp processes place/cancel buys with a rolling window of outstanding requests. "
               "This closed-loop workload generates no trades/UDP and shares the host with the server. "
               "One placement and one cancellation count as two requests. "
               "Percentiles pool clients within each run; throughput is aggregate.", "",
               "| Clients | Window/client | Requests/s | p50 | p99 |",
               "| ---: | ---: | ---: | ---: | ---: |"]
    cases = {row["case"]: (int(row["clients"]), int(row["window"]))
             for row in combined if row["mode"] == "load"}
    for case in sorted(cases, key=cases.get):
        clients, window = cases[case]
        report.append(f"| {clients} | {window} | {statistic('load', case, 'requests_per_second'):,.0f} | "
                      f"{latency('load', case)} | {latency('load', case, 'p99_ns')} |")
    report += ["", "## Reproduce", "", "```sh", "python3 project.py bench handler",
               "python3 project.py bench server", "python3 project.py bench roundtrip",
               "python3 project.py bench load --samples 2000 --warmup 200", "```", "",
               "Use `--verify` for untimed checks or `--list` for workloads. Stop the server first. "
               "Timing waits five seconds after building; run on AC without competing builds/tests. "
               "Each successful run replaces that mode's recorded dataset. "
               "A single-case run therefore replaces its full suite. "
               "Local individual samples are under build/benchmarks/server/ and build/benchmarks/load/requests/. "
               "Full source/condition snapshots stay in metadata rather than this report.", ""]
    (directory / "results.md").write_text("\n".join(report), encoding="utf-8")


def bench(args):
    check_server_port()
    target = args.mode + "_latency"
    sources = ["server.cpp", f"benchmarks/{target}.cpp", "project.py", "CMakeLists.txt"]
    if args.mode in ("roundtrip", "load"):
        sources.append("benchmarks/run_roundtrip.py")
    if args.mode == "server":
        sources.append("benchmarks/make_benchmark_server.py")
    if args.mode == "load":
        sources += ["client/client.hpp", "benchmarks/run_load.py"]
    hashes = {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest() for name in sources}
    build(target, *(["server"] if args.mode in ("roundtrip", "load") else []))
    command = [executable(target)]
    if args.mode in ("roundtrip", "load"):
        runner = "run_load.py" if args.mode == "load" else "run_roundtrip.py"
        command = [sys.executable, "-B", ROOT / "benchmarks" / runner,
                   "--server", executable("server"), "--client", *command]
    if args.mode == "load":
        command += ["--clients", args.clients, "--window", args.window]
    if args.case:
        command += ["--case", args.case]
    if args.list or args.verify:
        run([*command, "--list" if args.list else "--verify"], timeout=180)
        return

    output = BUILD / "benchmarks" / args.mode
    output.mkdir(parents=True, exist_ok=True)
    for name in ("samples-summary.csv", "metadata.json"):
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
        "load_clients": args.clients if args.mode == "load" else None,
        "load_window": args.window if args.mode == "load" else None,
        "environment_before": environment_snapshot(),
        "measurement": ("client: immediately before async_write to first/final complete reply callback"
                        if args.mode == "roundtrip" else
                        "client.hpp: before each helper call to validated reply dispatch; closed-loop window"
                        if args.mode == "load" else
                        "read callback entry to first/last relevant TCP/UDP send completion; paired subscriber delivery; real sockets, dedicated server thread"
                        if args.mode == "server" else
                        "direct handle_msg call, including TCP/UDP initiation; completion excluded"),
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
        if args.mode == "server":
            metadata["server"] = json.loads((output / "details.json").read_text(encoding="utf-8"))
        metadata["status"] = "success"
    finally:
        if metadata["status"] == "running":
            metadata["status"] = "failed_or_interrupted"
        metadata["finished_utc"] = datetime.now(timezone.utc).isoformat()
        metadata["environment_after"] = environment_snapshot()
        metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    record_benchmarks(args.mode, rows, metadata)
    print(f"\nSaved {ROOT / 'benchmarks/results.md'}")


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
    benchmark = commands.add_parser("bench", help="Measure handler, roundtrip, multi-client load or UDP latency")
    benchmark.add_argument("mode", nargs="?", choices=["handler", "roundtrip", "load", "server"], default="handler")
    benchmark.add_argument("case", nargs="?", help="One workload; omitted means all")
    action = benchmark.add_mutually_exclusive_group()
    action.add_argument("--list", action="store_true", help="List workloads")
    action.add_argument("--verify", action="store_true", help="Validate workloads without timing reports")
    benchmark.add_argument("--samples", type=count, default=100)
    benchmark.add_argument("--warmup", type=count, default=10)
    benchmark.add_argument("--repetitions", type=count, default=3)
    benchmark.add_argument("--clients", default="1,8,32,64", help="Load: comma-separated client counts")
    benchmark.add_argument("--window", default="1,16,64", help="Load: comma-separated outstanding requests per client")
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

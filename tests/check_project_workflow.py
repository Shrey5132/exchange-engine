"""Check launcher behavior after setup. CI also runs the full CTest suite."""
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import time
from unittest import mock

sys.dont_write_bytecode = True
if not __debug__:
    raise SystemExit("Workflow checks require Python assertions; remove -O/-OO and PYTHONOPTIMIZE.")
ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
import project

CPP_CASE = "test_execution_cash_is_calculated_using_64_bits"
SOCKET_CASE = "test_login_with_the_wrong_password_fails"


def project_command(*arguments):
    return [sys.executable, str(ROOT / "project.py"), *arguments]


def run_and_capture(arguments, expect_success=True, working_directory=ROOT):
    result = subprocess.run(arguments, cwd=working_directory, capture_output=True, text=True)
    print(result.stdout, end="", flush=True)
    if result.stderr:
        print(result.stderr, file=sys.stderr, end="", flush=True)
    if expect_success:
        assert result.returncode == 0, f"Command failed: {arguments}"
    else:
        assert result.returncode != 0, f"Invalid command unexpectedly succeeded: {arguments}"
    return result


def check_listing_and_invalid_names():
    # Setup / Operation: listing must work without invoking the compiler or server.
    listing = run_and_capture(project_command("test", "--list"))
    # Checks.
    assert "matching:" in listing.stdout
    assert "cancel_replies:" in listing.stdout
    assert "end_to_end:" in listing.stdout
    assert "accept_reset:" in listing.stdout
    assert CPP_CASE in listing.stdout and SOCKET_CASE in listing.stdout
    assert "> cmake" not in listing.stdout

    # Operation / Checks: a typo must not silently run the entire suite.
    invalid = run_and_capture(
        project_command("test", "matching", "no_such_case"), expect_success=False
    )
    assert "Unknown test case" in invalid.stderr
    assert "Running test_" not in invalid.stdout
    conflicting = run_and_capture(
        project_command("test", "matching", CPP_CASE, "--list"), expect_success=False
    )
    assert "cannot be combined with --list" in conflicting.stderr


def check_individual_cpp_case():
    # Setup / Operation.
    result = run_and_capture(project_command("test", "matching", CPP_CASE))
    # Checks: only the selected C++ function was invoked.
    assert result.stdout.count("Running test_") == 1
    assert "Running " + CPP_CASE in result.stdout


def check_individual_socket_case(build_directory):
    # Setup / Operation.
    run_and_capture(project_command("test", "end_to_end", SOCKET_CASE))
    # Checks: the report must contain exactly the selected Python scenario.
    report = json.loads(
        (build_directory / "test-results" / SOCKET_CASE / "results.json").read_text(
            encoding="utf-8"
        )
    )
    assert len(report["results"]) == 1
    assert report["results"][0]["scenario"] == SOCKET_CASE
    assert report["results"][0]["status"] == "passed"


def check_server_launch(build_directory):
    # Setup: the tests own every process started below and must leave no server behind.
    log_path = build_directory / "project-run-check.log"
    process_options = {}
    if sys.platform == "win32":
        process_options["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        process_options["start_new_session"] = True

    with log_path.open("w") as log:
        process = subprocess.Popen(
            project_command("run"),
            cwd=ROOT,
            stdout=log,
            stderr=log,
            **process_options,
        )
        try:
            # Operation: wait for project.py run to build and start the actual server.
            client = None
            for attempt in range(200):
                assert process.poll() is None, log_path.read_text(encoding="utf-8")
                try:
                    client = socket.create_connection(("127.0.0.1", 9000), timeout=0.25)
                    break
                except (ConnectionRefusedError, socket.timeout):
                    time.sleep(0.05)
            assert client is not None, "project.py run never started a listening server"

            # Checks: verify a complete request/reply exchange through the launcher.
            with client:
                client.settimeout(4)
                client.sendall(struct.pack("=B3xIII", 255, 0, 0, 0))
                reply = b""
                while len(reply) < 16:
                    chunk = client.recv(16 - len(reply))
                    assert chunk, "Server closed before replying"
                    reply += chunk
                assert reply == bytes(16), "Expected invalid-command failure"

            # The client target may be rebuilt while the server is running,
            # including on Windows where rebuilding server.exe would fail.
            terminal = subprocess.run(
                project_command("terminal"),
                cwd=ROOT,
                input="help\nquit\n",
                capture_output=True,
                text=True,
                timeout=60,
            )
            assert terminal.returncode == 0, terminal.stdout + terminal.stderr
            assert "Connected." in terminal.stdout
            assert "Prices and cash are integer cents" in terminal.stdout
        finally:
            # Headless Windows CI cannot rely on a terminal Ctrl+C event. taskkill
            # targets ONLY this helper's process tree, including its server child.
            if sys.platform == "win32":
                if process.poll() is None:
                    subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], check=True)
            else:
                try:
                    os.killpg(process.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
            process.wait(timeout=10)

    # Waiting for the parent does not guarantee its child has released the port
    # yet. Allow a bounded shutdown interval on every OS.
    for attempt in range(100):
        with socket.socket() as probe:
            probe.settimeout(0.25)
            if probe.connect_ex(("127.0.0.1", 9000)) != 0:
                break
        time.sleep(0.05)
    else:
        raise AssertionError("Launcher check left a server behind")


def check_busy_port_has_a_consistent_error():
    # Setup: reserve the server port without starting a server or a build.
    with socket.socket() as listener:
        # Unix may retain recently closed connections in TIME_WAIT. Match Asio's
        # reuse-address behavior there; Windows reuse has different semantics.
        if sys.platform != "win32":
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", 9000))
        listener.listen(8)
        # Operation / Checks: all entry points reject it before doing any work.
        result = run_and_capture(project_command("run"), expect_success=False)
        assert "Port 9000 is already in use" in result.stderr
        assert "> cmake" not in result.stdout
        result = run_and_capture(project_command("build"), expect_success=False)
        assert "Port 9000 is already in use" in result.stderr
        result = run_and_capture(
            project_command("setup"), expect_success=False
        )
        assert "Port 9000 is already in use" in result.stderr
        result = run_and_capture(
            project_command("test", "matching"), expect_success=False
        )
        assert "Port 9000 is already in use" in result.stderr
        assert "Running test_" not in result.stdout


def check_optimized_python_is_rejected():
    # Setup: Python would normally remove every assert in the socket tests.
    with mock.patch.dict(os.environ, {"PYTHONOPTIMIZE": "1"}):
        # Operation / Checks: both entry points must fail before running tests.
        result = run_and_capture(project_command("test", "matching"), expect_success=False)
        assert "Tests require Python assertions" in result.stderr
        result = run_and_capture(
            [sys.executable, str(ROOT / "tests/test_server.py"), "unused-server"],
            expect_success=False,
        )
        assert "Tests require Python assertions" in result.stderr


def check_server_cleanup_on_failure(build_directory):
    import test_network_support as network

    # Setup: use the same helper as the real socket suites.
    server = project.executable("server")
    with mock.patch.object(network, "SERVER_BINARY", server), mock.patch.object(
        network, "OUTPUT_DIRECTORY", build_directory
    ):
        # Operation: deliberately fail while a client and server are alive.
        try:
            with network.running_server("cleanup-check") as process:
                network.connect_client()
                raise RuntimeError("deliberate test failure")
        except RuntimeError as error:
            assert str(error) == "deliberate test failure"
        else:
            raise AssertionError("The helper swallowed the test failure")
        # Checks: the failure propagates and both resources have been released.
        assert process.poll() is not None
        assert not network.connected_test_clients
        project.check_server_port()


def check_server_cleanup_after_termination_timeout():
    import test_network_support as network

    # Setup: a child that would otherwise remain alive for a minute.
    process = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
    try:
        # Operation: simulate an ineffective graceful termination on every OS.
        with mock.patch.object(process, "terminate"):
            network.stop_server(process)
        # Checks: the fallback must kill AND reap the actual child process.
        assert process.poll() is not None
    finally:
        if process.poll() is None:
            process.kill()
        process.wait(timeout=5)


def check_test_registration():
    # Every advertised function must be registered in its suite's runner.
    import ast
    import re

    for suite, relative_path in project.TEST_FILES.items():
        source = (ROOT / relative_path).read_text(encoding="utf-8")
        if relative_path.endswith(".cpp"):
            registered = re.findall(r'\{"(test_\w+)",\s+(test_\w+)\}', source)
            assert all(name == function for name, function in registered)
            names = [name for name, function in registered]
        else:
            tree = ast.parse(source)
            calls = [
                node
                for node in ast.walk(tree)
                if isinstance(node, ast.Call)
                and isinstance(node.func, ast.Attribute)
                and node.func.attr == "run_tests"
            ]
            assert len(calls) == 1
            names = [node.id for node in calls[0].args[0].elts]
        assert names == project.test_cases(suite), suite


def main():
    check_test_registration()
    check_optimized_python_is_rejected()
    check_server_cleanup_after_termination_timeout()
    check_server_cleanup_on_failure(project.BUILD)
    check_listing_and_invalid_names()
    check_individual_cpp_case()
    check_individual_socket_case(project.BUILD)
    check_server_launch(project.BUILD)
    check_busy_port_has_a_consistent_error()
    # The launcher resolves paths relative to itself, even from another directory.
    run_and_capture(project_command("test", "matching", CPP_CASE.removeprefix("test_")),
                    working_directory=ROOT.parent)
    print("Project workflow checks passed.", flush=True)


if __name__ == "__main__":
    main()

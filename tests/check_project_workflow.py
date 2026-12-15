"""Exercise project.py as a user would, after project.py setup has completed.

CI runs this on each OS in both normal and sanitizer modes. This checks the
launcher itself; the server scenarios are still run separately by CTest.
"""

import argparse
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from unittest import mock
import time

if not __debug__:
    raise SystemExit("Workflow checks require Python assertions; remove -O/-OO and PYTHONOPTIMIZE.")

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
import project  # Importing the launcher does not run main().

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
        project_command("test", "matching", "--case", "no_such_case"), expect_success=False
    )
    assert "Unknown test case" in invalid.stderr
    assert "Running test_" not in invalid.stdout
    conflicting = run_and_capture(
        project_command("test", "matching", "--list", "--case", CPP_CASE), expect_success=False
    )
    assert "Use either --list or --case" in conflicting.stderr


def check_individual_cpp_case(options):
    # Setup / Operation.
    result = run_and_capture(project_command("test", "matching", "--case", CPP_CASE, *options))
    # Checks: only the selected C++ function was invoked.
    assert result.stdout.count("Running test_") == 1
    assert "Running " + CPP_CASE in result.stdout


def check_individual_socket_case(options, build_directory):
    # Setup / Operation.
    run_and_capture(project_command("test", "end_to_end", "--case", SOCKET_CASE, *options))
    # Checks: the report must contain exactly the selected Python scenario.
    report = json.loads(
        (build_directory / "test-results" / SOCKET_CASE / "results.json").read_text(
            encoding="utf-8"
        )
    )
    assert len(report["results"]) == 1
    assert report["results"][0]["scenario"] == SOCKET_CASE
    assert report["results"][0]["status"] == "passed"


def check_mismatched_build_mode_is_rejected(sanitize, build_directory):
    # Setup: deliberately request the opposite mode in this same build directory.
    options = []
    if not sanitize:
        options.append("--sanitize")
    options.extend(["--build-dir", str(build_directory)])
    # Operation / Checks.
    result = run_and_capture(project_command("build", *options), expect_success=False)
    assert "different sanitizer mode" in result.stderr


def check_server_launch(options, build_directory):
    # Setup: the tests own every process started below and must leave no server behind.
    log_path = build_directory / "project-run-check.log"
    process_options = {}
    if sys.platform == "win32":
        process_options["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        process_options["start_new_session"] = True

    with log_path.open("w") as log:
        process = subprocess.Popen(
            project_command("run", *options),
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
                assert reply == bytes([1]) + bytes(15), "Expected invalid-command failure"

            # The client target may be rebuilt while the server is running,
            # including on Windows where rebuilding server.exe would fail.
            terminal = subprocess.run(
                project_command("terminal", *options),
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


def check_busy_port_has_a_consistent_error(options):
    # Setup: reserve the server port without starting a server or a build.
    with socket.socket() as listener:
        # Unix may retain recently closed connections in TIME_WAIT. Match Asio's
        # reuse-address behavior there; Windows reuse has different semantics.
        if sys.platform != "win32":
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", 9000))
        listener.listen(8)
        # Operation / Checks: all entry points reject it before doing any work.
        result = run_and_capture(project_command("run", *options), expect_success=False)
        assert "Port 9000 is already in use" in result.stderr
        assert "> cmake" not in result.stdout
        result = run_and_capture(project_command("build", *options), expect_success=False)
        assert "Port 9000 is already in use" in result.stderr
        result = run_and_capture(
            project_command("setup", "--no-install", *options), expect_success=False
        )
        assert "Port 9000 is already in use" in result.stderr
        result = run_and_capture(
            project_command("test", "matching", *options), expect_success=False
        )
        assert "Port 9000 is already in use" in result.stderr
        assert "Running test_" not in result.stdout


def check_paths_and_remembered_dependencies():
    # Setup: a tiny fake CMake cache is sufficient to check path decisions.
    # No compiler, installer or network request runs in this check.
    with tempfile.TemporaryDirectory(prefix="exchange-path-check-") as directory:
        root = Path(directory).resolve()
        vcpkg = root / "custom dependencies" / "vcpkg"
        toolchain = vcpkg / "scripts/buildsystems/vcpkg.cmake"
        toolchain.parent.mkdir(parents=True)
        toolchain.write_text("# Test toolchain location\n", encoding="utf-8")
        normal_build = root / "build"
        normal_build.mkdir()
        (normal_build / "CMakeCache.txt").write_text(
            "CMAKE_TOOLCHAIN_FILE:FILEPATH=" + str(toolchain) + "\n", encoding="utf-8"
        )
        arguments = SimpleNamespace(vcpkg_root=None)
        environment_with_vcpkg_default = dict(os.environ)
        # A system default must not override a previously selected custom root.
        environment_with_vcpkg_default["VCPKG_ROOT"] = str(root / "system-default-vcpkg")
        environment_with_vcpkg_default.pop("VCPKG_INSTALLATION_ROOT", None)
        with mock.patch.object(project, "PROJECT_ROOT", root), mock.patch.dict(
            os.environ, environment_with_vcpkg_default, clear=True
        ):
            # Operation / Checks: sanitizer setup reuses the normal setup's location.
            assert project.choose_vcpkg_root(arguments, root / "build-sanitize") == vcpkg
            assert project.resolve_project_path(Path("relative folder")) == root / "relative folder"
            assert (
                project.resolve_project_path(Path("~/exchange-build"))
                == Path.home() / "exchange-build"
            )
            arguments.vcpkg_root = Path("different dependencies")
            assert (
                project.choose_vcpkg_root(arguments, root / "build-sanitize")
                == root / "different dependencies"
            )


def check_no_install_blocks_macos_installers():
    # Setup: pretend Apple's developer tools are absent; intercept installers.
    missing = subprocess.CompletedProcess(["xcode-select", "-p"], 1)
    with mock.patch.object(project.subprocess, "run", return_value=missing), mock.patch.object(
        project, "run_command"
    ) as installer:
        # Operation / Checks: --no-install must fail before invoking an installer.
        try:
            project.setup_macos(no_install=True)
        except project.SetupError as error:
            assert "Missing Apple Command Line Tools" in str(error)
        else:
            raise AssertionError("Missing developer tools were ignored")
        installer.assert_not_called()


def check_no_install_blocks_linux_installers():
    # Setup: pretend compiler/CMake/Boost are absent; intercept installers.
    with mock.patch.object(project.shutil, "which", return_value=None), mock.patch.object(
        project, "unix_boost_is_available", return_value=False
    ), mock.patch.object(project, "run_command") as installer:
        # Operation / Checks.
        try:
            project.setup_linux(no_install=True)
        except project.SetupError as error:
            assert "Missing" in str(error)
        else:
            raise AssertionError("Missing Linux dependencies were ignored")
        installer.assert_not_called()


def check_no_install_blocks_windows_installers():
    # Setup: pretend Visual Studio is absent; do not execute Windows tools.
    with mock.patch.object(project.platform, "machine", return_value="AMD64"), mock.patch.object(
        project, "find_visual_studio", return_value=None
    ), mock.patch.object(project, "install_windows_package") as installer:
        # Operation / Checks.
        try:
            project.setup_windows(no_install=True, vcpkg_root=ROOT / "unused-vcpkg", sanitize=False)
        except project.SetupError as error:
            assert "Missing Visual Studio" in str(error)
        else:
            raise AssertionError("Missing Windows dependencies were ignored")
        installer.assert_not_called()


def check_custom_build_from_another_directory(options, sanitize):
    # Setup: use spaces in the build path and run from outside the checkout.
    mode = "sanitize" if sanitize else "normal"
    build_path = "build/alternate workflow " + mode
    custom_options = [*options, "--build-dir", build_path]
    with tempfile.TemporaryDirectory(prefix="exchange-outside-repo-") as directory:
        # Operation: repeat the same setup command; no dependency installation needed.
        run_and_capture(
            project_command("setup", "--no-install", *custom_options), working_directory=directory
        )
        # Checks: both compiled and socket cases work from that terminal too.
        run_and_capture(
            project_command("test", "matching", "--case", CPP_CASE, *custom_options),
            working_directory=directory,
        )
        run_and_capture(
            project_command("test", "end_to_end", "--case", SOCKET_CASE, *custom_options),
            working_directory=directory,
        )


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


def check_server_cleanup_on_failure(build_directory, sanitize):
    import test_network_support as network

    # Setup: use the same helper as the real socket suites.
    server = project.executable_path(build_directory, "server", sanitize)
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
        project.check_server_port_is_available()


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
        assert names == project.discover_test_cases(suite), suite


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    arguments = parser.parse_args()
    options = []
    if arguments.sanitize:
        options.append("--sanitize")
        build_directory = ROOT / "build-sanitize"
    else:
        build_directory = ROOT / "build"

    check_test_registration()
    check_optimized_python_is_rejected()
    check_server_cleanup_after_termination_timeout()
    check_server_cleanup_on_failure(build_directory, arguments.sanitize)
    check_paths_and_remembered_dependencies()
    check_no_install_blocks_macos_installers()
    check_no_install_blocks_linux_installers()
    check_no_install_blocks_windows_installers()
    check_listing_and_invalid_names()
    check_individual_cpp_case(options)
    check_individual_socket_case(options, build_directory)
    check_mismatched_build_mode_is_rejected(arguments.sanitize, build_directory)
    check_server_launch(options, build_directory)
    check_busy_port_has_a_consistent_error(options)
    check_custom_build_from_another_directory(options, arguments.sanitize)
    print("Project workflow checks passed.", flush=True)


if __name__ == "__main__":
    main()

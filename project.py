#!/usr/bin/env python3
"""Set up dependencies, build, run the server, and select tests.

Only Python's standard library is used. CMake still does the actual compilation.
The operating-system setup functions are intentionally separate and explicit.
"""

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
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import time
import urllib.request

PROJECT_ROOT = Path(__file__).resolve().parent
TEST_FILES = {
    "matching": "tests/test_matching.cpp",
    "announce": "tests/test_announce.cpp",
    "client": "tests/test_client.py",
    "client_core": "tests/test_client_core.cpp",
    "cancel_replies": "tests/test_cancel_replies.cpp",
    "end_to_end": "tests/test_server.py",
    "accept_reset": "tests/test_accept_reset.py",
}


class SetupError(Exception):
    """An expected setup problem that should be printed without a traceback."""


def format_command(arguments):
    arguments = [str(argument) for argument in arguments]
    if platform.system() == "Windows":
        return subprocess.list2cmdline(arguments)
    return shlex.join(arguments)


def run_command(arguments, environment=None, timeout=None):
    arguments = [str(argument) for argument in arguments]
    print("\n> " + format_command(arguments), flush=True)
    # Pass arguments separately; do not construct a command for a shell to parse.
    if arguments[0] in ("cmake", "ctest"):
        arguments[0] = find_build_tool(arguments[0])
    try:
        result = subprocess.run(arguments, cwd=PROJECT_ROOT, env=environment, timeout=timeout)
    except subprocess.TimeoutExpired as error:
        raise SetupError(f"Command exceeded its {timeout}-second timeout.") from error
    if result.returncode in (3010, 1641) and platform.system() == "Windows":
        raise SetupError("The installer requires a Windows restart. Restart, then run setup again.")
    if result.returncode != 0:
        raise SetupError(
            f"Command failed with exit code {result.returncode}; see its output above."
        )


def add_common_tools_to_path():
    # Newly installed tools may not appear in this terminal's PATH yet.
    directories = [Path("/opt/homebrew/bin"), Path("/usr/local/bin")]
    if platform.system() == "Windows":
        program_files = Path(os.environ.get("ProgramFiles", "C:/Program Files"))
        directories = [program_files / "CMake/bin", program_files / "Git/cmd"]
        local_app_data = os.environ.get("LOCALAPPDATA")
        if local_app_data:
            directories.extend(
                [
                    Path(local_app_data) / "Microsoft/WindowsApps",
                    Path(local_app_data) / "Microsoft/WinGet/Links",
                ]
            )
    for directory in reversed(directories):
        if directory.is_dir() and str(directory) not in os.environ.get("PATH", "").split(
            os.pathsep
        ):
            os.environ["PATH"] = str(directory) + os.pathsep + os.environ.get("PATH", "")


def resolve_project_path(path):
    """All relative paths are relative to the repo, regardless of terminal directory."""
    return (PROJECT_ROOT / path.expanduser()).resolve()


def find_build_tool(name):
    # Prefer the CTest shipped with the selected CMake, not an older copy on PATH.
    if name == "ctest" and shutil.which("cmake"):
        filename = "ctest.exe" if platform.system() == "Windows" else "ctest"
        sibling = Path(shutil.which("cmake")).parent / filename
        if sibling.is_file():
            return str(sibling)
    executable = shutil.which(name)
    if executable:
        return executable
    raise SetupError(f"{name} is not available. Run 'python project.py setup' first.")


def check_server_port_is_available():
    with socket.socket() as probe:
        probe.settimeout(0.25)
        if probe.connect_ex(("127.0.0.1", 9000)) == 0:
            raise SetupError(
                "Port 9000 is already in use. Stop the running server before running this command."
            )


def cmake_is_available():
    cmake = shutil.which("cmake")
    if cmake is None:
        return False
    result = subprocess.run([cmake, "--version"], capture_output=True, text=True)
    version = re.search(r"cmake version (\d+)\.(\d+)", result.stdout)
    minimum_version = (3, 21)
    return (
        result.returncode == 0
        and version is not None
        and tuple(map(int, version.groups())) >= minimum_version
    )


def boost_headers_are_available(include_directory):
    version_file = include_directory / "boost/version.hpp"
    if (
        not version_file.is_file()
        or not (include_directory / "boost/asio.hpp").is_file()
        or not (include_directory / "boost/circular_buffer.hpp").is_file()
    ):
        return False
    version = re.search(r"#define BOOST_VERSION\s+(\d+)", version_file.read_text(encoding="utf-8"))
    return version is not None and int(version.group(1)) >= 107400


def unix_boost_is_available():
    include_directories = [
        Path("/usr/include"),
        Path("/usr/local/include"),
        Path("/opt/homebrew/include"),
    ]
    for prefix in os.environ.get("CMAKE_PREFIX_PATH", "").split(os.pathsep):
        if prefix:
            include_directories.append(Path(prefix) / "include")
    return any(boost_headers_are_available(directory) for directory in include_directories)


def require_installation_allowed(no_install, description):
    if no_install:
        raise SetupError(
            f"Missing {description}. Install it first, or rerun setup without --no-install."
        )


def setup_macos(no_install):
    compiler = subprocess.run(["xcode-select", "-p"], capture_output=True, text=True)
    if compiler.returncode != 0:
        require_installation_allowed(no_install, "Apple Command Line Tools")
        run_command(["xcode-select", "--install"])
        raise SetupError("Finish Apple's Command Line Tools installer, then rerun setup.")

    missing_packages = []
    if not cmake_is_available():
        missing_packages.append("cmake")
    if not unix_boost_is_available():
        missing_packages.append("boost")
    if not missing_packages:
        print("Apple compiler, CMake and Boost are available.")
        return
    require_installation_allowed(no_install, ", ".join(missing_packages))

    if shutil.which("brew") is None:
        installer_url = "https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh"
        print("Installing Homebrew using its official installer:", installer_url)
        with tempfile.TemporaryDirectory(prefix="exchange-homebrew-") as directory:
            installer = Path(directory) / "install.sh"
            urllib.request.urlretrieve(installer_url, installer)
            run_command(["/bin/bash", installer])
        add_common_tools_to_path()
    if shutil.which("brew") is None:
        raise SetupError(
            "Homebrew was not found after installation. Follow the installer's instructions and rerun setup."
        )
    run_command([shutil.which("brew"), "install", *missing_packages])


def setup_linux(no_install):
    missing_packages = []
    if not shutil.which("c++") or not shutil.which("make"):
        missing_packages.append("build-essential")
    if not cmake_is_available():
        missing_packages.append("cmake")
    if not unix_boost_is_available():
        missing_packages.append("libboost-dev")
    if not missing_packages:
        print("C++ compiler, Make, CMake and Boost are available.")
        return
    require_installation_allowed(no_install, ", ".join(missing_packages))
    if shutil.which("apt-get") is None:
        raise SetupError(
            "Automatic Linux installation supports apt-based distributions (Ubuntu/Debian). "
            "Install a C++20 compiler, Make, CMake 3.21+ and Boost 1.74+ with your package manager, then rerun setup."
        )

    installer = ["apt-get"]
    if os.geteuid() != 0:
        if shutil.which("sudo") is None:
            raise SetupError(
                "Package installation requires root or sudo. Install the missing packages, then rerun setup."
            )
        installer = ["sudo", "apt-get"]
    run_command([*installer, "update"])
    run_command([*installer, "install", "-y", *missing_packages])


def find_visual_studio(require_cpp_tools=True):
    installer_directory = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)"))
    vswhere = installer_directory / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not vswhere.is_file():
        return None
    command = [
        str(vswhere),
        "-latest",
        "-products",
        "*",
        "-version",
        "[17.0,18.0)",
        "-property",
        "installationPath",
    ]
    if require_cpp_tools:
        command.extend(["-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"])
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode == 0 and result.stdout.strip():
        return Path(result.stdout.strip())
    return None


def windows_package_manager_is_available():
    executable = shutil.which("winget")
    if executable is None:
        return False
    try:
        result = subprocess.run([executable, "--version"], capture_output=True, text=True)
    except OSError:
        return False
    return result.returncode == 0


def ensure_windows_package_manager():
    if windows_package_manager_is_available():
        return
    print("Installing Windows Package Manager using Microsoft's supported PowerShell module.")
    powershell = shutil.which("powershell.exe") or shutil.which("pwsh")
    if powershell is None:
        raise SetupError(
            "Windows PowerShell is missing; automatic dependency installation is unavailable."
        )
    bootstrap = """
$ErrorActionPreference = 'Stop'
$install = {
    $ErrorActionPreference = 'Stop'
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Install-PackageProvider -Name NuGet -Force -Scope AllUsers | Out-Null
    Install-Module -Name Microsoft.WinGet.Client -Force -Repository PSGallery -Scope AllUsers
    Import-Module Microsoft.WinGet.Client
    Repair-WinGetPackageManager -AllUsers -Force -Latest
}
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    & $install
} else {
    # Request normal UAC approval. Encoding only avoids quoting problems when
    # forwarding the readable installer block above into the elevated process.
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($install.ToString()))
    $child = Start-Process -FilePath (Get-Process -Id $PID).Path -Verb RunAs -Wait -PassThru -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'RemoteSigned', '-EncodedCommand', $encoded)
    if ($child.ExitCode -ne 0) { throw 'Windows Package Manager installation did not complete.' }
}
"""
    # Do not inherit PowerShell 7's module search path when invoking Windows
    # PowerShell 5.1. RemoteSigned is process-local; no machine policy is changed.
    environment = {
        name: value for name, value in os.environ.items() if name.upper() != "PSMODULEPATH"
    }
    run_command(
        [powershell, "-NoProfile", "-ExecutionPolicy", "RemoteSigned", "-Command", bootstrap],
        environment=environment,
    )
    add_common_tools_to_path()
    if not windows_package_manager_is_available():
        raise SetupError(
            "Windows Package Manager could not be registered. Finish the installer or restart Windows, then rerun setup."
        )


def install_windows_package(package_id, override=None):
    ensure_windows_package_manager()
    command = [
        "winget",
        "install",
        "--id",
        package_id,
        "--exact",
        "--source",
        "winget",
        "--accept-package-agreements",
        "--accept-source-agreements",
    ]
    if override is not None:
        command.extend(["--override", override])
    run_command(command)
    add_common_tools_to_path()


def add_visual_studio_component(installation, component):
    installer = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)"))
    installer = installer / "Microsoft Visual Studio/Installer/setup.exe"
    run_command(
        [
            installer,
            "modify",
            "--installPath",
            installation,
            "--add",
            component,
            "--includeRecommended",
            "--passive",
            "--norestart",
        ]
    )


def find_windows_asan_runtime(installation):
    # Match the latest installed x64 compiler toolset, which CMake selects by default.
    compilers = sorted((installation / "VC/Tools/MSVC").glob("*/bin/Hostx64/x64/cl.exe"))
    if not compilers:
        return None
    runtime = compilers[-1].parent / "clang_rt.asan_dynamic-x86_64.dll"
    if runtime.is_file():
        return runtime
    return None


def setup_windows(no_install, vcpkg_root, sanitize):
    if platform.machine().lower() not in ("amd64", "x86_64"):
        raise SetupError(
            "Automatic native Windows setup currently supports x64. Use an x64 Python installation "
            "on an x64 machine, or configure an appropriate CMake/vcpkg toolchain manually."
        )
    if find_visual_studio() is None:
        require_installation_allowed(
            no_install, "Visual Studio 2022 C++ Build Tools and Windows SDK"
        )
        existing_installation = find_visual_studio(require_cpp_tools=False)
        if existing_installation is not None:
            # Update the existing installation instead of installing a second edition.
            if (existing_installation / "Common7/IDE/devenv.exe").is_file():
                workload = "Microsoft.VisualStudio.Workload.NativeDesktop"
            else:
                workload = "Microsoft.VisualStudio.Workload.VCTools"
            add_visual_studio_component(existing_installation, workload)
        else:
            install_windows_package(
                "Microsoft.VisualStudio.2022.BuildTools",
                "--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended",
            )
    visual_studio = find_visual_studio()
    if visual_studio is None:
        raise SetupError(
            "Visual Studio's C++ tools were not found. In Visual Studio Installer, "
            "add Desktop development with C++, including MSVC v143 and a Windows SDK, then rerun setup."
        )
    if sanitize and find_windows_asan_runtime(visual_studio) is None:
        require_installation_allowed(no_install, "the Visual Studio C++ AddressSanitizer component")
        add_visual_studio_component(visual_studio, "Microsoft.VisualStudio.Component.VC.ASAN")
        if find_windows_asan_runtime(visual_studio) is None:
            raise SetupError(
                "C++ AddressSanitizer was not found after installation. Finish the installer, then rerun setup --sanitize."
            )
    if not cmake_is_available():
        require_installation_allowed(no_install, "CMake 3.21+")
        install_windows_package("Kitware.CMake")
    if not shutil.which("git"):
        require_installation_allowed(no_install, "Git")
        install_windows_package("Git.Git")

    vcpkg = vcpkg_root / "vcpkg.exe"
    if not vcpkg.is_file():
        require_installation_allowed(no_install, "vcpkg")
        if not vcpkg_root.exists():
            run_command(["git", "clone", "https://github.com/microsoft/vcpkg.git", vcpkg_root])
        bootstrap = vcpkg_root / "bootstrap-vcpkg.bat"
        if not bootstrap.is_file():
            raise SetupError(
                f"{vcpkg_root} is not a vcpkg checkout. Choose another directory with --vcpkg-root."
            )
        run_command([bootstrap, "-disableMetrics"])
    if not boost_headers_are_available(vcpkg_root / "installed/x64-windows/include"):
        require_installation_allowed(
            no_install, "Boost.Asio and Boost.CircularBuffer in vcpkg (x64-windows)"
        )
        run_command(
            [
                vcpkg,
                "install",
                "boost-asio:x64-windows",
                "boost-circular-buffer:x64-windows",
                "--disable-metrics",
            ]
        )


def configure_project(arguments, build_directory, vcpkg_root):
    if not cmake_is_available():
        raise SetupError("CMake is missing or too old. Check the installer output and rerun setup.")
    command = [
        "cmake",
        "-S",
        PROJECT_ROOT,
        "-B",
        build_directory,
        "-DBUILD_TESTING=ON",
        f"-DPython3_EXECUTABLE={sys.executable}",
    ]
    if arguments.sanitize:
        configuration = "Debug"
    else:
        configuration = "Release"
    command.extend(
        [
            f"-DCMAKE_BUILD_TYPE={configuration}",
            f"-DENABLE_SANITIZERS={'ON' if arguments.sanitize else 'OFF'}",
        ]
    )
    if platform.system() == "Windows":
        command.extend(
            [
                "-G",
                "Visual Studio 17 2022",
                "-A",
                "x64",
                f"-DCMAKE_TOOLCHAIN_FILE={vcpkg_root / 'scripts/buildsystems/vcpkg.cmake'}",
                "-DVCPKG_TARGET_TRIPLET=x64-windows",
                f"-DCMAKE_GENERATOR_INSTANCE={find_visual_studio()}",
            ]
        )
    run_command(command)


def read_build_settings(build_directory):
    """Read CMake's settings so custom folders cannot silently use the wrong mode."""
    settings = {}
    cache = build_directory / "CMakeCache.txt"
    if cache.is_file():
        for line in cache.read_text(encoding="utf-8").splitlines():
            if line.startswith(("#", "//")) or "=" not in line:
                continue
            name_and_type, value = line.split("=", 1)
            name = name_and_type.split(":", 1)[0]
            settings[name] = value
    return settings


def choose_vcpkg_root(arguments, build_directory):
    if arguments.vcpkg_root is not None:
        return resolve_project_path(arguments.vcpkg_root)
    # Remember a custom toolchain across repeat setup and normal/sanitizer modes.
    # A previous explicit selection takes precedence over environment defaults.
    for directory in [build_directory, PROJECT_ROOT / "build", PROJECT_ROOT / "build-sanitize"]:
        toolchain = read_build_settings(directory).get("CMAKE_TOOLCHAIN_FILE")
        if toolchain:
            toolchain_path = Path(toolchain)
            if toolchain_path.name == "vcpkg.cmake" and toolchain_path.is_file():
                return toolchain_path.parents[2]
    environment_root = os.environ.get("VCPKG_ROOT") or os.environ.get("VCPKG_INSTALLATION_ROOT")
    if environment_root:
        return resolve_project_path(Path(environment_root))
    return Path.home() / "vcpkg"


def build_project(arguments, build_directory, target=None):
    if not (build_directory / "CMakeCache.txt").is_file():
        raise SetupError(
            "Build directory is not configured. Run 'python project.py setup' first "
            "(with the same --sanitize/--build-dir options if used)."
        )
    settings = read_build_settings(build_directory)
    source_directory = settings.get("CMAKE_HOME_DIRECTORY")
    if source_directory and Path(source_directory).resolve() != PROJECT_ROOT:
        raise SetupError(
            "This build belongs to a different checkout location. "
            "Run setup with a fresh --build-dir, then use that directory for build/run/test."
        )
    configured_sanitizers = settings.get("ENABLE_SANITIZERS", "OFF").upper() in (
        "ON",
        "TRUE",
        "YES",
        "1",
    )
    if configured_sanitizers != arguments.sanitize:
        raise SetupError(
            "This directory was configured for a different sanitizer mode. "
            "Use the matching --sanitize flag or rerun setup with your desired options."
        )
    configuration = "Debug" if arguments.sanitize else "Release"
    if (
        not settings.get("CMAKE_CONFIGURATION_TYPES")
        and settings.get("CMAKE_BUILD_TYPE") != configuration
    ):
        raise SetupError(
            "This directory has a different build configuration. Rerun setup with the same options as this command."
        )
    command = [
        "cmake",
        "--build",
        build_directory,
        "--config",
        configuration,
        "--parallel",
        arguments.jobs,
    ]
    if target is not None:
        command.extend(["--target", target])
    run_command(command)


def executable_path(build_directory, executable_name, sanitize):
    if platform.system() == "Windows":
        executable_name += ".exe"
    if read_build_settings(build_directory).get("CMAKE_CONFIGURATION_TYPES"):
        configuration = "Debug" if sanitize else "Release"
        return build_directory / configuration / executable_name
    return build_directory / executable_name


def discover_test_cases(suite):
    """Read function names without importing test files or starting a server."""
    source = PROJECT_ROOT / TEST_FILES[suite]
    if source.suffix == ".cpp":
        return re.findall(r"^void (test_\w+)\(", source.read_text(encoding="utf-8"), re.MULTILINE)
    functions = ast.parse(source.read_text(encoding="utf-8")).body
    return [
        function.name
        for function in functions
        if isinstance(function, ast.FunctionDef) and function.name.startswith("test_")
    ]


def test_project(arguments, build_directory):
    suites = [arguments.suite] if arguments.suite else list(TEST_FILES)
    if arguments.list and arguments.case:
        raise SetupError("Use either --list or --case, not both.")
    if arguments.list:
        for suite in suites:
            print(suite + ":")
            for name in discover_test_cases(suite):
                print("  " + name)
        return
    if arguments.case is not None and not arguments.suite:
        raise SetupError("Select a suite with --case, for example: test matching --case TEST_NAME")
    if arguments.case is not None and arguments.case not in discover_test_cases(arguments.suite):
        raise SetupError(
            "Unknown test case. Use 'python project.py test " + arguments.suite + " --list'."
        )

    if sys.flags.optimize or os.environ.get("PYTHONOPTIMIZE") not in (None, "", "0"):
        raise SetupError("Tests require Python assertions. Remove -O/-OO and PYTHONOPTIMIZE.")
    check_server_port_is_available()
    build_project(arguments, build_directory)
    if arguments.case is not None:
        if Path(TEST_FILES[arguments.suite]).suffix == ".cpp":
            executable = executable_path(
                build_directory, "test_" + arguments.suite, arguments.sanitize
            )
            run_command([executable, arguments.case], timeout=120)
        else:
            server = executable_path(build_directory, "server", arguments.sanitize)
            run_command(
                [
                    sys.executable,
                    PROJECT_ROOT / TEST_FILES[arguments.suite],
                    server,
                    "--test",
                    arguments.case,
                    "--output-dir",
                    build_directory / "test-results" / arguments.case,
                ]
            )
        return
    configuration = "Debug" if arguments.sanitize else "Release"
    command = [
        "ctest",
        "--test-dir",
        build_directory,
        "-C",
        configuration,
        "--output-on-failure",
        "--no-tests=error",
    ]
    if arguments.suite:
        command.extend(["-R", "^" + re.escape(arguments.suite) + "$"])
    run_command(command)


def benchmark_snapshot():
    """Capture inexpensive environment details outside the timed process."""
    details = {"platform": platform.platform(), "architecture": platform.machine(), "cpu": platform.processor(),
               "logical_cpus": os.cpu_count()}
    if hasattr(os, "getloadavg"):
        details["load_average"] = os.getloadavg()
    if platform.system() == "Darwin":
        for name, command in {
            "cpu": ["sysctl", "-n", "machdep.cpu.brand_string"],
            "memory_bytes": ["sysctl", "-n", "hw.memsize"],
            "power": ["pmset", "-g", "batt"],
            "thermal": ["pmset", "-g", "therm"],
            "power_settings": ["pmset", "-g", "custom"],
            "swap": ["sysctl", "vm.swapusage"],
        }.items():
            result = subprocess.run(command, capture_output=True, text=True)
            details[name] = result.stdout.strip() if result.returncode == 0 else "unavailable"
    return details


def benchmark_project(arguments, build_directory):
    if arguments.samples < 1 or arguments.warmup < 0 or arguments.repetitions < 1:
        raise SetupError("Samples/repetitions must be positive and warmup must be nonnegative.")
    if arguments.settle_seconds < 0:
        raise SetupError("--settle-seconds must be nonnegative.")
    if arguments.sanitize and not (arguments.verify or arguments.list):
        raise SetupError("Use a normal Release build for timings; --verify supports sanitizers.")
    check_server_port_is_available()
    if not (build_directory / "CMakeCache.txt").is_file():
        raise SetupError("Run project.py setup before benchmarking.")
    sources = ["server.cpp", "benchmarks/handler_latency.cpp", "project.py", "CMakeLists.txt"]
    hashes = {name: hashlib.sha256((PROJECT_ROOT / name).read_bytes()).hexdigest() for name in sources}
    # Regenerate cached build files so an older checkout also discovers this new target.
    run_command(["cmake", "-S", PROJECT_ROOT, "-B", build_directory])
    build_project(arguments, build_directory, target="handler_latency")
    command = [executable_path(build_directory, "handler_latency", arguments.sanitize)]
    if arguments.case:
        command.extend(["--case", arguments.case])
    if arguments.list or arguments.verify:
        command.append("--list" if arguments.list else "--verify")
        run_command(command)
        return

    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")
    output_directory = (resolve_project_path(arguments.output_dir) if arguments.output_dir
                        else build_directory / "benchmark-results" / stamp)
    output_directory.mkdir(parents=True, exist_ok=False)
    csv_path = output_directory / "samples-summary.csv"
    command.extend(["--samples", str(arguments.samples), "--warmup", str(arguments.warmup),
                    "--repetitions", str(arguments.repetitions), "--output", csv_path])
    commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=PROJECT_ROOT,
                            capture_output=True, text=True)
    changes = subprocess.run(["git", "status", "--porcelain"], cwd=PROJECT_ROOT,
                             capture_output=True, text=True)
    cache = (build_directory / "CMakeCache.txt").read_text(encoding="utf-8")
    build_settings = {}
    for line in cache.splitlines():
        if re.match(r"^(CMAKE_BUILD_TYPE|CMAKE_CXX_COMPILER|CMAKE_CXX_FLAGS\w*|CMAKE_OSX_ARCHITECTURES|CMAKE_GENERATOR|Boost_DIR|ENABLE_SANITIZERS):", line):
            key, value = line.split("=", 1)
            build_settings[key.split(":")[0]] = value
    compiler = build_settings.get("CMAKE_CXX_COMPILER")
    if compiler:
        version_command = [compiler] if platform.system() == "Windows" else [compiler, "--version"]
        version = subprocess.run(version_command, capture_output=True, text=True)
        build_settings["compiler_version"] = (version.stdout + version.stderr).strip()
    metadata = {
        "started_utc": datetime.now(timezone.utc).isoformat(),
        "status": "running", "commit": commit.stdout.strip(),
        "working_tree": changes.stdout.splitlines(), "source_sha256": hashes,
        "samples_per_case_per_run": arguments.samples, "warmup_per_case_per_run": arguments.warmup,
        "repetitions": arguments.repetitions, "case": arguments.case,
        "settle_seconds": arguments.settle_seconds, "configuration": "Release", "build": build_settings,
        "environment_before": benchmark_snapshot(),
        "measurement": "steady_clock elapsed time around handle_msg; includes TCP/UDP initiation, excludes completion",
        "workload": "warm isolated operations; both participants connected; output queues empty at every sample",
    }
    metadata_path = output_directory / "metadata.json"
    metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    print(f"\nSettling for {arguments.settle_seconds:g}s after compilation. Results: {output_directory}", flush=True)
    time.sleep(arguments.settle_seconds)
    try:
        run_command(command)
        for name in sources:
            if hashlib.sha256((PROJECT_ROOT / name).read_bytes()).hexdigest() != hashes[name]:
                raise SetupError("Benchmark/server source changed during the run; discard these measurements.")
        metadata["status"] = "success"
    finally:
        if metadata["status"] == "running":
            metadata["status"] = "failed_or_interrupted"
        metadata["finished_utc"] = datetime.now(timezone.utc).isoformat()
        metadata["environment_after"] = benchmark_snapshot()
        metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")

    with csv_path.open(newline="", encoding="utf-8") as file:
        rows = list(csv.DictReader(file))
    cases = sorted({row["case"] for row in rows if row["case"] != "clock_pair"})
    report = ["# Handler latency results", "",
              "Nanoseconds. Values are medians of each run's p50/p99, not pooled percentiles.",
              "See samples-summary.csv for every run and metadata.json for the environment.", "",
              "| Case | p50 ns | p99 ns | p50 range across runs (ns) |", "| --- | ---: | ---: | ---: |"]
    for case in cases:
        selected = [row for row in rows if row["case"] == case]
        medians = [float(row["p50_ns"]) for row in selected]
        tails = [float(row["p99_ns"]) for row in selected]
        report.append(f"| {case} | {statistics.median(medians):.0f} | {statistics.median(tails):.0f} | "
                      f"{min(medians):.0f}–{max(medians):.0f} |")
    (output_directory / "results.md").write_text("\n".join(report) + "\n", encoding="utf-8")
    print(f"\nSaved results: {output_directory / 'results.md'}", flush=True)


def parse_arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    setup = commands.add_parser("setup", help="Install missing dependencies, configure and build")
    setup.add_argument(
        "--no-install", action="store_true", help="Check dependencies without installing anything"
    )
    setup.add_argument(
        "--vcpkg-root", type=Path, help="Windows: use this vcpkg checkout instead of ~/vcpkg"
    )
    build = commands.add_parser("build", help="Rebuild after changing the code")
    run = commands.add_parser("run", help="Build and start the server")
    terminal = commands.add_parser(
        "terminal", help="Build and start the interactive trading client"
    )
    terminal.add_argument("--host", default="127.0.0.1")
    terminal.add_argument("--port", type=int, default=9000)
    benchmark = commands.add_parser("benchmark", help="Measure isolated server handler latency")
    benchmark.add_argument("--case", help="Run one named workload")
    benchmark.add_argument("--list", action="store_true", help="List available workloads")
    benchmark.add_argument("--verify", action="store_true", help="Check workloads without reporting timings")
    benchmark.add_argument("--samples", type=int, default=10000)
    benchmark.add_argument("--warmup", type=int, default=1000)
    benchmark.add_argument("--repetitions", type=int, default=3)
    benchmark.add_argument("--settle-seconds", type=float, default=5)
    benchmark.add_argument("--output-dir", type=Path, help="New directory for CSV, metadata and Markdown results")
    test = commands.add_parser("test", help="List or run all tests, one suite, or one named case")
    test.add_argument("suite", nargs="?", choices=list(TEST_FILES))
    test.add_argument("--case", help="Run just this function from the selected suite")
    test.add_argument(
        "--list", action="store_true", help="List named cases without building or running anything"
    )
    for command in [setup, build, run, terminal, test, benchmark]:
        command.add_argument(
            "--sanitize",
            action="store_true",
            help="Use a separate Debug build: Windows ASan; macOS/Linux ASan + UBSan",
        )
        command.add_argument("--build-dir", type=Path, help="Use a different build directory")
        command.add_argument(
            "--jobs", type=int, default=2, help="Number of parallel compiler processes (default: 2)"
        )
    return parser.parse_args()


def main():
    arguments = parse_arguments()
    add_common_tools_to_path()
    if arguments.jobs < 1:
        raise SetupError("--jobs must be a positive integer")
    if sys.version_info < (3, 9):
        raise SetupError("Python 3.9 or later is required.")
    if arguments.sanitize:
        if platform.system() == "Windows":
            print("Sanitizers: AddressSanitizer (ASan); UBSan is unavailable with MSVC.")
        else:
            print("Sanitizers: AddressSanitizer (ASan) + UndefinedBehaviorSanitizer (UBSan).")
    if arguments.build_dir:
        build_directory = resolve_project_path(arguments.build_dir)
    elif arguments.sanitize:
        build_directory = PROJECT_ROOT / "build-sanitize"
    else:
        build_directory = PROJECT_ROOT / "build"

    # Windows cannot overwrite a running executable. Apply the same rule on
    # every OS so builds and setup never behave differently because of file locks.
    if arguments.command in ("setup", "build", "run"):
        check_server_port_is_available()

    if arguments.command == "setup":
        vcpkg_root = choose_vcpkg_root(arguments, build_directory)
        print("Setting up for", platform.system(), platform.machine())
        if platform.system() == "Darwin":
            setup_macos(arguments.no_install)
        elif platform.system() == "Linux":
            setup_linux(arguments.no_install)
        elif platform.system() == "Windows":
            setup_windows(arguments.no_install, vcpkg_root, arguments.sanitize)
        else:
            raise SetupError(
                "Automatic setup supports macOS, Linux, and Windows; use CMake manually on this OS."
            )
        configure_project(arguments, build_directory, vcpkg_root)
        build_project(arguments, build_directory)
        options = []
        if arguments.sanitize:
            options.append("--sanitize")
        if arguments.build_dir:
            options.extend(["--build-dir", str(arguments.build_dir)])
        print("\nSetup complete. Next commands:")
        print("  " + format_command(["python", "project.py", "run", *options]))
        print("  " + format_command(["python", "project.py", "test", *options]))
    elif arguments.command == "build":
        build_project(arguments, build_directory)
    elif arguments.command == "run":
        build_project(arguments, build_directory)
        run_command([executable_path(build_directory, "server", arguments.sanitize)])
    elif arguments.command == "terminal":
        if not 1 <= arguments.port <= 65535:
            raise SetupError("--port must be between 1 and 65535")
        # The server may already be running: build only the separate client target.
        build_project(arguments, build_directory, target="terminal")
        run_command(
            [
                executable_path(build_directory, "terminal", arguments.sanitize),
                arguments.host,
                str(arguments.port),
            ]
        )
    elif arguments.command == "test":
        test_project(arguments, build_directory)
    elif arguments.command == "benchmark":
        benchmark_project(arguments, build_directory)


if __name__ == "__main__":
    try:
        main()
    except (SetupError, OSError) as error:
        print("\nError:", error, file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\nStopped.")
        sys.exit(130)

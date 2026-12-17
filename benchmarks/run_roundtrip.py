"""Run the real server and wire client, always cleaning up the server afterwards."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import socket
import subprocess
import tempfile
import time


@contextmanager
def running_server(server_path):
    with socket.socket() as probe:
        probe.settimeout(.25)
        if probe.connect_ex(("127.0.0.1", 9000)) == 0:
            raise RuntimeError("Port 9000 is busy; stop the existing server")
    with tempfile.TemporaryFile(mode="w+") as log:
        server = subprocess.Popen([str(server_path)], stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 10
            while True:
                if server.poll() is not None:
                    raise RuntimeError("Server exited during startup")
                try:
                    with socket.create_connection(("127.0.0.1", 9000), timeout=.2):
                        break
                except OSError:
                    if time.monotonic() > deadline:
                        raise RuntimeError("Server startup timed out")
                    time.sleep(.02)
            yield server
        finally:
            server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()
            log.seek(0)
            output = log.read()
            if output:
                print(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--client", required=True, type=Path)
    args, client_args = parser.parse_known_args()
    if "--list" in client_args:
        return subprocess.call([str(args.client), *client_args])
    with running_server(args.server):
        return subprocess.call([str(args.client), *client_args])


if __name__ == "__main__":
    raise SystemExit(main())

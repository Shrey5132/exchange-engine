"""Socket and process helpers shared by the Python tests.

These helpers only start/stop the real server and pack/send/read messages.
They do not implement matching. The reference model lives in reference_model.py.
"""

import argparse
import collections
import contextlib
import hashlib
import json
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time
import traceback

# Assertions are the test checks; optimized Python must never report a false pass.
if not __debug__:
    raise SystemExit("Tests require Python assertions. Remove -O/-OO and PYTHONOPTIMIZE.")

REGISTER_COMMAND = 0
LOGIN_COMMAND = 1
LOGOUT_COMMAND = 2
DEPOSIT_CASH_COMMAND = 3
DEPOSIT_SHARES_COMMAND = 4
BUY_COMMAND = 5
SELL_COMMAND = 6
CANCEL_BUY_COMMAND = 7
CANCEL_SELL_COMMAND = 8

INVALID_COMMAND_CODE = 0
OPEN_ACCOUNT_SUCCESS_CODE = 1
OPEN_ACCOUNT_FAILURE_CODE = 2
OPEN_ACCOUNT_SERVER_ERROR_CODE = 3
LOGIN_SUCCESS_CODE = 4
LOGIN_USER_ALREADY_LOGGED_IN_FAILURE_CODE = 5
LOGIN_USER_NOT_FOUND_FAILURE_CODE = 6
LOGIN_INCORRECT_PASSWORD_FAILURE_CODE = 7
LOGIN_USER_ALREADY_LOGGED_IN_ELSEWHERE_FAILURE_CODE = 8
LOGOUT_SUCCESS_CODE = 9
LOGOUT_FAILURE_CODE = 10
DEPOSIT_CASH_SUCCESS_CODE = 11
DEPOSIT_CASH_FAILURE_CODE = 12
DEPOSIT_SHARES_SUCCESS_CODE = 13
DEPOSIT_SHARES_FAILURE_CODE = 14

BUY_NOT_LOGGED_IN_CODE = 15
BUY_INVALID_PRICE_CODE = 16
BUY_INVALID_QUANTITY_CODE = 17
BUY_INSUFFICIENT_FUNDS_CODE = 18
BUY_INVALID_REQUEST_ID_CODE = 19
BUY_REJECTED_CODE = 20
BUY_FILLED_CODE = 21
BUY_SERVER_ERROR_CODE = 22
BUY_STORED_CODE = 23

SELL_NOT_LOGGED_IN_CODE = 24
SELL_INVALID_PRICE_CODE = 25
SELL_INVALID_QUANTITY_CODE = 26
SELL_INSUFFICIENT_SHARES_CODE = 27
SELL_INVALID_REQUEST_ID_CODE = 28
SELL_REJECTED_CODE = 29
SELL_FILLED_CODE = 30
SELL_SERVER_ERROR_CODE = 31
SELL_STORED_CODE = 32

CANCEL_BUY_SUCCESS_CODE = 33
CANCEL_BUY_NOT_LOGGED_IN_FAILURE_CODE = 34
CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE = 35

CANCEL_SELL_SUCCESS_CODE = 36
CANCEL_SELL_NOT_LOGGED_IN_FAILURE_CODE = 37
CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE = 38

# Tests start the server locally, so Python and the server have the same byte order.
# '=' means native byte order, standard field sizes, and no automatic padding.
ORDER_MESSAGE_FORMAT = "=B3xIII"
DEPOSIT_AMOUNT_FORMAT = "=Q"

DEFAULT_PASSWORD = 0x11223344556677
SERVER_ADDRESS = ("127.0.0.1", 9000)
SERVER_SOURCE = Path(__file__).resolve().parent.parent / "server.cpp"
SERVER_BINARY = None
OUTPUT_DIRECTORY = None
message_counts = collections.Counter()
connected_test_clients = []


def configure_test_run(test_functions):
    global SERVER_BINARY, OUTPUT_DIRECTORY
    parser = argparse.ArgumentParser(
        description="Test the real exchange server through TCP sockets."
    )
    parser.add_argument("server", type=Path, help="Path to the built server executable")
    parser.add_argument("--output-dir", type=Path, help="Where to write logs and results")
    parser.add_argument(
        "--test",
        choices=[function.__name__ for function in test_functions],
        help="Run one named scenario instead of the complete suite",
    )
    arguments = parser.parse_args()
    SERVER_BINARY = arguments.server.resolve()
    if not SERVER_BINARY.is_file():
        parser.error("Server executable does not exist: " + str(SERVER_BINARY))
    if arguments.output_dir is None:
        OUTPUT_DIRECTORY = Path(tempfile.mkdtemp(prefix="exchange-tests-"))
    else:
        OUTPUT_DIRECTORY = arguments.output_dir.resolve()
    OUTPUT_DIRECTORY.mkdir(parents=True, exist_ok=True)
    print("Test output:", OUTPUT_DIRECTORY, flush=True)
    return arguments.test


def connect_client():
    client = socket.create_connection(SERVER_ADDRESS, timeout=4)
    client.settimeout(4)
    connected_test_clients.append(client)
    return client


def disconnect_client(client):
    client.close()
    if client in connected_test_clients:
        connected_test_clients.remove(client)


def reset_client_connection(client):
    # SO_LINGER with a zero timeout closes with TCP RST rather than a graceful FIN.
    # Winsock uses two unsigned 16-bit fields; Unix uses two native C ints.
    if sys.platform == "win32":
        linger_option = struct.pack("HH", 1, 0)
    else:
        linger_option = struct.pack("ii", 1, 0)
    client.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, linger_option)
    disconnect_client(client)


def make_order_message(message_type, request_id=0, price=0, quantity=0):
    # 1 type byte, 3 unused bytes, then three native-endian 32-bit fields.
    return struct.pack(ORDER_MESSAGE_FORMAT, message_type, request_id, price, quantity)


def make_register_request(user_id, password=DEFAULT_PASSWORD):
    return (
        bytes([REGISTER_COMMAND])
        + password.to_bytes(7, sys.byteorder)
        + user_id.to_bytes(8, sys.byteorder)
    )


def make_login_request(user_id, password=DEFAULT_PASSWORD):
    return (
        bytes([LOGIN_COMMAND])
        + password.to_bytes(7, sys.byteorder)
        + user_id.to_bytes(8, sys.byteorder)
    )


def make_cash_deposit_request(amount):
    return bytes([DEPOSIT_CASH_COMMAND]) + bytes(7) + struct.pack(DEPOSIT_AMOUNT_FORMAT, amount)


def make_share_deposit_request(amount):
    return bytes([DEPOSIT_SHARES_COMMAND]) + bytes(7) + struct.pack(DEPOSIT_AMOUNT_FORMAT, amount)


def reply_to(request, code):
    """Account responses echo the complete request with only its type changed."""
    return bytes([code]) + request[1:]


def send_message(client, message):
    assert len(message) == 16, "send_message requires exactly one complete message"
    client.sendall(message)
    message_counts["commands"] += 1


def receive_reply(client):
    reply = b""
    while len(reply) < 16:
        chunk = client.recv(16 - len(reply))
        assert chunk, "Server disconnected before sending a complete reply"
        reply += chunk
    message_counts["replies"] += 1
    return reply


def check_reply(client, expected_reply):
    actual_reply = receive_reply(client)
    # Order bytes 1-3 are unused; new fill messages do not initialize padding.
    if expected_reply[0] >= BUY_NOT_LOGGED_IN_CODE:
        equal = actual_reply[0] == expected_reply[0] and actual_reply[4:] == expected_reply[4:]
    else:
        equal = actual_reply == expected_reply
    assert equal, (
        "Reply mismatch:\n"
        f"  expected (type, request_id, price, quantity): {struct.unpack(ORDER_MESSAGE_FORMAT, expected_reply)}\n"
        f"  actual   (type, request_id, price, quantity): {struct.unpack(ORDER_MESSAGE_FORMAT, actual_reply)}\n"
        f"  expected bytes: {expected_reply.hex()}\n"
        f"  actual bytes:   {actual_reply.hex()}"
    )


def check_no_reply_yet(client):
    readable_sockets, _, _ = select.select([client], [], [], 0.08)
    assert (
        not readable_sockets
    ), "Server replied or disconnected before receiving the complete message"


def register_and_login(client, user_id):
    """Setup helper: register an account, then authenticate this connection."""
    send_message(client, make_register_request(user_id))
    check_reply(client, reply_to(make_register_request(user_id), OPEN_ACCOUNT_SUCCESS_CODE))
    send_message(client, make_login_request(user_id))
    check_reply(client, reply_to(make_login_request(user_id), LOGIN_SUCCESS_CODE))


def deposit_cash(client, amount):
    """Setup helper: send a cash deposit and require its success reply."""
    send_message(client, make_cash_deposit_request(amount))
    check_reply(client, reply_to(make_cash_deposit_request(amount), DEPOSIT_CASH_SUCCESS_CODE))


def deposit_shares(client, amount):
    """Setup helper: send a share deposit and require its success reply."""
    send_message(client, make_share_deposit_request(amount))
    check_reply(client, reply_to(make_share_deposit_request(amount), DEPOSIT_SHARES_SUCCESS_CODE))


def login_after_disconnect(client, user_id):
    # The old connection's error callback may not have run yet. Retry only the
    # expected temporary login rejection; connection errors still fail the test.
    for attempt in range(100):
        send_message(client, make_login_request(user_id))
        reply = receive_reply(client)
        if reply == reply_to(make_login_request(user_id), LOGIN_SUCCESS_CODE):
            return
        assert reply == reply_to(make_login_request(user_id), LOGIN_USER_ALREADY_LOGGED_IN_ELSEWHERE_FAILURE_CODE), "Unexpected reply while waiting for account release"
        time.sleep(0.01)
    raise AssertionError("Account remained logged in after its connection closed")


def stop_server(process):
    """Reap the server even if graceful termination does not finish in time."""
    if process.poll() is None:
        process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


@contextlib.contextmanager
def running_server(test_name):
    """A 'with' block starts a fresh server and always cleans it up afterward."""
    with socket.socket() as port_probe:
        port_probe.settimeout(0.25)
        if port_probe.connect_ex(SERVER_ADDRESS) == 0:
            raise RuntimeError("Port 9000 is in use; stop the existing server before testing")

    log_path = OUTPUT_DIRECTORY / (test_name + ".log")
    with log_path.open("wb") as server_log:
        process = subprocess.Popen([str(SERVER_BINARY)], stdout=server_log, stderr=server_log)
        try:
            for attempt in range(100):
                assert process.poll() is None, f"Server exited during startup: {process.returncode}"
                try:
                    readiness_client = connect_client()
                    disconnect_client(readiness_client)
                    break
                except ConnectionRefusedError:
                    time.sleep(0.03)
            else:
                raise AssertionError("Server did not start listening within the timeout")

            yield process  # Run the test's Setup / Operation / Checks block here.
            assert process.poll() is None, f"Server exited during the test: {process.returncode}"
        finally:
            for client in connected_test_clients:
                client.close()
            connected_test_clients.clear()
            stop_server(process)

    log_contents = log_path.read_text(encoding="utf-8")
    assert "AddressSanitizer" not in log_contents, log_contents
    assert "runtime error:" not in log_contents, log_contents


def run_tests(test_functions):
    """Run each named test, report failures, and return an exit code for CTest."""
    selected_test = configure_test_run(test_functions)
    original_source_hash = hashlib.sha256(SERVER_SOURCE.read_bytes()).hexdigest()
    results = []
    for test_function in test_functions:
        test_name = test_function.__name__
        if selected_test is not None and test_name != selected_test:
            continue
        print("Running", test_name, flush=True)
        start_time = time.monotonic()
        try:
            test_function()
            result = {"scenario": test_name, "status": "passed"}
        except Exception as error:
            traceback.print_exc()
            result = {"scenario": test_name, "status": "failed", "error": str(error)}
        result["seconds"] = round(time.monotonic() - start_time, 3)
        results.append(result)
        print(json.dumps(result), flush=True)

    final_source_hash = hashlib.sha256(SERVER_SOURCE.read_bytes()).hexdigest()
    assert final_source_hash == original_source_hash, "Tests must not modify server.cpp"
    report = {
        "results": results,
        "counts": dict(message_counts),
        "source_sha256": final_source_hash,
        "source_unchanged": True,
    }
    (OUTPUT_DIRECTORY / "results.json").write_text(
        json.dumps(report, indent=2) + "\n", encoding="utf-8"
    )
    for result in results:
        if result["status"] == "failed":
            return 1
    return 0

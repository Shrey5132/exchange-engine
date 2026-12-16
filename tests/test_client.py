"""Exercise the actual terminal and example bot against a fresh real server."""

import contextlib
import subprocess
import socket
import sys
import time

import test_network_support as network


def executable(name):
    suffix = ".exe" if sys.platform == "win32" else ""
    return network.SERVER_BINARY.parent / (name + suffix)


@contextlib.contextmanager
def terminal(name, port=9000):
    log_path = network.OUTPUT_DIRECTORY / (name + ".log")
    with log_path.open("w", encoding="utf-8") as log:
        process = subprocess.Popen(
            [str(executable("terminal")), "127.0.0.1", str(port)],
            stdin=subprocess.PIPE,
            stdout=log,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            wait_for(process, log_path, "Connected.")
            yield process, log_path
        finally:
            if process.poll() is None:
                send(process, "quit")
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
            process.stdin.close()


def send(process, *lines):
    process.stdin.write("\n".join(lines) + "\n")
    process.stdin.flush()


def wait_for(process, log_path, text, count=1):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        output = log_path.read_text(encoding="utf-8")
        if output.count(text) >= count:
            return output
        assert process.poll() is None, output
        time.sleep(0.01)
    raise AssertionError(f"Did not receive {text!r}:\n{log_path.read_text(encoding='utf-8')}")


def authenticate_terminal(process, log_path, user_id):
    send(process, f"register {user_id} 123")
    wait_for(process, log_path, "Reply open_account_success")
    send(process, f"login {user_id} 123")
    wait_for(process, log_path, "Reply login_success")


def test_terminal_authentication_deposits_orders_cancellations_and_validation():
    with network.running_server("terminal_operations"):
        with terminal("terminal_operations_client") as (process, log):
            # Setup: registration is distinct from login; a wrong password fails.
            send(process, "register 1001 123")
            wait_for(process, log, "Reply open_account_success")
            send(process, "login 1001 124")
            wait_for(process, log, "Reply login_incorrect_password_failure")
            send(process, "login 1001 123")
            wait_for(process, log, "Reply login_success")
            send(process, "deposit cash 1000", "deposit shares 10")
            wait_for(process, log, "Reply deposit_cash_success amount=1000")
            wait_for(process, log, "Reply deposit_shares_success amount=10")

            # Operation / Checks: explicit IDs are preserved, and both cancel sides work.
            send(process, "buy 1 100 5")
            wait_for(process, log, "Reply buy_stored request=1 price=100 quantity=5")
            send(process, "cancel buy 1")
            wait_for(process, log, "Reply cancel_buy_success request=1 price=100 quantity=5")
            send(process, "sell 2 150 2")
            wait_for(process, log, "Reply sell_stored request=2 price=150 quantity=2")
            send(process, "cancel sell 2")
            wait_for(process, log, "Reply cancel_sell_success request=2 price=150 quantity=2")

            # Invalid local input must not consume IDs or crash the client.
            send(process, "buy 3 -1 5", "sell 3 100 4294967296", "buy invalid 100 1", "cancel other 1", "login 1001")
            wait_for(process, log, "Error:", count=5)
            send(process, "buy 3 100 1")
            wait_for(process, log, "Reply buy_stored request=3")
            send(process, "cancel buy 3", "logout")
            wait_for(process, log, "Reply logout_success")
            send(process, "buy 4 100 1")
            wait_for(process, log, "Reply buy_not_logged_in request=4 price=100 quantity=1")
        assert process.returncode == 0


def test_two_terminals_receive_unsolicited_fills_and_multicast_trades():
    with network.running_server("terminal_market_data"):
        with terminal("seller_terminal") as (seller, seller_log), terminal("buyer_terminal") as (
            buyer,
            buyer_log,
        ):
            # Setup: both humans join the same public feed independently.
            authenticate_terminal(seller, seller_log, 2001)
            authenticate_terminal(buyer, buyer_log, 2002)
            send(seller, "deposit shares 6", "trades")
            send(buyer, "deposit cash 1000", "trades")
            wait_for(seller, seller_log, "Queued trades")
            wait_for(buyer, buyer_log, "Queued trades")
            wait_for(seller, seller_log, "Reply deposit_shares_success amount=6")
            wait_for(buyer, buyer_log, "Reply deposit_cash_success amount=1000")

            # Allow the separately scheduled subscriptions to finish.
            time.sleep(0.05)
            # Operation: the seller remains idle while the buyer executes it.
            send(seller, "sell 1 100 3")
            wait_for(seller, seller_log, "Reply sell_stored request=1")
            send(buyer, "buy 1 110 3")

            # Checks: private replies and public events arrive without more stdin.
            wait_for(seller, seller_log, "Reply sell_filled request=1 price=100 quantity=3")
            wait_for(buyer, buyer_log, "Reply buy_filled request=1 price=100 quantity=3")
            wait_for(seller, seller_log, "Trade 0 price=100 quantity=3")
            wait_for(buyer, buyer_log, "Trade 0 price=100 quantity=3")

            # Leaving and rejoining the group must not duplicate receive operations.
            send(seller, "trades off")
            wait_for(seller, seller_log, "Queued trades")
            time.sleep(0.05)
            send(seller, "trades")
            wait_for(seller, seller_log, "Queued trades", count=3)
            time.sleep(0.05)
            send(seller, "sell 2 100 3")
            wait_for(seller, seller_log, "Reply sell_stored request=2")
            send(buyer, "buy 2 110 3")
            wait_for(seller, seller_log, "Trade 1 price=100 quantity=3")
            wait_for(buyer, buyer_log, "Trade 1 price=100 quantity=3")


def test_example_bot_logs_in_places_and_cancels_using_the_shared_client():
    with network.running_server("bot_operations"):
        # Setup: a human creates and funds the bot account, then logs out.
        human = network.connect_client()
        network.send_message(human, network.make_register_request(3001))
        network.check_reply(human, network.reply_to(network.make_register_request(3001), network.OPEN_ACCOUNT_SUCCESS_CODE))
        network.send_message(human, network.make_login_request(3001))
        network.check_reply(human, network.reply_to(network.make_login_request(3001), network.LOGIN_SUCCESS_CODE))
        network.deposit_cash(human, 1000)
        network.send_message(human, network.make_order_message(network.LOGOUT_COMMAND))
        network.check_reply(human, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_SUCCESS_CODE))

        # Operation: the bot authenticates its own connection using the same account.
        result = subprocess.run(
            [str(executable("buy_cancel_bot")), "3001", "100", "5"],
            input=str(network.DEFAULT_PASSWORD) + "\n",
            capture_output=True,
            text=True,
            timeout=15,
        )
        assert result.returncode == 0, result.stdout + result.stderr
        assert "buy_stored request=1" in result.stdout
        assert "cancel_buy_success request=1" in result.stdout

        # Checks: the bot closed its session and returned all reserved cash.
        network.login_after_disconnect(human, 3001)
        network.send_message(human, network.make_order_message(network.BUY_COMMAND, 50, 1, 1000))
        network.check_reply(
            human, network.make_order_message(network.BUY_STORED_CODE, 50, 1, 1000)
        )


def test_terminal_eof_and_help_work_while_socket_reads_are_pending():
    with network.running_server("terminal_eof"):
        # Setup / Operation: EOF must shut down pending reads and the network thread.
        result = subprocess.run(
            [str(executable("terminal"))], input="", capture_output=True, text=True, timeout=8
        )
        assert result.returncode == 0, result.stdout + result.stderr

        # Operation / Checks: local help is available while TCP reads are pending.
        with terminal("disconnected_terminal") as (process, log):
            send(process, "help")
            wait_for(process, log, "Prices and cash are integer cents")
    # The terminal context has reaped its child before the server is stopped.


def test_terminal_help_and_quit_work_after_server_disconnect():
    # Setup: an ephemeral TCP peer lets this test close the connection explicitly.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        with terminal("closed_peer", listener.getsockname()[1]) as (process, log):
            peer, _ = listener.accept()
            # Operation: server-side EOF while the terminal is waiting for a reply.
            peer.close()
            # Error reporting is application policy; local commands and shutdown still work.
            send(process, "help")
            wait_for(process, log, "Prices and cash are integer cents")
        assert process.returncode == 0


def test_client_delivers_trade_sequences_without_imposing_a_gap_policy():
    with network.running_server("client_trade_sequences"):
        with terminal("trade_sequences") as (process, log):
            # Setup: trade reception does not require account authentication.
            send(process, "trades")
            wait_for(process, log, "Queued trades")
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as publisher:
                publisher.setsockopt(
                    socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton("127.0.0.1")
                )
                publisher.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
                destination = ("239.255.0.1", 9001)
                # Trusted participants send valid frames. Sequence interpretation is user policy.
                time.sleep(0.05)
                for tag, sequence in [
                    (network.BUY_FILLED_CODE, 4294967294),
                    (network.SELL_FILLED_CODE, 4294967295),
                    (network.BUY_FILLED_CODE, 0),
                    (network.SELL_FILLED_CODE, 2),
                ]:
                    publisher.sendto(network.make_order_message(tag, sequence, 100, 1), destination)
                    wait_for(process, log, f"Trade {sequence} price=100 quantity=1")
            # Wraparound and gaps are delivered without inventing a recovery policy.
            output = log.read_text(encoding="utf-8")
            assert "[sequence discontinuity]" not in output
            assert "Trade 2 price=100 quantity=1" in output

def test_standalone_trade_receiver_accepts_both_fill_tags():
    log_path = network.OUTPUT_DIRECTORY / "standalone_receiver.log"
    with log_path.open("w", encoding="utf-8") as log:
        receiver = subprocess.Popen([str(executable("trade_receiver"))], stdout=log, stderr=subprocess.STDOUT)
        try:
            wait_for(receiver, log_path, "Listening on")
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as publisher:
                publisher.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton("127.0.0.1"))
                publisher.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
                for sequence, tag in enumerate([network.BUY_FILLED_CODE, network.SELL_FILLED_CODE]):
                    publisher.sendto(network.make_order_message(tag, sequence, 100, 2), ("239.255.0.1", 9001))
                    wait_for(receiver, log_path, f"Trade {sequence}: price=100 cents quantity=2")
        finally:
            network.stop_server(receiver)


if __name__ == "__main__":
    raise SystemExit(
        network.run_tests(
            [
                test_terminal_authentication_deposits_orders_cancellations_and_validation,
                test_two_terminals_receive_unsolicited_fills_and_multicast_trades,
                test_example_bot_logs_in_places_and_cancels_using_the_shared_client,
                test_terminal_eof_and_help_work_while_socket_reads_are_pending,
                test_terminal_help_and_quit_work_after_server_disconnect,
                test_client_delivers_trade_sequences_without_imposing_a_gap_policy,
                test_standalone_trade_receiver_accepts_both_fill_tags,
            ]
        )
    )

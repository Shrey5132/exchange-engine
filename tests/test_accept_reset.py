"""Regression for the accept-loop bug: resetting a connecting client must not
stop the server from accepting future clients. No matching is involved here.
"""

import sys

sys.dont_write_bytecode = True

import test_network_support as network


def test_connection_resets_do_not_stop_accepting_new_clients():
    with network.running_server("accept_reset_new_clients"):
        # Setup: a partial login frame and a harmless request with a known reply.
        partial_login = network.make_login_request(user_id=999)[:7]
        unknown_command = network.make_order_message(255)
        expected_failure = network.make_order_message(network.INVALID_COMMAND_CODE)

        # Operation and checks: try a fresh connection after every forced reset.
        # Repeat 150 times because acceptance/reset timing varies between runs.
        for attempt in range(150):
            aborted_client = network.connect_client()
            aborted_client.sendall(partial_login)
            network.reset_client_connection(aborted_client)

            new_client = network.connect_client()
            network.send_message(new_client, unknown_command)
            network.check_reply(new_client, expected_failure)
            network.disconnect_client(new_client)


def test_existing_client_stays_responsive_during_connection_resets():
    with network.running_server("accept_reset_existing_client"):
        # Setup: keep one established client connected throughout the test.
        established_client = network.connect_client()
        unknown_command = network.make_order_message(255)
        expected_failure = network.make_order_message(network.INVALID_COMMAND_CODE)
        network.send_message(established_client, unknown_command)
        network.check_reply(established_client, expected_failure)
        partial_login = network.make_login_request(user_id=999)[:7]

        # Operation and checks: the existing connection must remain usable too.
        for attempt in range(150):
            aborted_client = network.connect_client()
            aborted_client.sendall(partial_login)
            network.reset_client_connection(aborted_client)

            network.send_message(established_client, unknown_command)
            network.check_reply(established_client, expected_failure)


if __name__ == "__main__":
    raise SystemExit(
        network.run_tests(
            [
                test_connection_resets_do_not_stop_accepting_new_clients,
                test_existing_client_stays_responsive_during_connection_resets,
            ]
        )
    )

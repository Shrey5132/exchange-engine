"""End-to-end tests: run the real server and act as ordinary socket clients.

Read a small test first, such as test_cancel_buy_cannot_cancel_another_account.
Each test starts a fresh server and labels Setup, Operation and Checks.
Only the randomized test uses reference_model.py; the other expected results
are written directly in their scenarios.
"""

import concurrent.futures
import random
import socket
import sys

sys.dont_write_bytecode = True

import reference_model
import test_network_support as network


def test_registering_a_new_account_succeeds():
    with network.running_server("register_new_account"):
        # Setup: an unauthenticated connection and an unused numeric user ID.
        client = network.connect_client()
        user_id = 101

        # Operation.
        network.send_message(client, network.make_register_request(user_id))

        # Checks.
        network.check_reply(client, network.reply_to(network.make_register_request(user_id), network.OPEN_ACCOUNT_SUCCESS_CODE))


def test_registering_an_existing_user_id_fails():
    with network.running_server("duplicate_registration"):
        # Setup.
        alice = network.connect_client()
        another_client = network.connect_client()
        network.register_and_login(alice, user_id=101)

        # Operation.
        network.send_message(another_client, network.make_register_request(user_id=101))

        # Checks.
        network.check_reply(another_client, network.reply_to(network.make_register_request(user_id=101), network.OPEN_ACCOUNT_FAILURE_CODE))


def test_login_with_an_unknown_user_id_fails_without_creating_an_account():
    with network.running_server("unknown_login"):
        # Setup.
        client = network.connect_client()
        user_id = 101

        # Operation.
        network.send_message(client, network.make_login_request(user_id))

        # Checks: login fails, and registration can still create this ID afterward.
        network.check_reply(client, network.reply_to(network.make_login_request(user_id), network.LOGIN_USER_NOT_FOUND_FAILURE_CODE))
        network.send_message(client, network.make_register_request(user_id))
        network.check_reply(client, network.reply_to(network.make_register_request(user_id), network.OPEN_ACCOUNT_SUCCESS_CODE))


def test_login_with_the_wrong_password_fails():
    with network.running_server("wrong_password"):
        # Setup: change the highest password byte to check that all seven matter.
        client = network.connect_client()
        network.send_message(client, network.make_register_request(user_id=101))
        network.check_reply(client, network.reply_to(network.make_register_request(user_id=101), network.OPEN_ACCOUNT_SUCCESS_CODE))
        incorrect_password = network.DEFAULT_PASSWORD ^ (1 << 48)

        # Operation.
        network.send_message(
            client, network.make_login_request(user_id=101, password=incorrect_password)
        )

        # Checks.
        network.check_reply(client, network.reply_to(network.make_login_request(user_id=101, password=incorrect_password), network.LOGIN_INCORRECT_PASSWORD_FAILURE_CODE))


def test_logged_in_session_cannot_log_in_again():
    with network.running_server("same_session_login_twice"):
        # Setup.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=101)

        # Operation.
        network.send_message(alice, network.make_login_request(user_id=101))

        # Checks.
        network.check_reply(alice, network.reply_to(network.make_login_request(user_id=101), network.LOGIN_USER_ALREADY_LOGGED_IN_FAILURE_CODE))


def test_account_cannot_be_logged_in_on_two_connections():
    with network.running_server("second_session_login"):
        # Setup.
        alice = network.connect_client()
        another_client = network.connect_client()
        network.register_and_login(alice, user_id=101)

        # Operation.
        network.send_message(another_client, network.make_login_request(user_id=101))

        # Checks.
        network.check_reply(another_client, network.reply_to(network.make_login_request(user_id=101), network.LOGIN_USER_ALREADY_LOGGED_IN_ELSEWHERE_FAILURE_CODE))


def test_logout_releases_the_account_for_another_connection():
    with network.running_server("logout_releases_account"):
        # Setup.
        original_client = network.connect_client()
        replacement_client = network.connect_client()
        network.register_and_login(original_client, user_id=101)

        # Operation.
        network.send_message(original_client, network.make_order_message(network.LOGOUT_COMMAND))

        # Checks: replacement can log in; repeated logout cannot release its login.
        network.check_reply(original_client, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_SUCCESS_CODE))
        network.send_message(replacement_client, network.make_login_request(user_id=101))
        network.check_reply(replacement_client, network.reply_to(network.make_login_request(user_id=101), network.LOGIN_SUCCESS_CODE))
        network.send_message(original_client, network.make_order_message(network.LOGOUT_COMMAND))
        network.check_reply(original_client, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_FAILURE_CODE))
        network.send_message(original_client, network.make_login_request(user_id=101))
        network.check_reply(original_client, network.reply_to(network.make_login_request(user_id=101), network.LOGIN_USER_ALREADY_LOGGED_IN_ELSEWHERE_FAILURE_CODE))


def test_login_waits_for_a_complete_16_byte_message():
    with network.running_server("fragmented_login"):
        # Setup.
        client = network.connect_client()
        network.send_message(client, network.make_register_request(user_id=101))
        network.check_reply(client, network.reply_to(network.make_register_request(user_id=101), network.OPEN_ACCOUNT_SUCCESS_CODE))
        login_request = network.make_login_request(user_id=101)
        first_fragment = login_request[:5]
        remaining_fragment = login_request[5:]

        # Operation: deliberately send only five bytes first.
        client.sendall(first_fragment)

        # Checks: no handler should run until all 16 bytes have arrived.
        network.check_no_reply_yet(client)
        client.sendall(remaining_fragment)
        network.check_reply(client, network.reply_to(login_request, network.LOGIN_SUCCESS_CODE))


def test_pipelined_commands_are_processed_in_connection_order():
    with network.running_server("pipelined_commands"):
        # Setup.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=101)
        logout = network.make_order_message(network.LOGOUT_COMMAND)
        login = network.make_login_request(user_id=101)
        cash_deposit = network.make_cash_deposit_request(amount=500)
        share_deposit = network.make_share_deposit_request(amount=5)

        # Operation: one socket write contains four separate messages.
        alice.sendall(logout + login + cash_deposit + share_deposit)

        # Checks: login must follow logout; deposits must follow login.
        network.check_reply(alice, network.reply_to(logout, network.LOGOUT_SUCCESS_CODE))  # logout
        network.check_reply(alice, network.reply_to(login, network.LOGIN_SUCCESS_CODE))  # login
        network.check_reply(alice, network.reply_to(cash_deposit, network.DEPOSIT_CASH_SUCCESS_CODE))  # cash
        network.check_reply(alice, network.reply_to(share_deposit, network.DEPOSIT_SHARES_SUCCESS_CODE))  # shares


def test_unknown_command_is_rejected():
    with network.running_server("unknown_command"):
        # Setup.
        client = network.connect_client()
        unknown_command = 255

        # Operation.
        network.send_message(client, network.make_order_message(unknown_command))

        # Checks.
        network.check_reply(client, network.reply_to(network.make_order_message(unknown_command), network.INVALID_COMMAND_CODE))


def test_logout_requires_login():
    with network.running_server("logout_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.LOGOUT_COMMAND, request_id=0)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.LOGOUT_FAILURE_CODE, request_id=0)
        network.check_reply(client, expected_reply)


def test_cash_deposit_requires_login():
    with network.running_server("cash_deposit_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.DEPOSIT_CASH_COMMAND, request_id=0)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.DEPOSIT_CASH_FAILURE_CODE, request_id=0)
        network.check_reply(client, expected_reply)


def test_share_deposit_requires_login():
    with network.running_server("share_deposit_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.DEPOSIT_SHARES_COMMAND, request_id=0)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.DEPOSIT_SHARES_FAILURE_CODE, request_id=0)
        network.check_reply(client, expected_reply)


def test_buy_requires_login():
    with network.running_server("buy_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.BUY_COMMAND, request_id=42)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.BUY_NOT_LOGGED_IN_CODE, request_id=42)
        network.check_reply(client, expected_reply)


def test_sell_requires_login():
    with network.running_server("sell_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.SELL_COMMAND, request_id=42)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.SELL_NOT_LOGGED_IN_CODE, request_id=42)
        network.check_reply(client, expected_reply)


def test_cancel_buy_requires_login():
    with network.running_server("cancel_buy_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=42)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.CANCEL_BUY_NOT_LOGGED_IN_FAILURE_CODE, request_id=42)
        network.check_reply(client, expected_reply)


def test_cancel_sell_requires_login():
    with network.running_server("cancel_sell_requires_login"):
        # Setup: a connected client that has not authenticated.
        client = network.connect_client()
        request = network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=42)

        # Operation.
        network.send_message(client, request)

        # Checks.
        expected_reply = network.make_order_message(network.CANCEL_SELL_NOT_LOGGED_IN_FAILURE_CODE, request_id=42)
        network.check_reply(client, expected_reply)


def test_zero_cash_deposit_succeeds_without_changing_balance():
    with network.running_server("zero_cash_deposit"):
        # Setup.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=101)

        # Operation.
        network.send_message(alice, network.make_cash_deposit_request(amount=0))

        # Checks.
        network.check_reply(alice, network.reply_to(network.make_cash_deposit_request(amount=0), network.DEPOSIT_CASH_SUCCESS_CODE))
        network.send_message(alice, network.make_order_message(network.BUY_COMMAND, request_id=1, price=100, quantity=1))
        network.check_reply(alice, network.make_order_message(network.BUY_INSUFFICIENT_FUNDS_CODE, request_id=1, price=100, quantity=1))


def test_zero_share_deposit_succeeds_without_changing_shares():
    with network.running_server("zero_share_deposit"):
        # Setup.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=101)

        # Operation.
        network.send_message(alice, network.make_share_deposit_request(amount=0))

        # Checks.
        network.check_reply(alice, network.reply_to(network.make_share_deposit_request(amount=0), network.DEPOSIT_SHARES_SUCCESS_CODE))
        network.send_message(alice, network.make_order_message(network.SELL_COMMAND, request_id=1, price=100, quantity=1))
        network.check_reply(alice, network.make_order_message(network.SELL_INSUFFICIENT_SHARES_CODE, request_id=1, price=100, quantity=1))


def test_buy_fills_sellers_in_fifo_order_and_reports_each_fill():
    with network.running_server("buy_fifo_fills"):
        # Setup: Alice and Bob each offer at 100; Alice arrived first.
        alice = network.connect_client()
        bob = network.connect_client()
        charlie = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.register_and_login(bob, user_id=202)
        network.register_and_login(charlie, user_id=203)
        network.deposit_shares(alice, amount=3)
        network.deposit_shares(bob, amount=4)
        network.deposit_cash(charlie, amount=10000)
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=11, price=100, quantity=3),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=11, price=100, quantity=3
            ),
        )
        network.send_message(
            bob,
            network.make_order_message(network.SELL_COMMAND, request_id=22, price=100, quantity=4),
        )
        network.check_reply(
            bob,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=22, price=100, quantity=4
            ),
        )

        # Operation: buy five with a limit of 110 cents.
        network.send_message(
            charlie,
            network.make_order_message(network.BUY_COMMAND, request_id=33, price=110, quantity=5),
        )

        # Checks: fill Alice's three before Bob's two, using the resting price.
        network.check_reply(
            charlie,
            network.make_order_message(network.BUY_FILLED_CODE, request_id=33, price=100, quantity=3),
        )
        network.check_reply(
            charlie,
            network.make_order_message(network.BUY_FILLED_CODE, request_id=33, price=100, quantity=2),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_FILLED_CODE, request_id=11, price=100, quantity=3
            ),
        )
        network.check_reply(
            bob,
            network.make_order_message(
                network.SELL_FILLED_CODE, request_id=22, price=100, quantity=2
            ),
        )
        network.send_message(
            bob, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=22)
        )
        network.check_reply(
            bob,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=22, price=100, quantity=2
            ),
        )
        network.send_message(
            bob, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=22)
        )
        network.check_reply(
            bob, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=22)
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=11)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=11)
        )


def test_non_crossing_buy_and_sell_both_rest_until_cancelled():
    with network.running_server("non_crossing_orders"):
        # Setup.
        buyer = network.connect_client()
        seller = network.connect_client()
        network.register_and_login(buyer, user_id=201)
        network.register_and_login(seller, user_id=202)
        network.deposit_cash(buyer, amount=1000)
        network.deposit_shares(seller, amount=1)
        network.send_message(
            buyer,
            network.make_order_message(network.BUY_COMMAND, request_id=34, price=90, quantity=3),
        )
        network.check_reply(
            buyer,
            network.make_order_message(
                network.BUY_STORED_CODE, request_id=34, price=90, quantity=3
            ),
        )

        # Operation: the ask of 95 does not cross the bid of 90.
        network.send_message(
            seller,
            network.make_order_message(network.SELL_COMMAND, request_id=12, price=95, quantity=1),
        )

        # Checks: no fills, and both orders can be cancelled for their full size.
        network.check_reply(
            seller,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=12, price=95, quantity=1
            ),
        )
        network.send_message(
            buyer, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=34)
        )
        network.check_reply(
            buyer,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=34, price=90, quantity=3
            ),
        )
        network.send_message(
            seller, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=12)
        )
        network.check_reply(
            seller,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=12, price=95, quantity=1
            ),
        )


def test_buy_self_trade_rejection_reports_only_the_unfilled_remainder():
    with network.running_server("buy_self_trade"):
        # Setup: Bob offers one at 80; Alice offers two at 90.
        alice = network.connect_client()
        bob = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.register_and_login(bob, user_id=202)
        network.deposit_cash(alice, amount=1000)
        network.deposit_shares(alice, amount=2)
        network.deposit_shares(bob, amount=1)
        network.send_message(
            bob,
            network.make_order_message(network.SELL_COMMAND, request_id=40, price=80, quantity=1),
        )
        network.check_reply(
            bob,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=40, price=80, quantity=1
            ),
        )
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=41, price=90, quantity=2),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=41, price=90, quantity=2
            ),
        )

        # Operation: Alice tries to buy three at a limit of 100.
        network.send_message(
            alice,
            network.make_order_message(network.BUY_COMMAND, request_id=42, price=100, quantity=3),
        )

        # Checks: one legitimate fill, then rejection of two at the original limit.
        network.check_reply(
            alice,
            network.make_order_message(network.BUY_FILLED_CODE, request_id=42, price=80, quantity=1),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.BUY_REJECTED_CODE, request_id=42, price=100, quantity=2
            ),
        )
        network.check_reply(
            bob,
            network.make_order_message(network.SELL_FILLED_CODE, request_id=40, price=80, quantity=1),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=41)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=41, price=90, quantity=2
            ),
        )


def test_sell_self_trade_rejection_reports_only_the_unfilled_remainder():
    with network.running_server("sell_self_trade"):
        # Setup: Bob bids one at 110; Alice bids two at 100.
        alice = network.connect_client()
        bob = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.register_and_login(bob, user_id=202)
        network.deposit_cash(alice, amount=1000)
        network.deposit_cash(bob, amount=1000)
        network.deposit_shares(alice, amount=3)
        network.send_message(
            bob,
            network.make_order_message(network.BUY_COMMAND, request_id=50, price=110, quantity=1),
        )
        network.check_reply(
            bob,
            network.make_order_message(
                network.BUY_STORED_CODE, request_id=50, price=110, quantity=1
            ),
        )
        network.send_message(
            alice,
            network.make_order_message(network.BUY_COMMAND, request_id=51, price=100, quantity=2),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.BUY_STORED_CODE, request_id=51, price=100, quantity=2
            ),
        )

        # Operation: Alice tries to sell three at a limit of 90.
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=52, price=90, quantity=3),
        )

        # Checks.
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_FILLED_CODE, request_id=52, price=110, quantity=1
            ),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_REJECTED_CODE, request_id=52, price=90, quantity=2
            ),
        )
        network.check_reply(
            bob,
            network.make_order_message(network.BUY_FILLED_CODE, request_id=50, price=110, quantity=1),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=51)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=51, price=100, quantity=2
            ),
        )


def test_cancel_buy_cannot_cancel_another_account():
    with network.running_server("cancel_buy_ownership"):
        # Setup: Alice owns a resting order; Bob knows its request ID.
        alice = network.connect_client()
        bob = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.register_and_login(bob, user_id=202)
        network.deposit_cash(alice, amount=10000)
        network.send_message(
            alice,
            network.make_order_message(network.BUY_COMMAND, request_id=34, price=100, quantity=3),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.BUY_STORED_CODE, request_id=34, price=100, quantity=3
            ),
        )

        # Operation: Bob tries to cancel Alice's request ID.
        network.send_message(
            bob, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=34)
        )

        # Checks: Bob fails; Alice's order still exists and she can cancel it.
        network.check_reply(
            bob, network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, request_id=34)
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=34)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=34, price=100, quantity=3
            ),
        )


def test_duplicate_buy_request_id_does_not_replace_the_original_order():
    with network.running_server("duplicate_buy_request"):
        # Setup.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_cash(alice, amount=10000)
        network.send_message(
            alice,
            network.make_order_message(network.BUY_COMMAND, request_id=34, price=100, quantity=3),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.BUY_STORED_CODE, request_id=34, price=100, quantity=3
            ),
        )

        # Operation: reuse a live request ID with different order fields.
        network.send_message(
            alice,
            network.make_order_message(network.BUY_COMMAND, request_id=34, price=90, quantity=1),
        )

        # Checks.
        network.check_reply(
            alice,
            network.make_order_message(network.BUY_INVALID_REQUEST_ID_CODE, request_id=34, price=90, quantity=1),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=34)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=34, price=100, quantity=3
            ),
        )


def test_cancel_sell_cannot_cancel_another_account():
    with network.running_server("cancel_sell_ownership"):
        # Setup: Alice owns a resting order; Bob knows its request ID.
        alice = network.connect_client()
        bob = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.register_and_login(bob, user_id=202)
        network.deposit_shares(alice, amount=100)
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=34, price=100, quantity=3),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=34, price=100, quantity=3
            ),
        )

        # Operation: Bob tries to cancel Alice's request ID.
        network.send_message(
            bob, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=34)
        )

        # Checks: Bob fails; Alice's order still exists and she can cancel it.
        network.check_reply(
            bob, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=34)
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=34)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=34, price=100, quantity=3
            ),
        )


def test_duplicate_sell_request_id_does_not_replace_the_original_order():
    with network.running_server("duplicate_sell_request"):
        # Setup.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_shares(alice, amount=100)
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=34, price=100, quantity=3),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=34, price=100, quantity=3
            ),
        )

        # Operation: reuse a live request ID with different order fields.
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=34, price=90, quantity=1),
        )

        # Checks.
        network.check_reply(
            alice,
            network.make_order_message(network.SELL_INVALID_REQUEST_ID_CODE, request_id=34, price=90, quantity=1),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=34)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=34, price=100, quantity=3
            ),
        )


def test_offline_sell_can_fill_and_be_cancelled_after_reconnect():
    with network.running_server("offline_order"):
        # Setup: Alice disconnects with five shares resting at 100.
        alice = network.connect_client()
        bob = network.connect_client()
        network.register_and_login(alice, user_id=301)
        network.register_and_login(bob, user_id=302)
        network.deposit_shares(alice, amount=10)
        network.deposit_cash(bob, amount=10000)
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=1, price=100, quantity=5),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=1, price=100, quantity=5
            ),
        )
        network.reset_client_connection(alice)
        # Successful login confirms that the old disconnect callback has finished.
        alice = network.connect_client()
        network.login_after_disconnect(alice, user_id=301)
        network.send_message(alice, network.make_order_message(network.LOGOUT_COMMAND))
        network.check_reply(alice, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_SUCCESS_CODE))

        # Operation: Bob buys two while Alice's account is offline.
        network.send_message(
            bob,
            network.make_order_message(network.BUY_COMMAND, request_id=2, price=100, quantity=2),
        )

        # Checks: Bob gets the fill; Alice can log in and cancel the remaining three.
        network.check_reply(
            bob,
            network.make_order_message(network.BUY_FILLED_CODE, request_id=2, price=100, quantity=2),
        )
        network.send_message(alice, network.make_login_request(user_id=301))
        network.check_reply(alice, network.reply_to(network.make_login_request(user_id=301), network.LOGIN_SUCCESS_CODE))
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=1)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=1, price=100, quantity=3
            ),
        )
        # Ten initial shares minus two sold: exactly eight should be available.
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=3, price=200, quantity=11),
        )
        network.check_reply(
            alice,
            network.make_order_message(network.SELL_INSUFFICIENT_SHARES_CODE, request_id=3, price=200, quantity=11),
        )
        network.send_message(
            alice,
            network.make_order_message(network.SELL_COMMAND, request_id=3, price=200, quantity=8),
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=3, price=200, quantity=8
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=3)
        )
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=3, price=200, quantity=8
            ),
        )


def test_tcp_shutdown_releases_the_account():
    with network.running_server("explicit_close"):
        # Setup.
        original_client = network.connect_client()
        network.register_and_login(original_client, user_id=301)

        # Operation.
        original_client.shutdown(socket.SHUT_WR)

        # Checks: TCP shutdown has no success reply; recv returns EOF instead.
        assert original_client.recv(1) == b"", "TCP shutdown should close the connection"
        replacement_client = network.connect_client()
        network.login_after_disconnect(replacement_client, user_id=301)


def test_repeated_partial_message_disconnects_do_not_leak_sessions():
    with network.running_server("partial_read_disconnects"):
        # Setup: one registered account, then release its initial login.
        first_client = network.connect_client()
        network.register_and_login(first_client, user_id=301)
        network.send_message(first_client, network.make_order_message(network.LOGOUT_COMMAND))
        network.check_reply(first_client, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_SUCCESS_CODE))
        network.disconnect_client(first_client)
        partial_login = network.make_login_request(user_id=301)[:7]

        # Operation: connect, confirm acceptance, send an incomplete frame, reset.
        for connection_number in range(1100):
            client = network.connect_client()
            network.send_message(client, network.make_order_message(255))
            network.check_reply(client, network.reply_to(network.make_order_message(255), network.INVALID_COMMAND_CODE))
            client.sendall(partial_login)
            network.reset_client_connection(client)

        # Checks: the server still accepts a valid login afterward.
        final_client = network.connect_client()
        network.login_after_disconnect(final_client, user_id=301)


def test_repeated_disconnects_with_deposit_replies_pending_do_not_leak_sessions():
    with network.running_server("pending_write_disconnects"):
        # Setup.
        first_client = network.connect_client()
        network.register_and_login(first_client, user_id=301)
        network.send_message(first_client, network.make_order_message(network.LOGOUT_COMMAND))
        network.check_reply(first_client, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_SUCCESS_CODE))
        network.disconnect_client(first_client)

        # Operation: reset without reading the deposit reply. Depending on timing,
        # the server may see the reset before or after applying that deposit.
        for connection_number in range(1100):
            client = network.connect_client()
            network.login_after_disconnect(client, user_id=301)
            network.send_message(client, network.make_cash_deposit_request(amount=1))
            network.reset_client_connection(client)

        # Checks: callbacks have not leaked session/account ownership.
        final_client = network.connect_client()
        network.login_after_disconnect(final_client, user_id=301)


def test_repeated_tcp_shutdowns_do_not_leak_sessions():
    with network.running_server("repeated_explicit_closes"):
        # Setup.
        first_client = network.connect_client()
        network.register_and_login(first_client, user_id=301)
        network.send_message(first_client, network.make_order_message(network.LOGOUT_COMMAND))
        network.check_reply(first_client, network.reply_to(network.make_order_message(network.LOGOUT_COMMAND), network.LOGOUT_SUCCESS_CODE))
        network.disconnect_client(first_client)

        # Operation and checks: verify EOF for every TCP shutdown.
        for connection_number in range(1100):
            client = network.connect_client()
            network.login_after_disconnect(client, user_id=301)
            client.shutdown(socket.SHUT_WR)
            assert client.recv(1) == b"", "TCP shutdown should produce EOF"
            network.disconnect_client(client)

        # Each test exceeds the 1,000-session capacity on its own fresh server.
        final_client = network.connect_client()
        network.login_after_disconnect(final_client, user_id=301)


# These two functions are thread entry points for the concurrency test below.
# Each thread only sends one command. The main test checks all replies explicitly.
def send_one_sell(client, request_id):
    request = network.make_order_message(
        network.SELL_COMMAND, request_id=request_id, price=100, quantity=1
    )
    network.send_message(client, request)


def send_one_buy(client, request_id):
    request = network.make_order_message(
        network.BUY_COMMAND, request_id=request_id, price=100, quantity=1
    )
    network.send_message(client, request)


def test_32_clients_can_submit_orders_concurrently():
    with network.running_server("concurrent_clients"):
        # Setup: 16 sellers each own one share; 16 buyers each own 100 cents.
        sellers = []
        buyers = []
        for seller_idx in range(16):
            seller = network.connect_client()
            network.register_and_login(seller, user_id=400 + seller_idx)
            network.deposit_shares(seller, amount=1)
            sellers.append(seller)
        for buyer_idx in range(16):
            buyer = network.connect_client()
            network.register_and_login(buyer, user_id=500 + buyer_idx)
            network.deposit_cash(buyer, amount=100)
            buyers.append(buyer)

        # Operation: submit all resting sells using separate client threads.
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as threads:
            pending_sends = []
            for seller_idx in range(16):
                pending_sends.append(
                    threads.submit(send_one_sell, sellers[seller_idx], 1000 + seller_idx)
                )
            for pending_send in pending_sends:
                pending_send.result()  # Propagate errors from a client thread.
        for seller_idx in range(16):
            network.check_reply(
                sellers[seller_idx],
                network.make_order_message(
                    network.SELL_STORED_CODE, 1000 + seller_idx, 100, 1
                ),
            )

        # Operation: submit all matching buys concurrently.
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as threads:
            pending_sends = []
            for buyer_idx in range(16):
                pending_sends.append(
                    threads.submit(send_one_buy, buyers[buyer_idx], 2000 + buyer_idx)
                )
            for pending_send in pending_sends:
                pending_send.result()

        # Checks: arrival order is unspecified, but each request must fill once.
        for buyer_idx in range(16):
            network.check_reply(
                buyers[buyer_idx],
                network.make_order_message(network.BUY_FILLED_CODE, 2000 + buyer_idx, 100, 1),
            )
        for seller_idx in range(16):
            network.check_reply(
                sellers[seller_idx],
                network.make_order_message(network.SELL_FILLED_CODE, 1000 + seller_idx, 100, 1),
            )
        for buyer_idx in range(16):
            network.send_message(
                buyers[buyer_idx],
                network.make_order_message(network.CANCEL_BUY_COMMAND, 2000 + buyer_idx),
            )
            network.check_reply(
                buyers[buyer_idx],
                network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, 2000 + buyer_idx),
            )


def test_large_sweep_settles_even_when_the_buyer_is_disconnected():
    with network.running_server("outgoing_queue_limit"):
        # Setup: 1200 one-share asks across four sellers. Splitting among sellers
        # keeps each seller's 300 fills below the 1,000-message outgoing queue limit.
        buyer = network.connect_client()
        network.register_and_login(buyer, user_id=800)
        network.deposit_cash(buyer, amount=120000)
        sellers = []
        for seller_idx in range(4):
            seller = network.connect_client()
            network.register_and_login(seller, user_id=810 + seller_idx)
            network.deposit_shares(seller, amount=300)
            sellers.append(seller)
            for request_id in range(1, 301):
                network.send_message(
                    seller,
                    network.make_order_message(
                        network.SELL_COMMAND, request_id=request_id, price=100, quantity=1
                    ),
                )
                network.check_reply(
                    seller,
                    network.make_order_message(network.SELL_STORED_CODE, request_id, 100, 1),
                )

        # Operation: one buy produces 1200 fill replies before write callbacks run.
        network.send_message(
            buyer,
            network.make_order_message(
                network.BUY_COMMAND, request_id=9000, price=100, quantity=1200
            ),
        )

        # Checks: the buyer hits the queue limit, but every seller receives its fills.
        try:
            while buyer.recv(4096):
                pass  # Drain whatever was sent before the connection closed.
        except ConnectionResetError:
            pass  # Either EOF or TCP reset is acceptable for this forced close.
        network.disconnect_client(buyer)
        for seller in sellers:
            for request_id in range(1, 301):
                network.check_reply(
                    seller, network.make_order_message(network.SELL_FILLED_CODE, request_id, 100, 1)
                )

        # Checks: after reconnect, the buyer has no cash and owns all 1200 shares.
        buyer = network.connect_client()
        network.login_after_disconnect(buyer, user_id=800)
        network.send_message(
            buyer,
            network.make_order_message(network.BUY_COMMAND, request_id=9001, price=1, quantity=1),
        )
        network.check_reply(
            buyer,
            network.make_order_message(network.BUY_INSUFFICIENT_FUNDS_CODE, request_id=9001, price=1, quantity=1),
        )
        network.send_message(
            buyer,
            network.make_order_message(
                network.SELL_COMMAND, request_id=9002, price=100, quantity=1200
            ),
        )
        network.check_reply(
            buyer,
            network.make_order_message(
                network.SELL_STORED_CODE, request_id=9002, price=100, quantity=1200
            ),
        )
        network.send_message(
            buyer, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=9002)
        )
        network.check_reply(
            buyer,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=9002, price=100, quantity=1200
            ),
        )


# The next four helpers are used ONLY by the randomized test. Each computes
# expected state/replies with the model, sends one real command, then compares.
def send_buy_and_check_model(clients, model, account_idx, request_id, price, quantity):
    # Setup: calculate the expected outcome independently of the server.
    expected_replies = reference_model.handle_buy_msg(
        model, account_idx, request_id, price, quantity
    )

    # Operation.
    request = network.make_order_message(
        network.BUY_COMMAND, request_id=request_id, price=price, quantity=quantity
    )
    network.send_message(clients[account_idx], request)

    # Checks: a match may produce replies for several different clients.
    for recipient_idx, replies in expected_replies.items():
        for reply in replies:
            network.check_reply(clients[recipient_idx], reply)


def send_sell_and_check_model(clients, model, account_idx, request_id, price, quantity):
    # Setup.
    expected_replies = reference_model.handle_sell_msg(
        model, account_idx, request_id, price, quantity
    )

    # Operation.
    request = network.make_order_message(
        network.SELL_COMMAND, request_id=request_id, price=price, quantity=quantity
    )
    network.send_message(clients[account_idx], request)

    # Checks.
    for recipient_idx, replies in expected_replies.items():
        for reply in replies:
            network.check_reply(clients[recipient_idx], reply)


def send_cancel_buy_and_check_model(clients, model, account_idx, request_id):
    # Setup.
    expected_replies = reference_model.handle_cancel_buy_msg(model, account_idx, request_id)

    # Operation.
    request = network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=request_id)
    network.send_message(clients[account_idx], request)

    # Checks.
    for reply in expected_replies[account_idx]:
        network.check_reply(clients[account_idx], reply)


def send_cancel_sell_and_check_model(clients, model, account_idx, request_id):
    # Setup.
    expected_replies = reference_model.handle_cancel_sell_msg(model, account_idx, request_id)

    # Operation.
    request = network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=request_id)
    network.send_message(clients[account_idx], request)

    # Checks.
    for reply in expected_replies[account_idx]:
        network.check_reply(clients[account_idx], reply)


def test_random_orders_match_an_independent_account_and_order_book_model():
    with network.running_server("randomized_reference_model"):
        # Setup: eight accounts with identical starting cash and shares.
        # Fixed seed means a failure can be reproduced with the same commands.
        random_numbers = random.Random(82419)
        model = reference_model.ModelState(account_count=8)
        clients = []
        for account_idx in range(8):
            client = network.connect_client()
            network.register_and_login(client, user_id=600 + account_idx)
            network.deposit_cash(client, amount=1000000)
            network.deposit_shares(client, amount=1000)
            clients.append(client)
        commands = [
            network.BUY_COMMAND,
            network.SELL_COMMAND,
            network.CANCEL_BUY_COMMAND,
            network.CANCEL_SELL_COMMAND,
        ]
        command_weights = [35, 35, 15, 15]
        # Include invalid values and bitmap boundaries deliberately.
        candidate_prices = [0, 1, 63, 64, 90, 99, 100, 101, 110, 4095, 4096, 99999, 100000]
        candidate_quantities = [0, 1, 2, 3, 5, 10, 100000]

        # Operation and checks: compare every command's replies immediately.
        for step in range(2500):
            account_idx = random_numbers.randrange(8)
            command = random_numbers.choices(commands, command_weights)[0]
            request_id = random_numbers.randrange(1, 100)
            price = random_numbers.choice(candidate_prices)
            quantity = random_numbers.choice(candidate_quantities)
            try:
                if command == network.BUY_COMMAND:
                    send_buy_and_check_model(
                        clients, model, account_idx, request_id, price, quantity
                    )
                elif command == network.SELL_COMMAND:
                    send_sell_and_check_model(
                        clients, model, account_idx, request_id, price, quantity
                    )
                elif command == network.CANCEL_BUY_COMMAND:
                    send_cancel_buy_and_check_model(clients, model, account_idx, request_id)
                elif command == network.CANCEL_SELL_COMMAND:
                    send_cancel_sell_and_check_model(clients, model, account_idx, request_id)
            except Exception as error:
                raise AssertionError(
                    f"Random step {step}: account={account_idx}, command={command}, "
                    f"request_id={request_id}, price={price}, quantity={quantity}"
                ) from error

        # Checks: cancel all remaining orders so no assets stay reserved.
        for account_idx, request_id in list(model.buy_orders):
            send_cancel_buy_and_check_model(clients, model, account_idx, request_id)
        for account_idx, request_id in list(model.sell_orders):
            send_cancel_sell_and_check_model(clients, model, account_idx, request_id)
        assert not model.buy_orders, "All model buys should be cancelled"
        assert not model.sell_orders, "All model sells should be cancelled"

        # Checks: there is no balance-query command, so probe exact balances.
        # A buy at one cent for balance+1 shares must fail; balance shares must
        # succeed. Then cancel it to restore the cash before checking inventory.
        for account_idx in range(8):
            expected_cash = model.accounts[account_idx].balance
            send_buy_and_check_model(clients, model, account_idx, 5000, 1, expected_cash + 1)
            if expected_cash > 0:
                send_buy_and_check_model(clients, model, account_idx, 5001, 1, expected_cash)
                send_cancel_buy_and_check_model(clients, model, account_idx, 5001)

            expected_shares = model.accounts[account_idx].shares
            send_sell_and_check_model(clients, model, account_idx, 5002, 99999, expected_shares + 1)
            if expected_shares > 0:
                send_sell_and_check_model(clients, model, account_idx, 5003, 99999, expected_shares)
                send_cancel_sell_and_check_model(clients, model, account_idx, 5003)

        total_cash = 0
        total_shares = 0
        for account in model.accounts:
            total_cash += account.balance
            total_shares += account.shares
        assert total_cash == 8000000, "Trading must conserve total cash"
        assert total_shares == 8000, "Trading must conserve total shares"


def test_cancel_buy_removes_the_middle():
    with network.running_server("cancel_buy_middle"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_cash(alice, amount=10000)
        for request_id in [60, 61, 62]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.BUY_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.BUY_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the middle.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=61)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=61, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=61)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, request_id=61)
        )
        # Other orders must still exist with their original remaining quantities.
        for request_id in [60, 62]:
            network.send_message(
                alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=request_id)
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.CANCEL_BUY_SUCCESS_CODE, request_id=request_id, price=100, quantity=1
                ),
            )


def test_cancel_buy_removes_the_head():
    with network.running_server("cancel_buy_head"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_cash(alice, amount=10000)
        for request_id in [60, 61, 62]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.BUY_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.BUY_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the head.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=60)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=60, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=60)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, request_id=60)
        )
        # Other orders must still exist with their original remaining quantities.
        for request_id in [61, 62]:
            network.send_message(
                alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=request_id)
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.CANCEL_BUY_SUCCESS_CODE, request_id=request_id, price=100, quantity=1
                ),
            )


def test_cancel_buy_removes_the_tail():
    with network.running_server("cancel_buy_tail"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_cash(alice, amount=10000)
        for request_id in [60, 61, 62]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.BUY_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.BUY_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the tail.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=62)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=62, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=62)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, request_id=62)
        )
        # Other orders must still exist with their original remaining quantities.
        for request_id in [60, 61]:
            network.send_message(
                alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=request_id)
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.CANCEL_BUY_SUCCESS_CODE, request_id=request_id, price=100, quantity=1
                ),
            )


def test_cancel_buy_removes_the_only_order():
    with network.running_server("cancel_buy_only_order"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_cash(alice, amount=10000)
        for request_id in [60]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.BUY_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.BUY_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the only order.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=60)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_BUY_SUCCESS_CODE, request_id=60, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_BUY_COMMAND, request_id=60)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, request_id=60)
        )


def test_cancel_sell_removes_the_middle():
    with network.running_server("cancel_sell_middle"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_shares(alice, amount=100)
        for request_id in [60, 61, 62]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.SELL_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.SELL_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the middle.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=61)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=61, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=61)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=61)
        )
        # Other orders must still exist with their original remaining quantities.
        for request_id in [60, 62]:
            network.send_message(
                alice,
                network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=request_id),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.CANCEL_SELL_SUCCESS_CODE, request_id=request_id, price=100, quantity=1
                ),
            )


def test_cancel_sell_removes_the_head():
    with network.running_server("cancel_sell_head"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_shares(alice, amount=100)
        for request_id in [60, 61, 62]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.SELL_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.SELL_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the head.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=60)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=60, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=60)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=60)
        )
        # Other orders must still exist with their original remaining quantities.
        for request_id in [61, 62]:
            network.send_message(
                alice,
                network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=request_id),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.CANCEL_SELL_SUCCESS_CODE, request_id=request_id, price=100, quantity=1
                ),
            )


def test_cancel_sell_removes_the_tail():
    with network.running_server("cancel_sell_tail"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_shares(alice, amount=100)
        for request_id in [60, 61, 62]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.SELL_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.SELL_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the tail.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=62)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=62, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=62)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=62)
        )
        # Other orders must still exist with their original remaining quantities.
        for request_id in [60, 61]:
            network.send_message(
                alice,
                network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=request_id),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.CANCEL_SELL_SUCCESS_CODE, request_id=request_id, price=100, quantity=1
                ),
            )


def test_cancel_sell_removes_the_only_order():
    with network.running_server("cancel_sell_only_order"):
        # Setup: place the FIFO orders in the order shown below.
        alice = network.connect_client()
        network.register_and_login(alice, user_id=201)
        network.deposit_shares(alice, amount=100)
        for request_id in [60]:
            network.send_message(
                alice,
                network.make_order_message(
                    network.SELL_COMMAND, request_id=request_id, price=100, quantity=1
                ),
            )
            network.check_reply(
                alice,
                network.make_order_message(
                    network.SELL_STORED_CODE, request_id=request_id, price=100, quantity=1
                ),
            )

        # Operation: cancel the only order.
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=60)
        )

        # Checks: exact cancellation details, and it cannot be cancelled again.
        network.check_reply(
            alice,
            network.make_order_message(
                network.CANCEL_SELL_SUCCESS_CODE, request_id=60, price=100, quantity=1
            ),
        )
        network.send_message(
            alice, network.make_order_message(network.CANCEL_SELL_COMMAND, request_id=60)
        )
        network.check_reply(
            alice, network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id=60)
        )


def test_multicast_subscribers_receive_trades_from_both_matching_directions():
    # Setup: two independent listeners join the default local multicast feed.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as first, socket.socket(
        socket.AF_INET, socket.SOCK_DGRAM
    ) as second:
        membership = socket.inet_aton("239.255.0.1") + socket.inet_aton("127.0.0.1")
        for receiver in (first, second):
            receiver.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            # Asio also sets SO_REUSEPORT for UDP reuse_address on BSD/macOS.
            # Raw Python sockets need the equivalent option explicitly.
            if sys.platform.startswith(("darwin", "freebsd", "openbsd", "netbsd")):
                receiver.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            receiver.bind(("", 9001))
            receiver.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, membership)
            receiver.settimeout(4)
        with network.running_server("multicast_both_directions"):
            seller = network.connect_client()
            buyer = network.connect_client()
            network.register_and_login(seller, user_id=901)
            network.register_and_login(buyer, user_id=902)
            network.deposit_shares(seller, amount=5)
            network.deposit_cash(buyer, amount=1000)

            # Operation: an incoming buy fills a resting ask.
            network.send_message(
                seller, network.make_order_message(network.SELL_COMMAND, 1, 100, 2)
            )
            network.check_reply(
                seller, network.make_order_message(network.SELL_STORED_CODE, 1, 100, 2)
            )
            network.send_message(buyer, network.make_order_message(network.BUY_COMMAND, 1, 110, 2))
            network.check_reply(buyer, network.make_order_message(network.BUY_FILLED_CODE, 1, 100, 2))
            network.check_reply(
                seller, network.make_order_message(network.SELL_FILLED_CODE, 1, 100, 2)
            )

            # Checks: both listeners receive the same single public event.
            expected = network.make_order_message(0, 0, 100, 2)
            assert len(actual := first.recv(1024)) == 16 and actual[4:] == expected[4:]
            assert len(actual := second.recv(1024)) == 16 and actual[4:] == expected[4:]

            # Operation: an incoming sell fills a resting bid.
            network.send_message(buyer, network.make_order_message(network.BUY_COMMAND, 2, 90, 3))
            network.check_reply(
                buyer, network.make_order_message(network.BUY_STORED_CODE, 2, 90, 3)
            )
            network.send_message(seller, network.make_order_message(network.SELL_COMMAND, 2, 80, 3))
            network.check_reply(
                seller, network.make_order_message(network.SELL_FILLED_CODE, 2, 90, 3)
            )
            network.check_reply(buyer, network.make_order_message(network.BUY_FILLED_CODE, 2, 90, 3))

            # Checks: the public sequence is shared across matching directions.
            expected = network.make_order_message(0, 1, 90, 3)
            assert len(actual := first.recv(1024)) == 16 and actual[4:] == expected[4:]
            assert len(actual := second.recv(1024)) == 16 and actual[4:] == expected[4:]


if __name__ == "__main__":
    raise SystemExit(
        network.run_tests(
            [
                test_registering_a_new_account_succeeds,
                test_registering_an_existing_user_id_fails,
                test_login_with_an_unknown_user_id_fails_without_creating_an_account,
                test_login_with_the_wrong_password_fails,
                test_logged_in_session_cannot_log_in_again,
                test_account_cannot_be_logged_in_on_two_connections,
                test_logout_releases_the_account_for_another_connection,
                test_login_waits_for_a_complete_16_byte_message,
                test_pipelined_commands_are_processed_in_connection_order,
                test_unknown_command_is_rejected,
                test_logout_requires_login,
                test_cash_deposit_requires_login,
                test_share_deposit_requires_login,
                test_buy_requires_login,
                test_sell_requires_login,
                test_cancel_buy_requires_login,
                test_cancel_sell_requires_login,
                test_zero_cash_deposit_succeeds_without_changing_balance,
                test_zero_share_deposit_succeeds_without_changing_shares,
                test_buy_fills_sellers_in_fifo_order_and_reports_each_fill,
                test_non_crossing_buy_and_sell_both_rest_until_cancelled,
                test_buy_self_trade_rejection_reports_only_the_unfilled_remainder,
                test_sell_self_trade_rejection_reports_only_the_unfilled_remainder,
                test_cancel_buy_cannot_cancel_another_account,
                test_duplicate_buy_request_id_does_not_replace_the_original_order,
                test_cancel_sell_cannot_cancel_another_account,
                test_duplicate_sell_request_id_does_not_replace_the_original_order,
                test_offline_sell_can_fill_and_be_cancelled_after_reconnect,
                test_tcp_shutdown_releases_the_account,
                test_repeated_partial_message_disconnects_do_not_leak_sessions,
                test_repeated_disconnects_with_deposit_replies_pending_do_not_leak_sessions,
                test_repeated_tcp_shutdowns_do_not_leak_sessions,
                test_32_clients_can_submit_orders_concurrently,
                test_large_sweep_settles_even_when_the_buyer_is_disconnected,
                test_random_orders_match_an_independent_account_and_order_book_model,
                test_cancel_buy_removes_the_middle,
                test_cancel_buy_removes_the_head,
                test_cancel_buy_removes_the_tail,
                test_cancel_buy_removes_the_only_order,
                test_cancel_sell_removes_the_middle,
                test_cancel_sell_removes_the_head,
                test_cancel_sell_removes_the_tail,
                test_cancel_sell_removes_the_only_order,
                test_multicast_subscribers_receive_trades_from_both_matching_directions,
            ]
        )
    )

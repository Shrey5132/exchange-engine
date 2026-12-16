#include "test_support.hpp"

void test_cancel_partially_filled_buy_returns_remaining_assets_and_descriptive_reply() {
    start_test(__func__);
    // Setup: Alice's seven-share order has filled two; five remain reserved.
    reset_server_state();
    const std::uint32_t alice = 0;
    const std::uint32_t bob = 1;
    const std::uint32_t request_id = 123;
    const std::uint32_t price = 100;
    const std::uint32_t cancelled_quantity = 5;
    connect_logged_in_client(alice, alice);
    connect_logged_in_client(bob, bob);
    accounts[alice].balance = 10000;
    accounts[alice].shares = 20;
    accounts[bob].balance = 10000;
    accounts[bob].shares = 20;
    place_buy_order(alice, request_id, price, 7);
    place_sell_order(bob, 456, price, 2);
    finish_outgoing_writes();
    check_reply_type(alice, BUY_STORED_CODE);
    check_reply_type(alice, BUY_FILLED_CODE);
    check_reply_type(bob, SELL_FILLED_CODE);

    Message cancel_request = make_order_message(CANCEL_BUY_COMMAND, request_id, 999, 999);
    // Nonzero unused bytes let us verify that the reply really reuses this buffer.
    cancel_request[1] = 42;
    cancel_request[2] = 43;
    cancel_request[3] = 44;
    Message expected_reply = make_order_message(CANCEL_BUY_SUCCESS_CODE,
                                               request_id, price, cancelled_quantity);
    expected_reply[1] = 42;
    expected_reply[2] = 43;
    expected_reply[3] = 44;

    // Operation: call the same dispatcher the socket read callback uses.
    handle_msg(alice, cancel_request);
    finish_outgoing_writes();

    // Checks: reply reuses the original request but replaces price and quantity.
    check(cancel_request == expected_reply, "Handler should update the original cancel message");
    check(receive_reply(alice) == expected_reply, "Socket reply should contain cancellation details");
    check(accounts[alice].balance == 9800, "Refund the five unfilled shares; keep the 200-cent purchase");
    check(accounts[alice].shares == 22, "Cancellation must preserve the two purchased shares");
    check(buy_order_id_to_idx.empty(), "Cancelled order should leave the lookup map");
    check(buy_price_level_to_order_ll[price].head_idx == NULL_IDX, "Price level should be empty");
    check(free_buy_order_slots.size() == MAX_BUY_ORDERS, "Cancelled slot should be free again");
}

void test_cancelling_the_same_buy_twice_does_not_refund_twice() {
    start_test(__func__);
    // Setup: Alice has already cancelled this order once.
    reset_server_state();
    connect_logged_in_client(0, 0);
    accounts[0].balance = 10000;
    accounts[0].shares = 20;
    place_buy_order(0, 123, 100, 5);
    finish_outgoing_writes();
    check_reply_type(0, BUY_STORED_CODE);
    Message first_cancel = make_order_message(CANCEL_BUY_COMMAND, 123, 0, 0);
    handle_cancel_buy_msg(0, first_cancel);
    finish_outgoing_writes();
    check_reply_type(0, CANCEL_BUY_SUCCESS_CODE);
    std::size_t free_slots_before = free_buy_order_slots.size();

    Message repeated_cancel = make_order_message(CANCEL_BUY_COMMAND, 123, 11, 12);
    repeated_cancel[1] = 42;
    Message expected_reply = repeated_cancel;
    expected_reply[0] = CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE;

    // Operation.
    handle_cancel_buy_msg(0, repeated_cancel);
    finish_outgoing_writes();

    // Checks: failure preserves request bytes and does not return assets again.
    check(repeated_cancel == expected_reply, "Failed cancellation should only change the type byte");
    check(receive_reply(0) == expected_reply, "Failure response should preserve original request fields");
    check(accounts[0].balance == 10000, "Repeated cancellation must not credit cash");
    check(accounts[0].shares == 20, "Repeated cancellation must not credit shares");
    check(free_buy_order_slots.size() == free_slots_before, "Slot must not be freed twice");
}

void test_logged_out_client_cannot_cancel_a_buy() {
    start_test(__func__);
    // Setup: a connected client has logged out of its account.
    reset_server_state();
    connect_logged_in_client(0, 0);
    accounts[0].balance = 10000;
    accounts[0].shares = 20;
    Message logout_request{};
    handle_logout_msg(0, logout_request);
    finish_outgoing_writes();
    check_reply_type(0, LOGOUT_SUCCESS_CODE);
    Message cancel_request = make_order_message(CANCEL_BUY_COMMAND, 123, 11, 12);
    // Nonzero unused bytes let us verify that the reply really reuses this buffer.
    cancel_request[1] = 42;
    Message expected_reply = cancel_request;
    expected_reply[0] = CANCEL_BUY_NOT_LOGGED_IN_FAILURE_CODE;

    // Operation.
    handle_cancel_buy_msg(0, cancel_request);
    finish_outgoing_writes();

    // Checks.
    check(cancel_request == expected_reply, "Logged-out failure should preserve request fields");
    check(receive_reply(0) == expected_reply, "Client should receive side-specific failure");
    check(accounts[0].balance == 10000, "Logged-out request must not affect cash");
    check(accounts[0].shares == 20, "Logged-out request must not affect shares");
}

void test_cancel_partially_filled_sell_returns_remaining_assets_and_descriptive_reply() {
    start_test(__func__);
    // Setup: Alice's seven-share order has filled two; five remain reserved.
    reset_server_state();
    const std::uint32_t alice = 0;
    const std::uint32_t bob = 1;
    const std::uint32_t request_id = 123;
    const std::uint32_t price = 100;
    const std::uint32_t cancelled_quantity = 5;
    connect_logged_in_client(alice, alice);
    connect_logged_in_client(bob, bob);
    accounts[alice].balance = 10000;
    accounts[alice].shares = 20;
    accounts[bob].balance = 10000;
    accounts[bob].shares = 20;
    place_sell_order(alice, request_id, price, 7);
    place_buy_order(bob, 456, price, 2);
    finish_outgoing_writes();
    check_reply_type(alice, SELL_STORED_CODE);
    check_reply_type(alice, SELL_FILLED_CODE);
    check_reply_type(bob, BUY_FILLED_CODE);

    Message cancel_request = make_order_message(CANCEL_SELL_COMMAND, request_id, 999, 999);
    // Nonzero unused bytes let us verify that the reply really reuses this buffer.
    cancel_request[1] = 42;
    cancel_request[2] = 43;
    cancel_request[3] = 44;
    Message expected_reply = make_order_message(CANCEL_SELL_SUCCESS_CODE,
                                               request_id, price, cancelled_quantity);
    expected_reply[1] = 42;
    expected_reply[2] = 43;
    expected_reply[3] = 44;

    // Operation: call the same dispatcher the socket read callback uses.
    handle_msg(alice, cancel_request);
    finish_outgoing_writes();

    // Checks: reply reuses the original request but replaces price and quantity.
    check(cancel_request == expected_reply, "Handler should update the original cancel message");
    check(receive_reply(alice) == expected_reply, "Socket reply should contain cancellation details");
    check(accounts[alice].balance == 10200, "Cancellation must preserve cash from the two sold shares");
    check(accounts[alice].shares == 18, "Return the five unsold shares; the two sold shares stay transferred");
    check(sell_order_id_to_idx.empty(), "Cancelled order should leave the lookup map");
    check(sell_price_level_to_order_ll[price].head_idx == NULL_IDX, "Price level should be empty");
    check(free_sell_order_slots.size() == MAX_SELL_ORDERS, "Cancelled slot should be free again");
}

void test_cancelling_the_same_sell_twice_does_not_refund_twice() {
    start_test(__func__);
    // Setup: Alice has already cancelled this order once.
    reset_server_state();
    connect_logged_in_client(0, 0);
    accounts[0].balance = 10000;
    accounts[0].shares = 20;
    place_sell_order(0, 123, 100, 5);
    finish_outgoing_writes();
    check_reply_type(0, SELL_STORED_CODE);
    Message first_cancel = make_order_message(CANCEL_SELL_COMMAND, 123, 0, 0);
    handle_cancel_sell_msg(0, first_cancel);
    finish_outgoing_writes();
    check_reply_type(0, CANCEL_SELL_SUCCESS_CODE);
    std::size_t free_slots_before = free_sell_order_slots.size();

    Message repeated_cancel = make_order_message(CANCEL_SELL_COMMAND, 123, 11, 12);
    repeated_cancel[1] = 42;
    Message expected_reply = repeated_cancel;
    expected_reply[0] = CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE;

    // Operation.
    handle_cancel_sell_msg(0, repeated_cancel);
    finish_outgoing_writes();

    // Checks: failure preserves request bytes and does not return assets again.
    check(repeated_cancel == expected_reply, "Failed cancellation should only change the type byte");
    check(receive_reply(0) == expected_reply, "Failure response should preserve original request fields");
    check(accounts[0].balance == 10000, "Repeated cancellation must not credit cash");
    check(accounts[0].shares == 20, "Repeated cancellation must not credit shares");
    check(free_sell_order_slots.size() == free_slots_before, "Slot must not be freed twice");
}

void test_logged_out_client_cannot_cancel_a_sell() {
    start_test(__func__);
    // Setup: a connected client has logged out of its account.
    reset_server_state();
    connect_logged_in_client(0, 0);
    accounts[0].balance = 10000;
    accounts[0].shares = 20;
    Message logout_request{};
    handle_logout_msg(0, logout_request);
    finish_outgoing_writes();
    check_reply_type(0, LOGOUT_SUCCESS_CODE);
    Message cancel_request = make_order_message(CANCEL_SELL_COMMAND, 123, 11, 12);
    // Nonzero unused bytes let us verify that the reply really reuses this buffer.
    cancel_request[1] = 42;
    Message expected_reply = cancel_request;
    expected_reply[0] = CANCEL_SELL_NOT_LOGGED_IN_FAILURE_CODE;

    // Operation.
    handle_cancel_sell_msg(0, cancel_request);
    finish_outgoing_writes();

    // Checks.
    check(cancel_request == expected_reply, "Logged-out failure should preserve request fields");
    check(receive_reply(0) == expected_reply, "Client should receive side-specific failure");
    check(accounts[0].balance == 10000, "Logged-out request must not affect cash");
    check(accounts[0].shares == 20, "Logged-out request must not affect shares");
}

int main(int argc, char* argv[]) {
    const std::vector<TestCase> tests = {
        {"test_cancel_partially_filled_buy_returns_remaining_assets_and_descriptive_reply",
         test_cancel_partially_filled_buy_returns_remaining_assets_and_descriptive_reply},
        {"test_cancelling_the_same_buy_twice_does_not_refund_twice",
         test_cancelling_the_same_buy_twice_does_not_refund_twice},
        {"test_logged_out_client_cannot_cancel_a_buy",
         test_logged_out_client_cannot_cancel_a_buy},
        {"test_cancel_partially_filled_sell_returns_remaining_assets_and_descriptive_reply",
         test_cancel_partially_filled_sell_returns_remaining_assets_and_descriptive_reply},
        {"test_cancelling_the_same_sell_twice_does_not_refund_twice",
         test_cancelling_the_same_sell_twice_does_not_refund_twice},
        {"test_logged_out_client_cannot_cancel_a_sell",
         test_logged_out_client_cannot_cancel_a_sell},
    };
    return run_tests(tests, argc, argv);
}

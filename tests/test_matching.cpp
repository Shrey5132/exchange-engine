#include "test_support.hpp"

void test_best_bid_visits_every_price_from_highest_to_lowest() {
    start_test(__func__);
    // Setup: every valid bid price is nonempty, including bitmap word boundaries.
    reset_server_state();
    for (std::uint32_t price = 1; price < MAX_BUY_PRICE_LEVELS; ++price) {
        set_bids_bit(price);
    }

    // Operation and checks: remove the best bid repeatedly.
    for (std::uint32_t price = MAX_BUY_PRICE_LEVELS - 1; price > 0; --price) {
        check(L3_BUY_BITMAP != 0, "Bid bitmap became empty too early");
        check(get_best_bid() == price, "Best bid did not choose the highest remaining price");
        clear_bids_bit(price);
    }
    check(L3_BUY_BITMAP == 0, "Bid root bitmap should be empty");
    for (std::uint64_t word : L1_BUY_BITMAP) {
        check(word == 0, "Bid leaf bitmap should be empty");
    }
    for (std::uint64_t word : L2_BUY_BITMAP) {
        check(word == 0, "Bid middle bitmap should be empty");
    }
}

void test_best_ask_visits_every_price_from_lowest_to_highest() {
    start_test(__func__);
    // Setup.
    reset_server_state();
    for (std::uint32_t price = 1; price < MAX_SELL_PRICE_LEVELS; ++price) {
        set_asks_bit(price);
    }

    // Operation and checks.
    for (std::uint32_t price = 1; price < MAX_SELL_PRICE_LEVELS; ++price) {
        check(L3_SELL_BITMAP != 0, "Ask bitmap became empty too early");
        check(get_best_ask() == price, "Best ask did not choose the lowest remaining price");
        clear_asks_bit(price);
    }
    check(L3_SELL_BITMAP == 0, "Ask root bitmap should be empty");
    for (std::uint64_t word : L1_SELL_BITMAP) {
        check(word == 0, "Ask leaf bitmap should be empty");
    }
    for (std::uint64_t word : L2_SELL_BITMAP) {
        check(word == 0, "Ask middle bitmap should be empty");
    }
}

void test_sell_matches_best_price_then_fifo_and_partially_fills_last_bid() {
    start_test(__func__);
    // Setup: seller at session/account 0; two buyers at 1 and 2.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t first_buyer = 1;
    const std::uint32_t second_buyer = 2;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(first_buyer, first_buyer);
    connect_logged_in_client(second_buyer, second_buyer);
    accounts[seller].shares = 10;
    accounts[first_buyer].balance = 1000;
    accounts[second_buyer].balance = 1000;
    place_buy_order(first_buyer, 11, 110, 2);
    place_buy_order(second_buyer, 22, 110, 3);
    place_buy_order(first_buyer, 33, 100, 5);
    finish_outgoing_writes();
    check_reply_type(first_buyer, BUY_STORED_CODE);
    check_reply_type(first_buyer, BUY_STORED_CODE);
    check_reply_type(second_buyer, BUY_STORED_CODE);

    // Operation: sell 6 shares, consuming 2 + 3 + 1 in that order.
    Message sell_request = make_order_message(SELL_COMMAND, 1, 90, 6);
    handle_sell_msg(seller, sell_request);
    finish_outgoing_writes();

    // Checks: settlement, remaining order, pool counts and exact fill ordering.
    check(accounts[seller].balance == 650, "Seller should receive 2*110 + 3*110 + 1*100");
    check(accounts[seller].shares == 4, "Seller should have four unsold shares");
    check(accounts[first_buyer].shares == 3, "First buyer should receive three shares");
    check(accounts[second_buyer].shares == 3, "Second buyer should receive three shares");
    check(accounts[first_buyer].balance == 280, "First buyer's remaining bids must stay reserved");
    check(accounts[second_buyer].balance == 670, "Second buyer should pay 330 cents");
    check(buy_order_id_to_idx.size() == 1, "Only the partially filled bid should remain");
    check(sell_order_id_to_idx.empty(), "Fully filled sell should not rest");
    std::uint32_t remaining_idx = buy_order_id_to_idx.at(make_order_lookup_key(first_buyer, 33));
    check(buy_orders[remaining_idx].quantity == 4, "Last bid should retain four shares");
    check(get_best_bid() == 100, "Best bid should move to 100");
    check(buy_price_level_to_order_ll[110].head_idx == NULL_IDX, "Price 110 should be empty");
    check(free_buy_order_slots.size() == MAX_BUY_ORDERS - 1, "Only one buy slot should be occupied");
    check(free_sell_order_slots.size() == MAX_SELL_ORDERS, "No sell slot should be occupied");
    check_order_reply(seller, SELL_FILLED_CODE, 1, 110, 2);
    check_order_reply(seller, SELL_FILLED_CODE, 1, 110, 3);
    check_order_reply(seller, SELL_FILLED_CODE, 1, 100, 1);
    check_order_reply(first_buyer, BUY_FILLED_CODE, 11, 110, 2);
    check_order_reply(first_buyer, BUY_FILLED_CODE, 33, 100, 1);
    check_order_reply(second_buyer, BUY_FILLED_CODE, 22, 110, 3);
}

void test_partially_filled_sell_rests_at_its_own_limit_price() {
    start_test(__func__);
    // Setup: two shares bid at 110 cents.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t buyer = 1;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(buyer, buyer);
    accounts[seller].shares = 10;
    accounts[buyer].balance = 1000;
    place_buy_order(buyer, 1, 110, 2);
    finish_outgoing_writes();
    check_reply_type(buyer, BUY_STORED_CODE);

    // Operation: sell five shares with a 100-cent limit.
    Message request = make_order_message(SELL_COMMAND, 1, 100, 5);
    handle_sell_msg(seller, request);
    finish_outgoing_writes();

    // Checks: execution uses 110, but the three-share remainder rests at 100.
    std::uint32_t order_idx = sell_order_id_to_idx.at(make_order_lookup_key(seller, 1));
    check(sell_orders[order_idx].quantity == 3, "Sell remainder should be three");
    check(accounts[seller].shares == 5, "Resting shares must remain reserved");
    check(accounts[seller].balance == 220, "Execution should credit 220 cents");
    check(accounts[buyer].shares == 2, "Buyer should receive two shares");
    check(accounts[buyer].balance == 780, "Buyer should pay 220 cents");
    check(L3_BUY_BITMAP == 0, "The only bid was fully consumed");
    check(get_best_ask() == 100, "Remainder must rest at the incoming limit");
    check_order_reply(seller, SELL_FILLED_CODE, 1, 110, 2);
    check_order_reply(seller, SELL_STORED_CODE, 1, 100, 3);
    check_order_reply(buyer, BUY_FILLED_CODE, 1, 110, 2);
}

void test_orders_do_not_match_when_bid_is_below_ask() {
    start_test(__func__);
    // Setup.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    place_buy_order(1, 1, 90, 2);

    // Operation.
    Message request = make_order_message(SELL_COMMAND, 1, 100, 3);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks.
    check(get_best_bid() == 90, "Bid should remain at 90");
    check(get_best_ask() == 100, "Ask should rest at 100");
    check(accounts[0].shares == 7, "Three selling shares should be reserved");
    check(accounts[1].shares == 0, "No shares should be transferred");
    check(accounts[0].balance == 0, "No cash should be transferred");
    check_order_reply(0, SELL_STORED_CODE, 1, 100, 3);
    check_order_reply(1, BUY_STORED_CODE, 1, 90, 2);
}

void test_sell_rejects_self_trade_remainder_after_filling_another_account() {
    start_test(__func__);
    // Setup: Alice owns the lower bid; Bob owns the better bid.
    reset_server_state();
    const std::uint32_t alice = 0;
    const std::uint32_t bob = 1;
    connect_logged_in_client(alice, alice);
    connect_logged_in_client(bob, bob);
    accounts[alice].shares = 10;
    accounts[alice].balance = 1000;
    accounts[bob].balance = 1000;
    place_buy_order(alice, 1, 100, 5);
    place_buy_order(bob, 1, 110, 2);
    finish_outgoing_writes();
    check_reply_type(alice, BUY_STORED_CODE);
    check_reply_type(bob, BUY_STORED_CODE);

    // Operation: Alice sells five, fills Bob's two, then encounters her own bid.
    Message request = make_order_message(SELL_COMMAND, 2, 90, 5);
    handle_sell_msg(alice, request);
    finish_outgoing_writes();

    // Checks: earlier fill stands; the unsold three shares are returned.
    check(accounts[alice].balance == 720, "Alice should retain her reservation and receive 220");
    check(accounts[alice].shares == 8, "Only two shares should actually be sold");
    check(accounts[bob].shares == 2, "Bob should receive two shares");
    check(accounts[bob].balance == 780, "Bob should pay 220 cents");
    std::uint32_t own_bid_idx = buy_order_id_to_idx.at(make_order_lookup_key(alice, 1));
    check(buy_orders[own_bid_idx].quantity == 5, "Alice's own resting bid must be untouched");
    check(sell_order_id_to_idx.empty(), "Rejected remainder must not rest");
    check(get_best_bid() == 100, "Own bid should remain the best bid");
    check_order_reply(alice, SELL_FILLED_CODE, 2, 110, 2);
    check_order_reply(alice, SELL_REJECTED_CODE, 2, 90, 3);
    check_order_reply(bob, BUY_FILLED_CODE, 1, 110, 2);
}

void test_buy_refunds_price_improvement_and_rejects_self_trade_remainder() {
    start_test(__func__);
    // Setup: Bob sells at 80; Alice has her own resting sell at 90.
    reset_server_state();
    const std::uint32_t alice = 0;
    const std::uint32_t bob = 1;
    connect_logged_in_client(alice, alice);
    connect_logged_in_client(bob, bob);
    accounts[alice].shares = 5;
    accounts[alice].balance = 1000;
    accounts[bob].shares = 2;
    place_sell_order(bob, 1, 80, 2);
    place_sell_order(alice, 1, 90, 5);
    finish_outgoing_writes();
    check_reply_type(bob, SELL_STORED_CODE);
    check_reply_type(alice, SELL_STORED_CODE);

    // Operation: Alice bids 100 for five shares.
    Message request = make_order_message(BUY_COMMAND, 2, 100, 5);
    handle_buy_msg(alice, request);
    finish_outgoing_writes();

    // Checks: Alice pays only 160; unused cash and price improvement are refunded.
    check(accounts[alice].balance == 840, "Alice should pay two shares at 80 cents");
    check(accounts[alice].shares == 2, "Alice should receive two shares");
    check(accounts[bob].balance == 160, "Bob should receive 160 cents");
    check(accounts[bob].shares == 0, "Bob's reserved shares were sold");
    std::uint32_t own_ask_idx = sell_order_id_to_idx.at(make_order_lookup_key(alice, 1));
    check(sell_orders[own_ask_idx].quantity == 5, "Alice's own ask must stay untouched");
    check(buy_order_id_to_idx.empty(), "Rejected buy remainder must not rest");
    check_order_reply(alice, BUY_FILLED_CODE, 2, 80, 2);
    check_order_reply(alice, BUY_REJECTED_CODE, 2, 100, 3);
    check_order_reply(bob, SELL_FILLED_CODE, 1, 80, 2);
}

void test_duplicate_sell_request_id_does_not_change_accounts_or_book() {
    start_test(__func__);
    // Setup: two shares are already reserved; eight are still available.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t buyer = 1;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(buyer, buyer);
    accounts[seller].shares = 10;
    accounts[buyer].balance = 1000;
    place_sell_order(seller, 1, 100, 2);
    place_buy_order(buyer, 1, 99, 1);
    finish_outgoing_writes();
    check_reply_type(seller, SELL_STORED_CODE);
    check_reply_type(buyer, BUY_STORED_CODE);
    std::size_t free_slots_before = free_sell_order_slots.size();

    // Operation: send this scenario's invalid sell.
    Message request = make_order_message(SELL_COMMAND, 1, 99, 1);
    handle_sell_msg(seller, request);
    finish_outgoing_writes();

    // Checks: no matching, extra reservation, or slot allocation occurred.
    check_reply_type(seller, SELL_INVALID_REQUEST_ID_CODE);
    check(accounts[seller].shares == 8, "Rejected sell must not reserve more shares");
    check(accounts[seller].balance == 0, "Rejected sell must not execute");
    check(accounts[buyer].shares == 0, "Buyer must receive no shares");
    check(free_sell_order_slots.size() == free_slots_before, "Rejected sell must not use a slot");
    check(sell_order_id_to_idx.size() == 1, "Original sell must be the only resting sell");
    std::uint32_t original_idx = sell_order_id_to_idx.at(make_order_lookup_key(seller, 1));
    check(sell_orders[original_idx].price == 100, "Original price must not change");
    check(sell_orders[original_idx].quantity == 2, "Original quantity must not change");
}

void test_sell_with_zero_price_does_not_change_accounts_or_book() {
    start_test(__func__);
    // Setup: two shares are already reserved; eight are still available.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t buyer = 1;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(buyer, buyer);
    accounts[seller].shares = 10;
    accounts[buyer].balance = 1000;
    place_sell_order(seller, 1, 100, 2);
    place_buy_order(buyer, 1, 99, 1);
    finish_outgoing_writes();
    check_reply_type(seller, SELL_STORED_CODE);
    check_reply_type(buyer, BUY_STORED_CODE);
    std::size_t free_slots_before = free_sell_order_slots.size();

    // Operation: send this scenario's invalid sell.
    Message request = make_order_message(SELL_COMMAND, 2, 0, 1);
    handle_sell_msg(seller, request);
    finish_outgoing_writes();

    // Checks: no matching, extra reservation, or slot allocation occurred.
    check_reply_type(seller, SELL_INVALID_PRICE_CODE);
    check(accounts[seller].shares == 8, "Rejected sell must not reserve more shares");
    check(accounts[seller].balance == 0, "Rejected sell must not execute");
    check(accounts[buyer].shares == 0, "Buyer must receive no shares");
    check(free_sell_order_slots.size() == free_slots_before, "Rejected sell must not use a slot");
    check(sell_order_id_to_idx.size() == 1, "Original sell must be the only resting sell");
    std::uint32_t original_idx = sell_order_id_to_idx.at(make_order_lookup_key(seller, 1));
    check(sell_orders[original_idx].price == 100, "Original price must not change");
    check(sell_orders[original_idx].quantity == 2, "Original quantity must not change");
}

void test_sell_above_maximum_price_does_not_change_accounts_or_book() {
    start_test(__func__);
    // Setup: two shares are already reserved; eight are still available.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t buyer = 1;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(buyer, buyer);
    accounts[seller].shares = 10;
    accounts[buyer].balance = 1000;
    place_sell_order(seller, 1, 100, 2);
    place_buy_order(buyer, 1, 99, 1);
    finish_outgoing_writes();
    check_reply_type(seller, SELL_STORED_CODE);
    check_reply_type(buyer, BUY_STORED_CODE);
    std::size_t free_slots_before = free_sell_order_slots.size();

    // Operation: send this scenario's invalid sell.
    Message request = make_order_message(SELL_COMMAND, 2, MAX_SELL_PRICE_LEVELS, 1);
    handle_sell_msg(seller, request);
    finish_outgoing_writes();

    // Checks: no matching, extra reservation, or slot allocation occurred.
    check_reply_type(seller, SELL_INVALID_PRICE_CODE);
    check(accounts[seller].shares == 8, "Rejected sell must not reserve more shares");
    check(accounts[seller].balance == 0, "Rejected sell must not execute");
    check(accounts[buyer].shares == 0, "Buyer must receive no shares");
    check(free_sell_order_slots.size() == free_slots_before, "Rejected sell must not use a slot");
    check(sell_order_id_to_idx.size() == 1, "Original sell must be the only resting sell");
    std::uint32_t original_idx = sell_order_id_to_idx.at(make_order_lookup_key(seller, 1));
    check(sell_orders[original_idx].price == 100, "Original price must not change");
    check(sell_orders[original_idx].quantity == 2, "Original quantity must not change");
}

void test_sell_with_zero_quantity_does_not_change_accounts_or_book() {
    start_test(__func__);
    // Setup: two shares are already reserved; eight are still available.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t buyer = 1;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(buyer, buyer);
    accounts[seller].shares = 10;
    accounts[buyer].balance = 1000;
    place_sell_order(seller, 1, 100, 2);
    place_buy_order(buyer, 1, 99, 1);
    finish_outgoing_writes();
    check_reply_type(seller, SELL_STORED_CODE);
    check_reply_type(buyer, BUY_STORED_CODE);
    std::size_t free_slots_before = free_sell_order_slots.size();

    // Operation: send this scenario's invalid sell.
    Message request = make_order_message(SELL_COMMAND, 2, 100, 0);
    handle_sell_msg(seller, request);
    finish_outgoing_writes();

    // Checks: no matching, extra reservation, or slot allocation occurred.
    check_reply_type(seller, SELL_INVALID_QUANTITY_CODE);
    check(accounts[seller].shares == 8, "Rejected sell must not reserve more shares");
    check(accounts[seller].balance == 0, "Rejected sell must not execute");
    check(accounts[buyer].shares == 0, "Buyer must receive no shares");
    check(free_sell_order_slots.size() == free_slots_before, "Rejected sell must not use a slot");
    check(sell_order_id_to_idx.size() == 1, "Original sell must be the only resting sell");
    std::uint32_t original_idx = sell_order_id_to_idx.at(make_order_lookup_key(seller, 1));
    check(sell_orders[original_idx].price == 100, "Original price must not change");
    check(sell_orders[original_idx].quantity == 2, "Original quantity must not change");
}

void test_sell_without_enough_available_shares_does_not_change_accounts_or_book() {
    start_test(__func__);
    // Setup: two shares are already reserved; eight are still available.
    reset_server_state();
    const std::uint32_t seller = 0;
    const std::uint32_t buyer = 1;
    connect_logged_in_client(seller, seller);
    connect_logged_in_client(buyer, buyer);
    accounts[seller].shares = 10;
    accounts[buyer].balance = 1000;
    place_sell_order(seller, 1, 100, 2);
    place_buy_order(buyer, 1, 99, 1);
    finish_outgoing_writes();
    check_reply_type(seller, SELL_STORED_CODE);
    check_reply_type(buyer, BUY_STORED_CODE);
    std::size_t free_slots_before = free_sell_order_slots.size();

    // Operation: send this scenario's invalid sell.
    Message request = make_order_message(SELL_COMMAND, 2, 100, 9);
    handle_sell_msg(seller, request);
    finish_outgoing_writes();

    // Checks: no matching, extra reservation, or slot allocation occurred.
    check_reply_type(seller, SELL_INSUFFICIENT_SHARES_CODE);
    check(accounts[seller].shares == 8, "Rejected sell must not reserve more shares");
    check(accounts[seller].balance == 0, "Rejected sell must not execute");
    check(accounts[buyer].shares == 0, "Buyer must receive no shares");
    check(free_sell_order_slots.size() == free_slots_before, "Rejected sell must not use a slot");
    check(sell_order_id_to_idx.size() == 1, "Original sell must be the only resting sell");
    std::uint32_t original_idx = sell_order_id_to_idx.at(make_order_lookup_key(seller, 1));
    check(sell_orders[original_idx].price == 100, "Original price must not change");
    check(sell_orders[original_idx].quantity == 2, "Original quantity must not change");
}

void test_sell_requires_a_logged_in_account() {
    start_test(__func__);
    // Setup: a connected client has logged out.
    reset_server_state();
    connect_logged_in_client(0, 0);
    Message logout_request{};
    handle_logout_msg(0, logout_request);
    finish_outgoing_writes();
    check_reply_type(0, LOGOUT_SUCCESS_CODE);

    // Operation.
    Message request = make_order_message(SELL_COMMAND, 1, 100, 1);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks.
    check_reply_type(0, SELL_NOT_LOGGED_IN_CODE);
    check(sell_order_id_to_idx.empty(), "Logged-out client must not create an order");
}

void test_full_sell_pool_allows_fully_matched_order() {
    start_test(__func__);
    // Setup: simulate exhausted storage for the incoming side.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    place_buy_order(1, 1, 100, 5);
    finish_outgoing_writes();
    check_reply_type(1, BUY_STORED_CODE);
    free_sell_order_slots.clear();

    // Operation.
    Message request = make_order_message(SELL_COMMAND, 55, 90, 5);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks: completed fills stand; rejected remainders are fully refunded.
    check_order_reply(0, SELL_FILLED_CODE, 55, 100, 5);
    check_order_reply(1, BUY_FILLED_CODE, 1, 100, 5);
    check(accounts[0].balance == 1500, "Cash must include only completed trades");
    check(accounts[0].shares == 5, "Shares must include only completed trades");
    check(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty(), "No rejected remainder may rest");
}

void test_full_buy_pool_allows_fully_matched_order() {
    start_test(__func__);
    // Setup: simulate exhausted storage for the incoming side.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    place_sell_order(1, 1, 100, 5);
    finish_outgoing_writes();
    check_reply_type(1, SELL_STORED_CODE);
    free_buy_order_slots.clear();

    // Operation.
    Message request = make_order_message(BUY_COMMAND, 55, 110, 5);
    handle_buy_msg(0, request);
    finish_outgoing_writes();

    // Checks: completed fills stand; rejected remainders are fully refunded.
    check_order_reply(0, BUY_FILLED_CODE, 55, 100, 5);
    check_order_reply(1, SELL_FILLED_CODE, 1, 100, 5);
    check(accounts[0].balance == 500, "Cash must include only completed trades");
    check(accounts[0].shares == 15, "Shares must include only completed trades");
    check(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty(), "No rejected remainder may rest");
}

void test_full_sell_pool_refunds_partially_matched_order() {
    start_test(__func__);
    // Setup: simulate exhausted storage for the incoming side.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    place_buy_order(1, 1, 100, 5);
    finish_outgoing_writes();
    check_reply_type(1, BUY_STORED_CODE);
    free_sell_order_slots.clear();

    // Operation.
    Message request = make_order_message(SELL_COMMAND, 55, 90, 7);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks: completed fills stand; rejected remainders are fully refunded.
    check_order_reply(0, SELL_FILLED_CODE, 55, 100, 5);
    check_order_reply(1, BUY_FILLED_CODE, 1, 100, 5);
    check_order_reply(0, SELL_SERVER_ERROR_CODE, 55, 90, 2);
    check(accounts[0].balance == 1500, "Cash must include only completed trades");
    check(accounts[0].shares == 5, "Shares must include only completed trades");
    check(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty(), "No rejected remainder may rest");
}

void test_full_buy_pool_refunds_partially_matched_order() {
    start_test(__func__);
    // Setup: simulate exhausted storage for the incoming side.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    place_sell_order(1, 1, 100, 5);
    finish_outgoing_writes();
    check_reply_type(1, SELL_STORED_CODE);
    free_buy_order_slots.clear();

    // Operation.
    Message request = make_order_message(BUY_COMMAND, 55, 110, 7);
    handle_buy_msg(0, request);
    finish_outgoing_writes();

    // Checks: completed fills stand; rejected remainders are fully refunded.
    check_order_reply(0, BUY_FILLED_CODE, 55, 100, 5);
    check_order_reply(1, SELL_FILLED_CODE, 1, 100, 5);
    check_order_reply(0, BUY_SERVER_ERROR_CODE, 55, 110, 2);
    check(accounts[0].balance == 500, "Cash must include only completed trades");
    check(accounts[0].shares == 15, "Shares must include only completed trades");
    check(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty(), "No rejected remainder may rest");
}

void test_full_sell_pool_refunds_unmatched_order() {
    start_test(__func__);
    // Setup: simulate exhausted storage for the incoming side.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    free_sell_order_slots.clear();

    // Operation.
    Message request = make_order_message(SELL_COMMAND, 55, 100, 7);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks: completed fills stand; rejected remainders are fully refunded.
    check_order_reply(0, SELL_SERVER_ERROR_CODE, 55, 100, 7);
    check(accounts[0].balance == 1000, "Cash must include only completed trades");
    check(accounts[0].shares == 10, "Shares must include only completed trades");
    check(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty(), "No rejected remainder may rest");
}

void test_full_buy_pool_refunds_unmatched_order() {
    start_test(__func__);
    // Setup: simulate exhausted storage for the incoming side.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    free_buy_order_slots.clear();

    // Operation.
    Message request = make_order_message(BUY_COMMAND, 55, 100, 7);
    handle_buy_msg(0, request);
    finish_outgoing_writes();

    // Checks: completed fills stand; rejected remainders are fully refunded.
    check_order_reply(0, BUY_SERVER_ERROR_CODE, 55, 100, 7);
    check(accounts[0].balance == 1000, "Cash must include only completed trades");
    check(accounts[0].shares == 10, "Shares must include only completed trades");
    check(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty(), "No rejected remainder may rest");
}


void test_reused_buy_node_does_not_link_two_price_levels() {
    start_test(__func__);
    // Setup: match the head at 100, then reuse its slot for a bid at 90.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    place_buy_order(1, 1, 100, 1);
    place_buy_order(1, 2, 100, 1);
    place_sell_order(0, 1, 100, 1);
    place_buy_order(1, 3, 90, 1);

    // Operation: match both remaining bids.
    Message request = make_order_message(SELL_COMMAND, 2, 90, 2);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks: head/tail boundaries must prevent following stale pointers.
    check(buy_order_id_to_idx.empty(), "All bids should be consumed exactly once");
    check(L3_BUY_BITMAP == 0, "No bid level should remain nonempty");
    check(free_buy_order_slots.size() == MAX_BUY_ORDERS, "Every buy slot should be free");
    check(accounts[0].balance == 290, "Seller should receive 100 + 100 + 90");
    check(accounts[1].shares == 3, "Buyer should receive exactly three shares");
}

void test_reused_sell_node_does_not_link_two_price_levels() {
    start_test(__func__);
    // Setup: match the head at 100, then reuse its slot for an ask at 110.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    place_sell_order(0, 1, 100, 1);
    place_sell_order(0, 2, 100, 1);
    place_buy_order(1, 1, 100, 1);
    place_sell_order(0, 3, 110, 1);

    // Operation.
    Message request = make_order_message(BUY_COMMAND, 2, 110, 2);
    handle_buy_msg(1, request);
    finish_outgoing_writes();

    // Checks.
    check(sell_order_id_to_idx.empty(), "All asks should be consumed exactly once");
    check(L3_SELL_BITMAP == 0, "No ask level should remain nonempty");
    check(free_sell_order_slots.size() == MAX_SELL_ORDERS, "Every sell slot should be free");
    check(accounts[0].balance == 310, "Seller should receive 100 + 100 + 110");
    check(accounts[1].balance == 690, "Buyer should pay exactly 310 cents");
    check(accounts[1].shares == 3, "Buyer should receive exactly three shares");
}

void test_execution_cash_is_calculated_using_64_bits() {
    start_test(__func__);
    // Setup: execution value exceeds the largest 32-bit unsigned integer.
    reset_server_state();
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].shares = 100000;
    accounts[1].balance = 1000000000000ULL;
    place_buy_order(1, 1, 99999, 100000);

    // Operation.
    Message request = make_order_message(SELL_COMMAND, 1, 99998, 100000);
    handle_sell_msg(0, request);
    finish_outgoing_writes();

    // Checks.
    check(accounts[0].balance == 9999900000ULL, "Execution must not truncate to 32 bits");
    check(accounts[1].balance == 990000100000ULL, "Buyer must pay the full 64-bit cost");
    check(accounts[1].shares == 100000, "All shares should transfer");
}

void test_matching_finishes_after_outgoing_queue_disconnects_seller() {
    start_test(__func__);
    // Setup: Alice owns a low bid; Bob owns 120 better one-share bids.
    reset_server_state();
    const std::uint32_t alice = 0;
    const std::uint32_t bob = 1;
    connect_logged_in_client(alice, alice);
    connect_logged_in_client(bob, bob);
    accounts[alice].shares = 200;
    accounts[alice].balance = 1000;
    accounts[bob].balance = 100000;
    place_buy_order(alice, 1, 90, 5);
    finish_outgoing_writes();
    check_reply_type(alice, BUY_STORED_CODE);
    for (std::uint32_t request_id = 1; request_id <= 120; ++request_id) {
        place_buy_order(bob, request_id, 100, 1);
        // Drain acknowledgements so setup itself does not disconnect Bob.
        if (request_id % 30 == 0) {
            finish_outgoing_writes();
            for (int reply_idx = 0; reply_idx < 30; ++reply_idx) {
                check_reply_type(bob, BUY_STORED_CODE);
            }
        }
    }

    // Operation: one handler generates more replies than either queue can hold.
    Message request = make_order_message(SELL_COMMAND, 2, 90, 123);
    handle_sell_msg(alice, request);
    finish_outgoing_writes();

    // Checks: complete 120 trades, then reject the self-trade remainder despite
    // close_session() having cleared Alice's session.account_idx during matching.
    check(!sessions[alice].active, "Alice should be disconnected at the queue limit");
    check(accounts[alice].session_idx == NULL_IDX, "Alice's account should be offline");
    check(accounts[alice].shares == 80, "Only the 120 legitimate shares should be sold");
    check(accounts[alice].balance == 12550, "Trades must settle and own bid must remain reserved");
    check(accounts[bob].shares == 120, "Bob should receive all 120 shares");
    check(accounts[bob].balance == 88000, "Bob should pay 12000 cents");
    check(buy_order_id_to_idx.size() == 1, "Alice's own bid must be the only remaining bid");
    std::uint32_t own_bid_idx = buy_order_id_to_idx.at(make_order_lookup_key(alice, 1));
    check(buy_orders[own_bid_idx].quantity == 5, "Alice's own bid should stay unchanged");
    check(sell_order_id_to_idx.empty(), "Self-trade remainder must not rest");
    check(get_best_bid() == 90, "Remaining bid should be at 90");
}

int main(int argc, char* argv[]) {
    const std::vector<TestCase> tests = {
        {"test_best_bid_visits_every_price_from_highest_to_lowest",
         test_best_bid_visits_every_price_from_highest_to_lowest},
        {"test_best_ask_visits_every_price_from_lowest_to_highest",
         test_best_ask_visits_every_price_from_lowest_to_highest},
        {"test_sell_matches_best_price_then_fifo_and_partially_fills_last_bid",
         test_sell_matches_best_price_then_fifo_and_partially_fills_last_bid},
        {"test_partially_filled_sell_rests_at_its_own_limit_price",
         test_partially_filled_sell_rests_at_its_own_limit_price},
        {"test_orders_do_not_match_when_bid_is_below_ask",
         test_orders_do_not_match_when_bid_is_below_ask},
        {"test_sell_rejects_self_trade_remainder_after_filling_another_account",
         test_sell_rejects_self_trade_remainder_after_filling_another_account},
        {"test_buy_refunds_price_improvement_and_rejects_self_trade_remainder",
         test_buy_refunds_price_improvement_and_rejects_self_trade_remainder},
        {"test_duplicate_sell_request_id_does_not_change_accounts_or_book",
         test_duplicate_sell_request_id_does_not_change_accounts_or_book},
        {"test_sell_with_zero_price_does_not_change_accounts_or_book",
         test_sell_with_zero_price_does_not_change_accounts_or_book},
        {"test_sell_above_maximum_price_does_not_change_accounts_or_book",
         test_sell_above_maximum_price_does_not_change_accounts_or_book},
        {"test_sell_with_zero_quantity_does_not_change_accounts_or_book",
         test_sell_with_zero_quantity_does_not_change_accounts_or_book},
        {"test_sell_without_enough_available_shares_does_not_change_accounts_or_book",
         test_sell_without_enough_available_shares_does_not_change_accounts_or_book},
        {"test_sell_requires_a_logged_in_account",
         test_sell_requires_a_logged_in_account},
        {"test_full_sell_pool_allows_fully_matched_order", test_full_sell_pool_allows_fully_matched_order},
        {"test_full_buy_pool_allows_fully_matched_order", test_full_buy_pool_allows_fully_matched_order},
        {"test_full_sell_pool_refunds_partially_matched_order", test_full_sell_pool_refunds_partially_matched_order},
        {"test_full_buy_pool_refunds_partially_matched_order", test_full_buy_pool_refunds_partially_matched_order},
        {"test_full_sell_pool_refunds_unmatched_order", test_full_sell_pool_refunds_unmatched_order},
        {"test_full_buy_pool_refunds_unmatched_order", test_full_buy_pool_refunds_unmatched_order},
        {"test_reused_buy_node_does_not_link_two_price_levels",
         test_reused_buy_node_does_not_link_two_price_levels},
        {"test_reused_sell_node_does_not_link_two_price_levels",
         test_reused_sell_node_does_not_link_two_price_levels},
        {"test_execution_cash_is_calculated_using_64_bits",
         test_execution_cash_is_calculated_using_64_bits},
        {"test_matching_finishes_after_outgoing_queue_disconnects_seller",
         test_matching_finishes_after_outgoing_queue_disconnects_seller},
    };
    return run_tests(tests, argc, argv);
}

// A small API example, not a trading strategy: log in, place one buy, cancel its
// resting remainder, then exit. Register and fund the account beforehand.
#include "client.hpp"
#include <charconv>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

// This example supplies the event handlers declared by client.hpp.
inline constexpr std::uint32_t order_id = 1;
std::uint32_t order_price, remaining_quantity;
int status = 1;
asio::steady_timer deadline(io);

void finish() { deadline.cancel(); close_session(); }
void handle_invalid_command(Message&) {
    std::cerr << "invalid_command\n"; finish();
}
void handle_open_account_success(std::uint64_t) {}
void handle_open_account_failure(std::uint64_t) {}
void handle_open_account_server_error(std::uint64_t) {}
void handle_login_success(std::uint64_t) {
    buy(order_id, order_price, remaining_quantity);
}
void handle_login_user_already_logged_in_failure(std::uint64_t) {
    std::cerr << "login_user_already_logged_in_failure\n"; finish();
}
void handle_login_user_not_found_failure(std::uint64_t) {
    std::cerr << "login_user_not_found_failure\n"; finish();
}
void handle_login_incorrect_password_failure(std::uint64_t) {
    std::cerr << "login_incorrect_password_failure\n"; finish();
}
void handle_login_user_already_logged_in_elsewhere_failure(std::uint64_t) {
    std::cerr << "login_user_already_logged_in_elsewhere_failure\n"; finish();
}
void handle_logout_success() {}
void handle_logout_failure() {}
void handle_deposit_cash_success(std::uint64_t) {}
void handle_deposit_cash_failure(std::uint64_t) {}
void handle_deposit_shares_success(std::uint64_t) {}
void handle_deposit_shares_failure(std::uint64_t) {}
void handle_buy_not_logged_in(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_not_logged_in\n"; finish();
}
void handle_buy_invalid_price(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_invalid_price\n"; finish();
}
void handle_buy_invalid_quantity(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_invalid_quantity\n"; finish();
}
void handle_buy_insufficient_funds(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_insufficient_funds\n"; finish();
}
void handle_buy_invalid_request_id(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_invalid_request_id\n"; finish();
}
void handle_buy_rejected(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_rejected\n"; finish();
}
void handle_buy_filled(std::uint32_t request_id, std::uint32_t, std::uint32_t quantity) {
    std::cout << "buy_filled request=" << request_id << std::endl;
    if (request_id != order_id) return;
    remaining_quantity -= quantity;
    if (remaining_quantity == 0) { status = 0; finish(); }
}
void handle_buy_server_error(std::uint32_t, std::uint32_t, std::uint32_t) {
    std::cerr << "buy_server_error\n"; finish();
}
void handle_buy_stored(std::uint32_t request_id, std::uint32_t, std::uint32_t) {
    std::cout << "buy_stored request=" << request_id << std::endl;
    if (request_id == order_id) cancel_buy(request_id);
}
void handle_sell_not_logged_in(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_invalid_price(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_invalid_quantity(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_insufficient_shares(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_invalid_request_id(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_rejected(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_filled(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_server_error(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_stored(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_cancel_buy_success(std::uint32_t request_id, std::uint32_t, std::uint32_t) {
    std::cout << "cancel_buy_success request=" << request_id << std::endl;
    if (request_id == order_id) { status = 0; finish(); }
}
void handle_cancel_buy_not_logged_in_failure(std::uint32_t) {
    std::cerr << "cancel_buy_not_logged_in_failure\n"; finish();
}
void handle_cancel_buy_invalid_request_id_failure(std::uint32_t) {
    std::cerr << "cancel_buy_invalid_request_id_failure\n"; finish();
}
void handle_cancel_sell_success(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_cancel_sell_not_logged_in_failure(std::uint32_t) {}
void handle_cancel_sell_invalid_request_id_failure(std::uint32_t) {}
void handle_trade(std::uint32_t, std::uint32_t, std::uint32_t) {}

std::uint64_t parse_number(const std::string& text, std::uint64_t maximum) {
    std::uint64_t value = 0;
    auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size() || value > maximum)
        throw std::invalid_argument("Expected an in-range decimal integer");
    return value;
}

int main(int argc, char* argv[]) {
    if (argc != 4) {
        std::cerr << "Usage: buy_cancel_bot USER_ID PRICE_CENTS QUANTITY\n";
        return 1;
    }
    try {
        auto user = parse_number(argv[1], std::numeric_limits<std::uint64_t>::max());
        order_price = static_cast<std::uint32_t>(parse_number(argv[2], 99999));
        remaining_quantity = static_cast<std::uint32_t>(parse_number(argv[3], UINT32_MAX));
        std::cerr << "Numeric password (visible in this minimal example): " << std::flush;
        std::string password_text;
        if (!std::getline(std::cin, password_text)) return 1;
        auto password = parse_number(password_text, 0x00FFFFFFFFFFFFFFULL);

        deadline.expires_after(std::chrono::seconds(10));
        deadline.async_wait([](boost::system::error_code error) {
            if (!error) { std::cerr << "Bot timed out\n"; finish(); }
        });
        open_session();
        login(user, password);
        io.run();
        return status;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

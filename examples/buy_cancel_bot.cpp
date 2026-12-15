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
void handle_success() { buy(order_id, order_price, remaining_quantity); }
void handle_failure() { std::cerr << "Request failed\n"; finish(); }
void handle_server_error() { std::cerr << "Server error\n"; finish(); }
void handle_fill_buy(std::uint32_t id, std::uint32_t, std::uint32_t quantity) {
    std::cout << "buy_fill request=" << id << std::endl;
    if (id != order_id) return;
    remaining_quantity -= quantity;
    if (remaining_quantity == 0) { status = 0; finish(); }
}
void handle_buy_order_in_book(std::uint32_t id, std::uint32_t, std::uint32_t) {
    std::cout << "buy_resting request=" << id << std::endl;
    if (id == order_id) cancel_buy(id);
}
void handle_cancel_buy_success(std::uint32_t id, std::uint32_t, std::uint32_t) {
    std::cout << "cancel_buy_success request=" << id << std::endl;
    if (id == order_id) { status = 0; finish(); }
}
void handle_reject_buy(std::uint32_t, std::uint32_t, std::uint32_t) { finish(); }
void handle_reject_sell(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_fill_sell(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_order_in_book(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_cancel_buy_failure(std::uint32_t) { finish(); }
void handle_cancel_sell_failure(std::uint32_t) {}
void handle_cancel_sell_success(std::uint32_t, std::uint32_t, std::uint32_t) {}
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

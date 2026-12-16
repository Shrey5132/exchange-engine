#include "client.hpp"
#include <charconv>
#include <iostream>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

std::mutex output_mutex;

void print_line(const std::string& text) {
    std::lock_guard<std::mutex> lock(output_mutex);
    std::cout << text << std::endl;
}

void help() {
    print_line(
        "register USER_ID PASSWORD | login USER_ID PASSWORD\n"
        "logout\n"
        "deposit cash CENTS | deposit shares QUANTITY\n"
        "buy REQUEST_ID PRICE_CENTS QUANTITY | sell REQUEST_ID PRICE_CENTS QUANTITY\n"
        "cancel buy REQUEST_ID | cancel sell REQUEST_ID\n"
        "trades | trades off\n"
        "help | disconnect | quit\n"
        "Prices and cash are integer cents. IDs/passwords accept decimal or 0x hex.\n"
        "Replies arrive asynchronously; queued requests are not yet confirmed.");
}

std::uint64_t number(const std::string& text, std::uint64_t maximum) {
    std::uint64_t value = 0;
    std::size_t offset = text.starts_with("0x") ? 2 : 0;
    auto result = std::from_chars(text.data() + offset, text.data() + text.size(),
                                  value, offset ? 16 : 10);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size() || value > maximum)
        throw std::invalid_argument("Invalid or out-of-range integer: " + text);
    return value;
}

// Runs on the TCP io thread. Trade callbacks run on market_io. Validation has no
// effect on the server until the corresponding client operation queues a request.
void execute(const std::vector<std::string>& words) {
    try {
        const std::string& command = words[0];
        if (command != "trades" && !active)
            throw std::runtime_error("TCP connection is closed; restart the terminal to reconnect");
        const auto u32_max = std::numeric_limits<std::uint32_t>::max();
        const auto u64_max = std::numeric_limits<std::uint64_t>::max();
        if ((command == "register" || command == "login") && words.size() == 3) {
            auto user = number(words[1], u64_max);
            auto password = number(words[2], 0x00FFFFFFFFFFFFFFULL);
            if (command == "register") open_account(user, password);
            else login(user, password);
        } else if (command == "logout" && words.size() == 1) {
            logout();
        } else if (command == "deposit" && words.size() == 3) {
            auto amount = number(words[2], u64_max);
            if (words[1] == "cash") deposit_cash(amount);
            else if (words[1] == "shares") deposit_shares(amount);
            else throw std::invalid_argument("Use deposit cash or deposit shares");
        } else if ((command == "buy" || command == "sell") && words.size() == 4) {
            auto id = static_cast<std::uint32_t>(number(words[1], u32_max));
            auto price = static_cast<std::uint32_t>(number(words[2], u32_max));
            auto quantity = static_cast<std::uint32_t>(number(words[3], u32_max));
            if (command == "buy") buy(id, price, quantity);
            else sell(id, price, quantity);
            if (!active) throw std::runtime_error("TCP connection closed while queuing the request");
            print_line("Queued " + command + " request " + std::to_string(id));
            return;
        } else if (command == "cancel" && words.size() == 3) {
            auto id = static_cast<std::uint32_t>(number(words[2], u32_max));
            if (words[1] == "buy") cancel_buy(id);
            else if (words[1] == "sell") cancel_sell(id);
            else throw std::invalid_argument("Use cancel buy or cancel sell");
        } else if (command == "trades" && words.size() == 1) {
            asio::dispatch(market_io, [] {
                open_market();
                print_line(market_active ? "Trades on" : "Market is closing; retry trades");
            });
            return;
        } else if (command == "trades" && words.size() == 2 && words[1] == "off") {
            asio::dispatch(market_io, [] { close_market(); print_line("Trades off"); });
            return;
        } else {
            throw std::invalid_argument("Unknown command or arguments; use help");
        }
        if (!active) throw std::runtime_error("TCP connection closed while queuing the request");
        print_line("Queued " + command);
    } catch (const std::exception& error) {
        print_line(std::string("Error: ") + error.what());
    }
}

// Decoding belongs to this application; the transport passes the original frame.
void print_reply(const std::string& name, Message& msg) {
    std::ostringstream output;
    output << "Reply " << name;
    if ((msg[0] >= 1 && msg[0] <= 8) || (msg[0] >= 11 && msg[0] <= 14)) {
        std::uint64_t value;
        std::memcpy(&value, msg.data() + 8, 8);
        output << (msg[0] <= 8 ? " user_id=" : " amount=") << value;
    } else if (msg[0] >= 15) {
        std::uint32_t request_id, price, quantity;
        std::memcpy(&request_id, msg.data() + 4, 4);
        output << " request=" << request_id;
        if (msg[0] <= 33 || msg[0] == 36) {
            std::memcpy(&price, msg.data() + 8, 4);
            std::memcpy(&quantity, msg.data() + 12, 4);
            output << " price=" << price << " quantity=" << quantity;
        }
    }
    print_line(output.str());
}

void handle_invalid_command_msg(Message& msg) { print_reply("invalid_command", msg); }
void handle_open_account_success_msg(Message& msg) { print_reply("open_account_success", msg); }
void handle_open_account_failure_msg(Message& msg) { print_reply("open_account_failure", msg); }
void handle_open_account_server_error_msg(Message& msg) { print_reply("open_account_server_error", msg); }
void handle_login_success_msg(Message& msg) { print_reply("login_success", msg); }
void handle_login_user_already_logged_in_failure_msg(Message& msg) { print_reply("login_user_already_logged_in_failure", msg); }
void handle_login_user_not_found_failure_msg(Message& msg) { print_reply("login_user_not_found_failure", msg); }
void handle_login_incorrect_password_failure_msg(Message& msg) { print_reply("login_incorrect_password_failure", msg); }
void handle_login_user_already_logged_in_elsewhere_failure_msg(Message& msg) { print_reply("login_user_already_logged_in_elsewhere_failure", msg); }
void handle_logout_success_msg(Message& msg) { print_reply("logout_success", msg); }
void handle_logout_failure_msg(Message& msg) { print_reply("logout_failure", msg); }
void handle_deposit_cash_success_msg(Message& msg) { print_reply("deposit_cash_success", msg); }
void handle_deposit_cash_failure_msg(Message& msg) { print_reply("deposit_cash_failure", msg); }
void handle_deposit_shares_success_msg(Message& msg) { print_reply("deposit_shares_success", msg); }
void handle_deposit_shares_failure_msg(Message& msg) { print_reply("deposit_shares_failure", msg); }
void handle_buy_not_logged_in_msg(Message& msg) { print_reply("buy_not_logged_in", msg); }
void handle_buy_invalid_price_msg(Message& msg) { print_reply("buy_invalid_price", msg); }
void handle_buy_invalid_quantity_msg(Message& msg) { print_reply("buy_invalid_quantity", msg); }
void handle_buy_insufficient_funds_msg(Message& msg) { print_reply("buy_insufficient_funds", msg); }
void handle_buy_invalid_request_id_msg(Message& msg) { print_reply("buy_invalid_request_id", msg); }
void handle_buy_rejected_msg(Message& msg) { print_reply("buy_rejected", msg); }
void handle_buy_filled_msg(Message& msg) { print_reply("buy_filled", msg); }
void handle_buy_server_error_msg(Message& msg) { print_reply("buy_server_error", msg); }
void handle_buy_stored_msg(Message& msg) { print_reply("buy_stored", msg); }
void handle_sell_not_logged_in_msg(Message& msg) { print_reply("sell_not_logged_in", msg); }
void handle_sell_invalid_price_msg(Message& msg) { print_reply("sell_invalid_price", msg); }
void handle_sell_invalid_quantity_msg(Message& msg) { print_reply("sell_invalid_quantity", msg); }
void handle_sell_insufficient_shares_msg(Message& msg) { print_reply("sell_insufficient_shares", msg); }
void handle_sell_invalid_request_id_msg(Message& msg) { print_reply("sell_invalid_request_id", msg); }
void handle_sell_rejected_msg(Message& msg) { print_reply("sell_rejected", msg); }
void handle_sell_filled_msg(Message& msg) { print_reply("sell_filled", msg); }
void handle_sell_server_error_msg(Message& msg) { print_reply("sell_server_error", msg); }
void handle_sell_stored_msg(Message& msg) { print_reply("sell_stored", msg); }
void handle_cancel_buy_success_msg(Message& msg) { print_reply("cancel_buy_success", msg); }
void handle_cancel_buy_not_logged_in_failure_msg(Message& msg) { print_reply("cancel_buy_not_logged_in_failure", msg); }
void handle_cancel_buy_invalid_request_id_failure_msg(Message& msg) { print_reply("cancel_buy_invalid_request_id_failure", msg); }
void handle_cancel_sell_success_msg(Message& msg) { print_reply("cancel_sell_success", msg); }
void handle_cancel_sell_not_logged_in_failure_msg(Message& msg) { print_reply("cancel_sell_not_logged_in_failure", msg); }
void handle_cancel_sell_invalid_request_id_failure_msg(Message& msg) { print_reply("cancel_sell_invalid_request_id_failure", msg); }

void handle_market_msg(Message& msg) {
    std::uint32_t sequence, price, quantity;
    std::memcpy(&sequence, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    std::ostringstream output;
    output << "Trade " << sequence << " price=" << price << " quantity=" << quantity;
    print_line(output.str());
}

int main(int argc, char* argv[]) {
    if (argc > 3) {
        std::cerr << "Usage: terminal [host [port]]\n";
        return 1;
    }
    try {
        auto port = argc == 3 ? number(argv[2], 65535) : 9000;
        if (port == 0) throw std::invalid_argument("Port must be positive");
        server_endpoint = tcp::endpoint(asio::ip::make_address(argc >= 2 ? argv[1] : IP_ADDRESS),
                                        static_cast<std::uint16_t>(port));
        auto work = asio::make_work_guard(io);
        auto market_work = asio::make_work_guard(market_io);
        open_session();
        asio::post(io, [] {
            print_line(active ? "Connected. Type help for commands; use trades to join the public feed."
                              : "Connection failed. Use quit to exit.");
        });
        std::thread network_thread([] { io.run(); });
        std::thread market_thread([] {
            for (;;) {
                try {
                    market_io.run();
                    break;
                } catch (const std::exception& error) {
                    print_line(std::string("Market error: ") + error.what());
                    close_market();
                }
            }
        });
        // The terminal owns stdin. Only posted work and callbacks access the global client state.
        std::string line;
        while (true) {
            {
                std::lock_guard<std::mutex> lock(output_mutex);
                std::cout << "> " << std::flush;
            }
            if (!std::getline(std::cin, line)) break;
            std::istringstream input(line);
            std::vector<std::string> words;
            for (std::string word; input >> word;) words.push_back(word);
            if (words.empty()) continue;
            if (words.size() == 1 && (words[0] == "quit" || words[0] == "disconnect")) break;
            if (words.size() == 1 && words[0] == "help") { help(); continue; }
            asio::post(io, [words] { execute(words); });
        }
        // Earlier TCP commands may still schedule market operations. Close the feed after them.
        asio::post(io, [&work, &market_work] {
            close_session();
            asio::post(market_io, [&market_work] { close_market(); market_work.reset(); });
            work.reset();
        });
        network_thread.join();
        market_thread.join();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

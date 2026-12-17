// One independent load generator using the actual header-only client.
#include "../client/client.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;
std::uint64_t user_id;
std::size_t window_size, target, issued, received;
bool authenticated = false;
std::vector<Clock::time_point> submitted;
std::vector<std::int64_t> latencies;
Clock::time_point begin_time, end_time;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::uint32_t field(const Message& msg, std::size_t offset) {
    std::uint32_t value;
    std::memcpy(&value, msg.data() + offset, sizeof(value));
    return value;
}
void fill_window() {
    while (issued < target && issued - received < window_size) {
        const auto index = issued++;
        // Includes helper/dispatch, outgoing queue, server and reply dispatch.
        submitted[index] = Clock::now();
        if (index == 0) begin_time = submitted[index];
        const auto id = static_cast<std::uint32_t>(index / 2 + 1);
        if (index % 2 == 0) buy(id, 100, 1);
        else cancel_buy(id);
    }
}
void receive(std::uint8_t code, Message& msg) {
    const auto now = Clock::now();
    if (!authenticated) {
        if (code == 1) login(user_id, 0);
        else if (code == 4) deposit_cash(1000000000);
        else if (code == 11) authenticated = true;
        else throw std::runtime_error("Unexpected authentication reply: " + std::to_string(code));
        return;
    }
    require(received < issued, "Unexpected extra reply");
    require(code == (received % 2 == 0 ? 23 : 33), "Unexpected placement/cancel reply");
    require(field(msg, 4) == received / 2 + 1 && field(msg, 8) == 100 && field(msg, 12) == 1,
            "Reply fields or FIFO order incorrect");
    latencies[received] = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - submitted[received]).count();
    ++received;
    if (received == target) end_time = now;
    fill_window();
}

// Every reply routes through the real client's dispatch table.
#define REPLY(name, code) void name(Message& msg) { receive(code, msg); }
REPLY(handle_invalid_command_msg, 0)
REPLY(handle_open_account_success_msg, 1)
REPLY(handle_open_account_failure_msg, 2)
REPLY(handle_open_account_server_error_msg, 3)
REPLY(handle_login_success_msg, 4)
REPLY(handle_login_user_already_logged_in_failure_msg, 5)
REPLY(handle_login_user_not_found_failure_msg, 6)
REPLY(handle_login_incorrect_password_failure_msg, 7)
REPLY(handle_login_user_already_logged_in_elsewhere_failure_msg, 8)
REPLY(handle_logout_success_msg, 9)
REPLY(handle_logout_failure_msg, 10)
REPLY(handle_deposit_cash_success_msg, 11)
REPLY(handle_deposit_cash_failure_msg, 12)
REPLY(handle_deposit_shares_success_msg, 13)
REPLY(handle_deposit_shares_failure_msg, 14)
REPLY(handle_buy_not_logged_in_msg, 15)
REPLY(handle_buy_invalid_price_msg, 16)
REPLY(handle_buy_invalid_quantity_msg, 17)
REPLY(handle_buy_insufficient_funds_msg, 18)
REPLY(handle_buy_invalid_request_id_msg, 19)
REPLY(handle_buy_rejected_msg, 20)
REPLY(handle_buy_filled_msg, 21)
REPLY(handle_buy_server_error_msg, 22)
REPLY(handle_buy_stored_msg, 23)
REPLY(handle_sell_not_logged_in_msg, 24)
REPLY(handle_sell_invalid_price_msg, 25)
REPLY(handle_sell_invalid_quantity_msg, 26)
REPLY(handle_sell_insufficient_shares_msg, 27)
REPLY(handle_sell_invalid_request_id_msg, 28)
REPLY(handle_sell_rejected_msg, 29)
REPLY(handle_sell_filled_msg, 30)
REPLY(handle_sell_server_error_msg, 31)
REPLY(handle_sell_stored_msg, 32)
REPLY(handle_cancel_buy_success_msg, 33)
REPLY(handle_cancel_buy_not_logged_in_failure_msg, 34)
REPLY(handle_cancel_buy_invalid_request_id_failure_msg, 35)
REPLY(handle_cancel_sell_success_msg, 36)
REPLY(handle_cancel_sell_not_logged_in_failure_msg, 37)
REPLY(handle_cancel_sell_invalid_request_id_failure_msg, 38)
#undef REPLY
void handle_market_msg(Message&) { throw std::runtime_error("Unexpected market callback"); }

void pump_until(const auto& complete) {
    asio::steady_timer timeout(io, std::chrono::seconds(30));
    timeout.async_wait([](boost::system::error_code ec) {
        if (!ec) throw std::runtime_error("Client phase timed out");
    });
    while (!complete()) {
        io.restart();
        io.run_one();
        require(active, "Client disconnected during load");
    }
    timeout.cancel();
    io.restart();
    io.poll();
}
void phase(std::size_t messages) {
    target = messages;
    issued = received = 0;
    submitted.resize(target);
    latencies.resize(target);
    asio::post(io, fill_window);
    pump_until([] { return received == target && write_buffers.empty(); });
}
int main(int argc, char* argv[]) {
    try {
        require(argc == 6, "Usage: load_latency USER WINDOW SAMPLES WARMUP OUTPUT");
        user_id = std::stoull(argv[1]);
        window_size = std::stoull(argv[2]);
        const auto samples = std::stoull(argv[3]);
        const auto warmup = std::stoull(argv[4]);
        require(window_size > 0 && window_size <= MAX_WRITE_BUFFERS && samples > 0 &&
                samples % 2 == 0 && warmup % 2 == 0 && samples <= 10000000,
                "Window must be 1..1000; samples positive/even; warmup even");
        open_session();
        open_account(user_id, 0);
        pump_until([] { return authenticated; });
        phase(warmup);
        std::cout << "READY" << std::endl;
        std::string signal;
        require(bool(std::getline(std::cin, signal)) && signal == "GO", "Missing start signal");
        phase(samples);
        auto ns = [](auto point) {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(point.time_since_epoch()).count();
        };
        std::cout << "DONE " << ns(begin_time) << ' ' << ns(end_time) << std::endl;
        // Defer disk I/O until every client has finished its timed phase.
        require(bool(std::getline(std::cin, signal)) && signal == "SAVE", "Missing save signal");
        std::ofstream output(argv[5]);
        require(output.good(), "Cannot create sample file");
        output << "request,latency_ns\n";
        for (std::size_t i = 0; i < latencies.size(); ++i)
            output << i << ',' << latencies[i] << '\n';
        output.close();
        require(output.good(), "Cannot write sample file");
        close_session();
        io.restart();
        io.run();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

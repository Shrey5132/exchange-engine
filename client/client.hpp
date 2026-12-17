#pragma once

#include <array>
#include <bit>
#include <boost/asio.hpp>
#include <boost/circular_buffer.hpp>
#include <cstdint>
#include <cstring>

using Message = std::array<std::uint8_t, 16>;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using udp = asio::ip::udp;

inline constexpr const char* IP_ADDRESS = "127.0.0.1";
inline constexpr std::uint32_t PORT = 9000;
inline constexpr const char* ANNOUNCE_IP_ADDRESS = "239.255.0.1";
inline constexpr std::uint32_t ANNOUNCE_PORT = 9001;
inline constexpr const char* ANNOUNCE_INTERFACE = "127.0.0.1";

inline constexpr std::uint32_t MAX_READ_BUFFERS = 64;
inline constexpr std::uint32_t MAX_WRITE_BUFFERS = 1000;

inline constexpr std::uint8_t OPEN_ACCOUNT_CODE = 0;
inline constexpr std::uint8_t LOGIN_CODE = 1;
inline constexpr std::uint8_t LOGOUT_CODE = 2;
inline constexpr std::uint8_t DEPOSIT_CASH_CODE = 3;
inline constexpr std::uint8_t DEPOSIT_SHARES_CODE = 4;
inline constexpr std::uint8_t BUY_CODE = 5;
inline constexpr std::uint8_t SELL_CODE = 6;
inline constexpr std::uint8_t CANCEL_BUY_CODE = 7;
inline constexpr std::uint8_t CANCEL_SELL_CODE = 8;

inline asio::io_context io;
inline tcp::socket sock(io);
inline std::array<Message, MAX_READ_BUFFERS> read_buffers;
inline std::uint32_t read_used = 0;
inline boost::circular_buffer<Message> write_buffers(MAX_WRITE_BUFFERS);
inline bool active = false;
inline std::uint32_t pending = 0;

inline asio::io_context market_io;
inline udp::socket market_sock(market_io);
inline Message market_read_buffer;
inline bool market_active = false;
inline bool market_pending = false;

inline void open_session();
inline void close_session();
inline void read_msg_loop();
inline void write_msg(const Message& msg);
inline void write_msg_loop();
inline void open_account(std::uint64_t user_id, std::uint64_t password);
inline void login(std::uint64_t user_id, std::uint64_t password);
inline void logout();
inline void deposit_cash(std::uint64_t amount);
inline void deposit_shares(std::uint64_t amount);
inline void buy(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
inline void sell(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
inline void cancel_buy(std::uint32_t request_id);
inline void cancel_sell(std::uint32_t request_id);
inline void open_market();
inline void close_market();
inline void read_market_msg_loop();

inline void handle_msg(Message& msg);

// Define these raw-message handlers in the application. Decode only fields you need.
void handle_invalid_command_msg(Message& msg);
void handle_open_account_success_msg(Message& msg);
void handle_open_account_failure_msg(Message& msg);
void handle_open_account_server_error_msg(Message& msg);
void handle_login_success_msg(Message& msg);
void handle_login_user_already_logged_in_failure_msg(Message& msg);
void handle_login_user_not_found_failure_msg(Message& msg);
void handle_login_incorrect_password_failure_msg(Message& msg);
void handle_login_user_already_logged_in_elsewhere_failure_msg(Message& msg);
void handle_logout_success_msg(Message& msg);
void handle_logout_failure_msg(Message& msg);
void handle_deposit_cash_success_msg(Message& msg);
void handle_deposit_cash_failure_msg(Message& msg);
void handle_deposit_shares_success_msg(Message& msg);
void handle_deposit_shares_failure_msg(Message& msg);
void handle_buy_not_logged_in_msg(Message& msg);
void handle_buy_invalid_price_msg(Message& msg);
void handle_buy_invalid_quantity_msg(Message& msg);
void handle_buy_insufficient_funds_msg(Message& msg);
void handle_buy_invalid_request_id_msg(Message& msg);
void handle_buy_rejected_msg(Message& msg);
void handle_buy_filled_msg(Message& msg);
void handle_buy_server_error_msg(Message& msg);
void handle_buy_stored_msg(Message& msg);
void handle_sell_not_logged_in_msg(Message& msg);
void handle_sell_invalid_price_msg(Message& msg);
void handle_sell_invalid_quantity_msg(Message& msg);
void handle_sell_insufficient_shares_msg(Message& msg);
void handle_sell_invalid_request_id_msg(Message& msg);
void handle_sell_rejected_msg(Message& msg);
void handle_sell_filled_msg(Message& msg);
void handle_sell_server_error_msg(Message& msg);
void handle_sell_stored_msg(Message& msg);
void handle_cancel_buy_success_msg(Message& msg);
void handle_cancel_buy_not_logged_in_failure_msg(Message& msg);
void handle_cancel_buy_invalid_request_id_failure_msg(Message& msg);
void handle_cancel_sell_success_msg(Message& msg);
void handle_cancel_sell_not_logged_in_failure_msg(Message& msg);
void handle_cancel_sell_invalid_request_id_failure_msg(Message& msg);
void handle_market_msg(Message& msg);

inline constexpr std::array handlers = {
    handle_invalid_command_msg,
    handle_open_account_success_msg,
    handle_open_account_failure_msg,
    handle_open_account_server_error_msg,
    handle_login_success_msg,
    handle_login_user_already_logged_in_failure_msg,
    handle_login_user_not_found_failure_msg,
    handle_login_incorrect_password_failure_msg,
    handle_login_user_already_logged_in_elsewhere_failure_msg,
    handle_logout_success_msg,
    handle_logout_failure_msg,
    handle_deposit_cash_success_msg,
    handle_deposit_cash_failure_msg,
    handle_deposit_shares_success_msg,
    handle_deposit_shares_failure_msg,
    handle_buy_not_logged_in_msg,
    handle_buy_invalid_price_msg,
    handle_buy_invalid_quantity_msg,
    handle_buy_insufficient_funds_msg,
    handle_buy_invalid_request_id_msg,
    handle_buy_rejected_msg,
    handle_buy_filled_msg,
    handle_buy_server_error_msg,
    handle_buy_stored_msg,
    handle_sell_not_logged_in_msg,
    handle_sell_invalid_price_msg,
    handle_sell_invalid_quantity_msg,
    handle_sell_insufficient_shares_msg,
    handle_sell_invalid_request_id_msg,
    handle_sell_rejected_msg,
    handle_sell_filled_msg,
    handle_sell_server_error_msg,
    handle_sell_stored_msg,
    handle_cancel_buy_success_msg,
    handle_cancel_buy_not_logged_in_failure_msg,
    handle_cancel_buy_invalid_request_id_failure_msg,
    handle_cancel_sell_success_msg,
    handle_cancel_sell_not_logged_in_failure_msg,
    handle_cancel_sell_invalid_request_id_failure_msg
};

inline tcp::endpoint server_endpoint(asio::ip::make_address(IP_ADDRESS), PORT);
inline void open_session() {
    asio::dispatch(io, [] {
        if (active || pending != 0)
            return;
        boost::system::error_code ec;
        sock.connect(server_endpoint, ec);
        if (ec) {
            close_session();
            return;
        }
        active = true;
        read_used = 0;
        read_msg_loop();
    });
}

inline void close_session() {
    asio::dispatch(io, [] {
        active = false;
        boost::system::error_code ignored;
        sock.shutdown(tcp::socket::shutdown_both, ignored);
        sock.close(ignored);
        if (pending == 0)
            write_buffers.clear();
    });
}

inline void read_msg_loop() {
    ++pending;
    auto* data = reinterpret_cast<std::uint8_t*>(read_buffers.data());
    sock.async_read_some(asio::buffer(data + read_used, sizeof(read_buffers) - read_used),
        [](boost::system::error_code ec, std::uint32_t bytes) {
            --pending;
            if (!active) {
                if (pending == 0)
                    write_buffers.clear();
                return;
            }
            if (ec) {
                close_session();
                return;
            }
            std::uint32_t total = read_used + bytes;
            std::uint32_t count = total / sizeof(Message);
            for (std::uint32_t i = 0; i < count; ++i) {
                handle_msg(read_buffers[i]);
                if (!active)
                    return;
            }
            read_used = total % sizeof(Message);
            auto* data = reinterpret_cast<std::uint8_t*>(read_buffers.data());
            std::memmove(data, data + count * sizeof(Message), read_used);
            read_msg_loop();
        });
}

inline void write_msg(const Message& msg) {
    asio::dispatch(io, [msg] {
        if (!active)
            return;
        if (write_buffers.full()) {
            close_session();
            return;
        }
        write_buffers.push_back(msg);
        if (write_buffers.size() == 1)
            write_msg_loop();
    });
}

inline void write_msg_loop() {
    ++pending;
    std::uint32_t count = write_buffers.size();
    auto first = write_buffers.array_one();
    auto second = write_buffers.array_two();
    std::array<asio::const_buffer, 2> buffers{
        asio::buffer(first.first, first.second * sizeof(Message)),
        asio::buffer(second.first, second.second * sizeof(Message))
    };
    asio::async_write(sock, buffers,
        [count](boost::system::error_code ec, std::uint32_t) {
            --pending;
            if (!active) {
                if (pending == 0)
                    write_buffers.clear();
                return;
            }
            if (ec) {
                close_session();
                return;
            }
            for (std::uint32_t i = 0; i < count; ++i)
                write_buffers.pop_front();
            if (!write_buffers.empty())
                write_msg_loop();
        });
}

inline void open_account(std::uint64_t user_id, std::uint64_t password) {
    asio::dispatch(io, [user_id, password] {
        Message msg{};
        msg[0] = OPEN_ACCOUNT_CODE;
        // copy the low seven bytes in native order (skip the high byte on big-endian hosts)
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&password);
        std::memcpy(msg.data() + 1, bytes + (std::endian::native == std::endian::big), 7);
        std::memcpy(msg.data() + 8, &user_id, 8);
        write_msg(msg);
    });
}

inline void login(std::uint64_t user_id, std::uint64_t password) {
    asio::dispatch(io, [user_id, password] {
        Message msg{};
        msg[0] = LOGIN_CODE;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&password);
        std::memcpy(msg.data() + 1, bytes + (std::endian::native == std::endian::big), 7);
        std::memcpy(msg.data() + 8, &user_id, 8);
        write_msg(msg);
    });
}

inline void logout() {
    asio::dispatch(io, [] {
        Message msg{};
        msg[0] = LOGOUT_CODE;
        write_msg(msg);
    });
}

inline void deposit_cash(std::uint64_t amount) {
    asio::dispatch(io, [amount] {
        Message msg{};
        msg[0] = DEPOSIT_CASH_CODE;
        std::memcpy(msg.data() + 8, &amount, 8);
        write_msg(msg);
    });
}

inline void deposit_shares(std::uint64_t amount) {
    asio::dispatch(io, [amount] {
        Message msg{};
        msg[0] = DEPOSIT_SHARES_CODE;
        std::memcpy(msg.data() + 8, &amount, 8);
        write_msg(msg);
    });
}

inline void buy(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity) {
    asio::dispatch(io, [request_id, price, quantity] {
        Message msg{};
        msg[0] = BUY_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        std::memcpy(msg.data() + 8, &price, 4);
        std::memcpy(msg.data() + 12, &quantity, 4);
        write_msg(msg);
    });
}

inline void sell(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity) {
    asio::dispatch(io, [request_id, price, quantity] {
        Message msg{};
        msg[0] = SELL_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        std::memcpy(msg.data() + 8, &price, 4);
        std::memcpy(msg.data() + 12, &quantity, 4);
        write_msg(msg);
    });
}

inline void cancel_buy(std::uint32_t request_id) {
    asio::dispatch(io, [request_id] {
        Message msg{};
        msg[0] = CANCEL_BUY_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        write_msg(msg);
    });
}

inline void cancel_sell(std::uint32_t request_id) {
    asio::dispatch(io, [request_id] {
        Message msg{};
        msg[0] = CANCEL_SELL_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        write_msg(msg);
    });
}

inline const auto v4 = udp::v4();
inline const auto reuse_address_true = udp::socket::reuse_address(true);
inline const auto market_endpoint = udp::endpoint(v4, ANNOUNCE_PORT);
inline const auto group = asio::ip::multicast::join_group(
    asio::ip::make_address_v4(ANNOUNCE_IP_ADDRESS),
    asio::ip::make_address_v4(ANNOUNCE_INTERFACE));
inline void open_market() {
    asio::dispatch(market_io, [] {
        if (market_active || market_pending)
            return;
        market_sock.open(v4);
        market_sock.set_option(reuse_address_true);
        market_sock.bind(market_endpoint);
        market_sock.set_option(group);
        market_active = true;
        read_market_msg_loop();
    });
}

inline void close_market() {
    asio::dispatch(market_io, [] {
        market_active = false;
        boost::system::error_code ignored;
        market_sock.close(ignored);
    });
}

inline void read_market_msg_loop() {
    market_pending = true;
    market_sock.async_receive(asio::buffer(market_read_buffer),
        [](boost::system::error_code ec, std::uint32_t) {
            market_pending = false;
            if (!market_active)
                return;
            if (ec) {
                close_market();
                return;
            }
            handle_market_msg(market_read_buffer);
            if (market_active)
                read_market_msg_loop();
        });
}

inline void handle_msg(Message& msg) {
    handlers[msg[0]](msg);
}

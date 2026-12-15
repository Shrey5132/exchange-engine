#pragma once

#include <array>
#include <boost/asio.hpp>
#include <boost/circular_buffer.hpp>
#include <cstdint>
#include <cstring>

using Message = std::array<std::uint8_t, 16>;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using udp = asio::ip::udp;

inline const char* IP_ADDRESS = "127.0.0.1";
inline std::uint32_t PORT = 9000;
inline constexpr const char* ANNOUNCE_IP_ADDRESS = "239.255.0.1";
inline constexpr std::uint32_t ANNOUNCE_PORT = 9001;
inline constexpr const char* ANNOUNCE_INTERFACE = "127.0.0.1";

inline constexpr std::uint32_t MAX_WRITE_BUFFERS = 1000;

inline constexpr std::uint8_t OPEN_ACCOUNT_CODE = 0x00;
inline constexpr std::uint8_t LOGIN_CODE = 0x01;
inline constexpr std::uint8_t LOGOUT_CODE = 0x02;
inline constexpr std::uint8_t DEPOSIT_CASH_CODE = 0x03;
inline constexpr std::uint8_t DEPOSIT_SHARES_CODE = 0x04;
inline constexpr std::uint8_t BUY_CODE = 0x05;
inline constexpr std::uint8_t SELL_CODE = 0x06;
inline constexpr std::uint8_t CANCEL_BUY_CODE = 0x07;
inline constexpr std::uint8_t CANCEL_SELL_CODE = 0x08;

inline asio::io_context io;
inline tcp::socket sock(io);
inline Message read_buffer;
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
inline void handle_success_msg(Message& msg);
inline void handle_failure_msg(Message& msg);
inline void handle_server_error_msg(Message& msg);
inline void handle_reject_buy_msg(Message& msg);
inline void handle_reject_sell_msg(Message& msg);
inline void handle_fill_buy_msg(Message& msg);
inline void handle_fill_sell_msg(Message& msg);
inline void handle_buy_order_in_book_msg(Message& msg);
inline void handle_sell_order_in_book_msg(Message& msg);
inline void handle_cancel_buy_failure_msg(Message& msg);
inline void handle_cancel_buy_success_msg(Message& msg);
inline void handle_cancel_sell_failure_msg(Message& msg);
inline void handle_cancel_sell_success_msg(Message& msg);
inline void handle_market_msg(Message& msg);

// define these event handlers in your application
void handle_success();
void handle_failure();
void handle_server_error();
void handle_reject_buy(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_reject_sell(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_fill_buy(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_fill_sell(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_buy_order_in_book(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_sell_order_in_book(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_cancel_buy_failure(std::uint32_t request_id);
void handle_cancel_buy_success(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_cancel_sell_failure(std::uint32_t request_id);
void handle_cancel_sell_success(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity);
void handle_trade(std::uint32_t sequence, std::uint32_t price, std::uint32_t quantity);

inline constexpr std::array handlers = {
    handle_success_msg, handle_failure_msg, handle_server_error_msg,
    handle_reject_buy_msg, handle_reject_sell_msg,
    handle_fill_buy_msg, handle_fill_sell_msg,
    handle_buy_order_in_book_msg, handle_sell_order_in_book_msg,
    handle_cancel_buy_failure_msg, handle_cancel_buy_success_msg,
    handle_cancel_sell_failure_msg, handle_cancel_sell_success_msg
};

inline void open_session() {
    asio::dispatch(io, [] {
        if (active)
            return;
        if (pending != 0)
            return;
        boost::system::error_code ec;
        sock.connect(tcp::endpoint(asio::ip::make_address(IP_ADDRESS), PORT), ec);
        if (ec) {
            close_session();
            return;
        }
        active = true;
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
    asio::async_read(sock, asio::buffer(read_buffer),
        [](boost::system::error_code ec, std::size_t) {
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
            handle_msg(read_buffer);
            if (active)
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
    asio::async_write(sock, asio::buffer(write_buffers.front()),
        [](boost::system::error_code ec, std::size_t) {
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
            write_buffers.pop_front();
            if (!write_buffers.empty())
                write_msg_loop();
        });
}

inline void open_account(std::uint64_t user_id, std::uint64_t password) {
    asio::dispatch(io, [user_id, password] {
        Message msg;
        msg[0] = OPEN_ACCOUNT_CODE;
        std::memcpy(msg.data() + 1, &password, 7);
        std::memcpy(msg.data() + 8, &user_id, 8);
        write_msg(msg);
    });
}

inline void login(std::uint64_t user_id, std::uint64_t password) {
    asio::dispatch(io, [user_id, password] {
        Message msg;
        msg[0] = LOGIN_CODE;
        std::memcpy(msg.data() + 1, &password, 7);
        std::memcpy(msg.data() + 8, &user_id, 8);
        write_msg(msg);
    });
}

inline void logout() {
    asio::dispatch(io, [] {
        Message msg;
        msg[0] = LOGOUT_CODE;
        write_msg(msg);
    });
}

inline void deposit_cash(std::uint64_t amount) {
    asio::dispatch(io, [amount] {
        Message msg;
        msg[0] = DEPOSIT_CASH_CODE;
        std::memcpy(msg.data() + 8, &amount, 8);
        write_msg(msg);
    });
}

inline void deposit_shares(std::uint64_t amount) {
    asio::dispatch(io, [amount] {
        Message msg;
        msg[0] = DEPOSIT_SHARES_CODE;
        std::memcpy(msg.data() + 8, &amount, 8);
        write_msg(msg);
    });
}

inline void buy(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity) {
    asio::dispatch(io, [request_id, price, quantity] {
        Message msg;
        msg[0] = BUY_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        std::memcpy(msg.data() + 8, &price, 4);
        std::memcpy(msg.data() + 12, &quantity, 4);
        write_msg(msg);
    });
}

inline void sell(std::uint32_t request_id, std::uint32_t price, std::uint32_t quantity) {
    asio::dispatch(io, [request_id, price, quantity] {
        Message msg;
        msg[0] = SELL_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        std::memcpy(msg.data() + 8, &price, 4);
        std::memcpy(msg.data() + 12, &quantity, 4);
        write_msg(msg);
    });
}

inline void cancel_buy(std::uint32_t request_id) {
    asio::dispatch(io, [request_id] {
        Message msg;
        msg[0] = CANCEL_BUY_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        write_msg(msg);
    });
}

inline void cancel_sell(std::uint32_t request_id) {
    asio::dispatch(io, [request_id] {
        Message msg;
        msg[0] = CANCEL_SELL_CODE;
        std::memcpy(msg.data() + 4, &request_id, 4);
        write_msg(msg);
    });
}

inline void open_market() {
    asio::dispatch(market_io, [] {
        if (market_active)
            return;
        if (market_pending)
            return;
        market_sock.open(udp::v4());
        market_sock.set_option(udp::socket::reuse_address(true));
        market_sock.bind(udp::endpoint(udp::v4(), ANNOUNCE_PORT));
        market_sock.set_option(asio::ip::multicast::join_group(
            asio::ip::make_address_v4(ANNOUNCE_IP_ADDRESS),
            asio::ip::make_address_v4(ANNOUNCE_INTERFACE)));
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
        [](boost::system::error_code ec, std::size_t) {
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

inline void handle_success_msg(Message&) {
    handle_success();
}

inline void handle_failure_msg(Message&) {
    handle_failure();
}

inline void handle_server_error_msg(Message&) {
    handle_server_error();
}

inline void handle_reject_buy_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_reject_buy(request_id, price, quantity);
}

inline void handle_reject_sell_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_reject_sell(request_id, price, quantity);
}

inline void handle_fill_buy_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_fill_buy(request_id, price, quantity);
}

inline void handle_fill_sell_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_fill_sell(request_id, price, quantity);
}

inline void handle_buy_order_in_book_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_buy_order_in_book(request_id, price, quantity);
}

inline void handle_sell_order_in_book_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_sell_order_in_book(request_id, price, quantity);
}

inline void handle_cancel_buy_failure_msg(Message& msg) {
    std::uint32_t request_id;
    std::memcpy(&request_id, msg.data() + 4, 4);
    handle_cancel_buy_failure(request_id);
}

inline void handle_cancel_buy_success_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_cancel_buy_success(request_id, price, quantity);
}

inline void handle_cancel_sell_failure_msg(Message& msg) {
    std::uint32_t request_id;
    std::memcpy(&request_id, msg.data() + 4, 4);
    handle_cancel_sell_failure(request_id);
}

inline void handle_cancel_sell_success_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_cancel_sell_success(request_id, price, quantity);
}

inline void handle_market_msg(Message& msg) {
    std::uint32_t trade_seq, price, quantity;
    std::memcpy(&trade_seq, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    handle_trade(trade_seq, price, quantity);
}

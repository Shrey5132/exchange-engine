// The reply handlers are placeholders. Test transport and wire bytes directly
// against a local peer, without depending on the unfinished server refactor.
#include "../client/client.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void drain_callbacks() {
    close_session();
    close_market();
    io.restart();
    io.run();
    market_io.restart();
    market_io.run();
}

struct Peer {
    asio::io_context context;
    tcp::acceptor listener{context};
    tcp::socket connection{context};

    Peer() {
        drain_callbacks();
        io.restart();
        write_buffers.set_capacity(MAX_WRITE_BUFFERS);
        read_buffer.fill(0);
        listener.open(tcp::v4());
        listener.set_option(tcp::acceptor::reuse_address(true));
        listener.bind(tcp::endpoint(asio::ip::make_address(IP_ADDRESS), PORT));
        listener.listen();
        open_session();
        io.poll();
        check(active, "Client should connect to the test peer");
        listener.accept(connection);
        connection.non_blocking(true);
    }

    ~Peer() { drain_callbacks(); }
};

Message receive_message(tcp::socket& connection) {
    Message message{};
    std::size_t received = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (received < message.size() && std::chrono::steady_clock::now() < deadline) {
        io.restart();
        io.poll();
        boost::system::error_code ec;
        received += connection.read_some(asio::buffer(message.data() + received,
                                                       message.size() - received), ec);
        if (ec && ec != asio::error::would_block && ec != asio::error::try_again)
            throw boost::system::system_error(ec);
        if (received < message.size()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(received == message.size(), "Timed out receiving the client's frame");
    return message;
}

Message order_message(std::uint8_t type, std::uint32_t id = 0,
                      std::uint32_t price = 0, std::uint32_t quantity = 0) {
    Message expected{};
    expected[0] = type;
    std::memcpy(expected.data() + 4, &id, 4);
    std::memcpy(expected.data() + 8, &price, 4);
    std::memcpy(expected.data() + 12, &quantity, 4);
    return expected;
}

// The application supplies the event handlers declared by the header.
std::uint32_t replies_received = 0;
std::array<std::uint32_t, 3> last_fill{};
std::array<std::uint32_t, 3> last_trade{};
void handle_success() {}
void handle_failure() {}
void handle_server_error() {}
void handle_reject_buy(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_reject_sell(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_fill_buy(std::uint32_t id, std::uint32_t price, std::uint32_t quantity) {
    last_fill = {id, price, quantity};
    ++replies_received;
}
void handle_fill_sell(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_buy_order_in_book(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_sell_order_in_book(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_cancel_buy_failure(std::uint32_t) {}
void handle_cancel_buy_success(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_cancel_sell_failure(std::uint32_t) {}
void handle_cancel_sell_success(std::uint32_t, std::uint32_t, std::uint32_t) {}
void handle_trade(std::uint32_t sequence, std::uint32_t price, std::uint32_t quantity) {
    last_trade = {sequence, price, quantity};
}

std::uint32_t read_u32(const Message& message, std::size_t offset) {
    std::uint32_t value;
    std::memcpy(&value, message.data() + offset, 4);
    return value;
}

void test_request_helpers_encode_the_server_protocol() {
    std::cout << "Running " << __func__ << std::endl;
    Peer peer;
    const std::uint64_t user = 0x123456789ABCDEF0ULL;
    const std::uint64_t password = 0x11223344556677ULL;
    for (std::uint8_t type : {0, 1}) {
        if (type == 0) open_account(user, password);
        else login(user, password);
        Message expected{};
        expected[0] = type;
        std::memcpy(expected.data() + 1, &password, 7);
        std::memcpy(expected.data() + 8, &user, 8);
        check(receive_message(peer.connection) == expected, "Incorrect credential encoding");
    }
    logout();
    check(receive_message(peer.connection)[0] == LOGOUT_CODE, "Incorrect logout");
    const std::uint64_t amount = 0x1020304050607080ULL;
    for (std::uint8_t type : {3, 4}) {
        if (type == 3) deposit_cash(amount);
        else deposit_shares(amount);
        Message actual = receive_message(peer.connection);
        std::uint64_t received_amount;
        std::memcpy(&received_amount, actual.data() + 8, 8);
        check(actual[0] == type && received_amount == amount, "Incorrect deposit type or 64-bit amount");
    }
    buy(101, 100, 3);
    sell(202, 110, 4);
    cancel_buy(101);
    cancel_sell(202);
    // Padding and unused fields are not part of the request semantics.
    for (Message expected : {order_message(5, 101, 100, 3), order_message(6, 202, 110, 4),
                             order_message(7, 101), order_message(8, 202)}) {
        Message actual = receive_message(peer.connection);
        check(actual[0] == expected[0] && read_u32(actual, 4) == read_u32(expected, 4),
              "Command must preserve its type and caller-supplied ID");
        if (expected[0] == BUY_CODE || expected[0] == SELL_CODE)
            check(read_u32(actual, 8) == read_u32(expected, 8) &&
                  read_u32(actual, 12) == read_u32(expected, 12), "Incorrect price or quantity");
    }
}

void test_dispatch_copies_messages_and_runs_inline_on_the_io_thread() {
    std::cout << "Running " << __func__ << std::endl;
    Peer peer;
    // Outside the context, dispatch queues a copy before returning.
    std::thread producer([] {
        Message message{};
        message.fill(4);
        write_msg(message);
        message.fill(99);
    });
    producer.join();
    check(write_buffers.empty(), "Cross-thread call should wait for the context");
    Message expected{};
    expected.fill(4);
    check(receive_message(peer.connection) == expected, "Dispatch must capture message bytes by value");
    // Inside the context, both writes must enqueue immediately and own their data.
    asio::post(io, [] {
        Message message{};
        message.fill(5);
        write_msg(message);
        check(write_buffers.size() == 1, "Dispatch on the io thread should execute inline");
        message.fill(6);
        write_msg(message);
        check(write_buffers.size() == 2, "Each write must append its own message");
    });
    for (std::uint8_t value : {5, 6}) {
        expected.fill(value);
        check(receive_message(peer.connection) == expected, "Queued messages must retain FIFO order");
    }
}

void test_queue_overflow_closes_and_waits_before_reusing_buffers() {
    std::cout << "Running " << __func__ << std::endl;
    Peer peer;
    write_buffers.set_capacity(2);
    asio::post(io, [] {
        Message first{};
        first.fill(1);
        write_msg(first);
        Message next{};
        next.fill(2);
        write_msg(next);
        write_msg(next);
        check(!active, "A full queue should close the session");
        check(write_buffers.front() == first, "In-flight storage must survive closure");
        open_session();
        check(!active, "Cannot reconnect while old callbacks still borrow buffers");
    });
    io.poll();
    drain_callbacks();
    check(pending == 0 && write_buffers.empty(), "Cancelled callbacks must release storage");
    write_buffers.set_capacity(MAX_WRITE_BUFFERS);
}

void test_read_loop_waits_for_full_replies_and_decodes_fields() {
    std::cout << "Running " << __func__ << std::endl;
    Peer peer;
    const auto previous_count = replies_received;
    peer.connection.non_blocking(false);
    Message reply = order_message(5, 12, 100, 3); // Server reply code 5 is a buy fill.
    asio::write(peer.connection, asio::buffer(reply.data(), 7));
    io.poll();
    check(replies_received == previous_count && pending == 1, "Partial reply must not invoke the handler");
    asio::write(peer.connection, asio::buffer(reply.data() + 7, 9));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (replies_received == previous_count && std::chrono::steady_clock::now() < deadline) {
        io.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(replies_received == previous_count + 1 &&
          last_fill == std::array<std::uint32_t, 3>{12, 100, 3}, "Full reply must route decoded fields");
}

void test_market_subscription_receives_messages_and_can_reopen() {
    std::cout << "Running " << __func__ << std::endl;
    drain_callbacks();
    market_io.restart();
    open_market();
    market_io.poll();
    check(market_active, "Must join the multicast feed on market_io");
    asio::io_context publisher_io;
    udp::socket publisher(publisher_io, udp::v4());
    publisher.set_option(asio::ip::multicast::outbound_interface(
        asio::ip::make_address_v4(ANNOUNCE_INTERFACE)));
    publisher.set_option(asio::ip::multicast::enable_loopback(true));
    udp::endpoint destination(asio::ip::make_address(ANNOUNCE_IP_ADDRESS), ANNOUNCE_PORT);
    for (std::uint32_t sequence : {42, 43}) {
        Message trade = order_message(0, sequence, 101, 5);
        publisher.send_to(asio::buffer(trade), destination);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (last_trade[0] != sequence && std::chrono::steady_clock::now() < deadline) {
            market_io.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(last_trade == std::array<std::uint32_t, 3>{sequence, 101, 5}, "Market handler must receive decoded fields");
    }
    drain_callbacks();
    market_io.restart();
    open_market();
    market_io.poll();
    check(market_active, "Market socket should reopen after its callbacks drain");
    drain_callbacks();
}

int main(int argc, char* argv[]) {
    const std::vector<std::pair<std::string, void(*)()>> tests = {
        {"test_request_helpers_encode_the_server_protocol", test_request_helpers_encode_the_server_protocol},
        {"test_dispatch_copies_messages_and_runs_inline_on_the_io_thread", test_dispatch_copies_messages_and_runs_inline_on_the_io_thread},
        {"test_queue_overflow_closes_and_waits_before_reusing_buffers", test_queue_overflow_closes_and_waits_before_reusing_buffers},
        {"test_read_loop_waits_for_full_replies_and_decodes_fields", test_read_loop_waits_for_full_replies_and_decodes_fields},
        {"test_market_subscription_receives_messages_and_can_reopen", test_market_subscription_receives_messages_and_can_reopen}
    };
    int ran = 0;
    try {
        if (argc > 2) throw std::runtime_error("Usage: test_client_core [test_name]");
        for (const auto& test : tests) {
            if (argc == 2 && test.first != argv[1]) continue;
            ++ran;
            test.second();
        }
        if (ran == 0) throw std::runtime_error("Unknown test name");
        drain_callbacks();
        std::cout << ran << " client-core scenarios passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        drain_callbacks();
        return 1;
    }
}

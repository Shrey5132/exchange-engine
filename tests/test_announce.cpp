#include "test_support.hpp"
#include <chrono>
#include <thread>

using boost::asio::ip::udp;

bool same_trade_fields(const Message& actual, const Message& expected) {
    // The market feed defines only the sequence/price/quantity fields.
    return std::memcmp(actual.data() + 4, expected.data() + 4, 12) == 0;
}

std::size_t receive_announcement(udp::socket& receiver, Message& message) {
    receiver.non_blocking(true);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        boost::system::error_code error;
        std::size_t size = receiver.receive(boost::asio::buffer(message), 0, error);
        if (!error)
            return size;
        if (error != boost::asio::error::would_block && error != boost::asio::error::try_again)
            throw boost::system::system_error(error);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error("Timed out waiting for a UDP announcement");
}

void test_announcement_overflow_drops_new_messages() {
    start_test(__func__);
    // Setup: a capacity of two makes overflow easy to inspect.
    reset_server_state();
    udp::socket receiver(io, udp::endpoint(udp::v4(), 0));
    announce_endpoint = udp::endpoint(
        boost::asio::ip::make_address("127.0.0.1"), receiver.local_endpoint().port());
    announce_buffers.set_capacity(2);

    // Operation: first message starts sending; four more arrive before its
    // callback runs. The first two messages should survive, including the one
    // in flight; all later arrivals should be dropped.
    Message message{};
    for (std::uint8_t value = 1; value <= 5; ++value) {
        message.fill(value);
        announce_msg(message);
    }
    message.fill(99); // The caller can immediately reuse its own bytes.

    // Checks: overflow preserves both the in-flight bytes and waiting entries.
    check(announce_buffers.size() == 2, "Announcement queue must stay bounded");
    check(announce_buffers.front()[0] == 1, "In-flight bytes must not be overwritten");
    finish_outgoing_writes();
    for (std::uint8_t expected : {1, 2}) {
        Message received{};
        std::size_t size = receive_announcement(receiver, received);
        Message expected_message;
        expected_message.fill(expected);
        check(size == Message{}.size() && received == expected_message,
              "Expected the first two messages without corruption or overwriting");
    }
    receiver.non_blocking(true);
    Message extra{};
    boost::system::error_code error;
    receiver.receive(boost::asio::buffer(extra), 0, error);
    check(error == boost::asio::error::would_block || error == boost::asio::error::try_again,
          "Dropped announcements must not be sent");
    check(announce_buffers.empty(), "Sender should become idle");
    announce_buffers.set_capacity(MAX_ANNOUNCE_BUFFERS);
}

void test_announcement_restarts_after_queue_drains() {
    start_test(__func__);
    // Setup.
    reset_server_state();
    udp::socket receiver(io, udp::endpoint(udp::v4(), 0));
    announce_endpoint = udp::endpoint(
        boost::asio::ip::make_address("127.0.0.1"), receiver.local_endpoint().port());

    // Operation / Checks: each publication starts from an idle sender.
    for (std::uint8_t value : {10, 20}) {
        Message message{};
        message.fill(value);
        announce_msg(message);
        finish_outgoing_writes();
        Message received{};
        check(receive_announcement(receiver, received) == Message{}.size(),
              "Expected one complete datagram");
        check(received == message, "Restarted send must contain the new message");
        check(announce_buffers.empty(), "Sender should return to idle");
    }
}

void test_both_matching_directions_publish_one_event_per_fill() {
    start_test(__func__);
    // Setup: seller 0 and buyer 1; capture public events on an ephemeral port.
    reset_server_state();
    udp::socket receiver(io, udp::endpoint(udp::v4(), 0));
    announce_endpoint = udp::endpoint(
        boost::asio::ip::make_address("127.0.0.1"), receiver.local_endpoint().port());
    trade_seq = 0;
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].shares = 10;
    accounts[1].balance = 10000;

    // Operation: an incoming buy matches two asks; an incoming sell then
    // matches a resting bid. Only fills should advance the public sequence.
    place_sell_order(0, 1, 100, 2);
    place_sell_order(0, 2, 101, 3);
    place_buy_order(1, 1, 110, 5);
    place_buy_order(1, 2, 90, 2);
    place_sell_order(0, 3, 80, 2);
    finish_outgoing_writes();

    // Checks: one shared sequence, actual resting prices, and per-match sizes.
    const std::array<Message, 3> expected = {
        make_order_message(0, 0, 100, 2),
        make_order_message(0, 1, 101, 3),
        make_order_message(0, 2, 90, 2)
    };
    for (const Message& message : expected) {
        Message received{};
        check(receive_announcement(receiver, received) == Message{}.size(),
              "Trade event must be one 16-byte datagram");
        check(same_trade_fields(received, message), "Incorrect trade sequence, execution price or quantity");
    }
    check(trade_seq == 3, "Only the three matches should create public events");
    receiver.non_blocking(true);
    Message extra{};
    boost::system::error_code error;
    receiver.receive(boost::asio::buffer(extra), 0, error);
    check(error == boost::asio::error::would_block || error == boost::asio::error::try_again,
          "Each match should be announced exactly once");
}

void test_multicast_delivers_trades_to_two_independent_receivers() {
    start_test(__func__);
    // Setup: join the same group and port on two separate sockets.
    reset_server_state();
    announce_sock.set_option(boost::asio::ip::multicast::outbound_interface(
        boost::asio::ip::make_address_v4(ANNOUNCE_INTERFACE)));
    announce_sock.set_option(boost::asio::ip::multicast::enable_loopback(true));
    announce_sock.set_option(boost::asio::ip::multicast::hops(1));
    auto group = boost::asio::ip::make_address_v4(ANNOUNCE_IP_ADDRESS);
    auto local_interface = boost::asio::ip::make_address_v4(ANNOUNCE_INTERFACE);
    udp::socket first(io, udp::v4());
    first.set_option(udp::socket::reuse_address(true));
    first.bind(udp::endpoint(udp::v4(), 0));
    first.set_option(boost::asio::ip::multicast::join_group(group, local_interface));
    udp::socket second(io, udp::v4());
    second.set_option(udp::socket::reuse_address(true));
    second.bind(udp::endpoint(udp::v4(), first.local_endpoint().port()));
    second.set_option(boost::asio::ip::multicast::join_group(group, local_interface));
    announce_endpoint = udp::endpoint(group, first.local_endpoint().port());
    trade_seq = 0;
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].shares = 5;
    accounts[1].balance = 1000;

    // Operation: one buy fills two resting sells.
    place_sell_order(0, 1, 100, 2);
    place_sell_order(0, 2, 101, 3);
    place_buy_order(1, 1, 110, 5);
    finish_outgoing_writes();

    // Checks: both subscribers receive identical per-match events.
    const std::array<Message, 2> expected = {
        make_order_message(0, 0, 100, 2),
        make_order_message(0, 1, 101, 3)
    };
    for (const Message& message : expected) {
        Message received{};
        check(receive_announcement(first, received) == Message{}.size() && same_trade_fields(received, message),
              "First subscriber must receive the trade");
        check(receive_announcement(second, received) == Message{}.size() && same_trade_fields(received, message),
              "Second subscriber must receive the same trade");
    }

    // Operation / Checks: one subscriber leaving does not stop the other.
    first.close();
    Message next = make_order_message(0, 2, 102, 1);
    announce_msg(next);
    finish_outgoing_writes();
    Message received{};
    check(receive_announcement(second, received) == Message{}.size() && received == next,
          "Remaining subscriber must continue receiving");
}

void test_buy_announces_when_resting_owner_is_offline() {
    start_test(__func__);
    // Setup: a resting order remains after its owner disconnects.
    reset_server_state();
    udp::socket receiver(io, udp::endpoint(udp::v4(), 0));
    announce_endpoint = udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), receiver.local_endpoint().port());
    trade_seq = 0;
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    place_sell_order(0, 7, 100, 2);
    finish_outgoing_writes();
    check_reply_type(0, SELL_STORED_CODE);
    close_session(0);
    finish_outgoing_writes();

    // Operation: the connected taker fills the offline owner's order.
    place_buy_order(1, 42, 110, 2);
    finish_outgoing_writes();

    // Checks: private request ID and public sequence survive buffer reuse.
    check_order_reply(1, BUY_FILLED_CODE, 42, 100, 2);
    Message received{};
    check(receive_announcement(receiver, received) == 16, "Expected one complete public trade");
    check(same_trade_fields(received, make_order_message(0, 0, 100, 2)), "Incorrect public trade fields");
    check(trade_seq == 1, "The fill must advance the public sequence once");
}

void test_sell_announces_when_resting_owner_is_offline() {
    start_test(__func__);
    // Setup: a resting order remains after its owner disconnects.
    reset_server_state();
    udp::socket receiver(io, udp::endpoint(udp::v4(), 0));
    announce_endpoint = udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), receiver.local_endpoint().port());
    trade_seq = 0;
    connect_logged_in_client(0, 0);
    connect_logged_in_client(1, 1);
    accounts[0].balance = 1000;
    accounts[0].shares = 10;
    accounts[1].balance = 1000;
    accounts[1].shares = 10;
    place_buy_order(0, 7, 100, 2);
    finish_outgoing_writes();
    check_reply_type(0, BUY_STORED_CODE);
    close_session(0);
    finish_outgoing_writes();

    // Operation: the connected taker fills the offline owner's order.
    place_sell_order(1, 42, 90, 2);
    finish_outgoing_writes();

    // Checks: private request ID and public sequence survive buffer reuse.
    check_order_reply(1, SELL_FILLED_CODE, 42, 100, 2);
    Message received{};
    check(receive_announcement(receiver, received) == 16, "Expected one complete public trade");
    check(same_trade_fields(received, make_order_message(0, 0, 100, 2)), "Incorrect public trade fields");
    check(trade_seq == 1, "The fill must advance the public sequence once");
}

int main(int argc, char* argv[]) {
    const std::vector<TestCase> tests = {
        {"test_announcement_overflow_drops_new_messages",
         test_announcement_overflow_drops_new_messages},
        {"test_announcement_restarts_after_queue_drains",
         test_announcement_restarts_after_queue_drains},
        {"test_both_matching_directions_publish_one_event_per_fill",
         test_both_matching_directions_publish_one_event_per_fill},
        {"test_multicast_delivers_trades_to_two_independent_receivers",
         test_multicast_delivers_trades_to_two_independent_receivers},
        {"test_buy_announces_when_resting_owner_is_offline", test_buy_announces_when_resting_owner_is_offline},
        {"test_sell_announces_when_resting_owner_is_offline", test_sell_announces_when_resting_owner_is_offline},
    };
    return run_tests(tests, argc, argv);
}

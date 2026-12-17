#pragma once

// The server already has main(). Rename it while including the implementation,
// so each test file can have its own main() and inspect the server's globals.
#define main original_server_main
#include "../server.cpp"
#undef main

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

constexpr std::uint8_t BUY_COMMAND = 5;
constexpr std::uint8_t SELL_COMMAND = 6;
constexpr std::uint8_t CANCEL_BUY_COMMAND = 7;
constexpr std::uint8_t CANCEL_SELL_COMMAND = 8;

// These are the CLIENT ends of the connections. sessions[] in server.cpp holds
// the SERVER ends. unique_ptr lets a test create/close just the clients it needs.
std::array<std::unique_ptr<tcp::socket>, MAX_SESSIONS> test_client_sockets;

void check(bool condition, const std::string& failure_message) {
    if (!condition) {
        throw std::runtime_error(failure_message);
    }
}

// __func__ at a call site is C++'s built-in name of the current function.
void start_test(const std::string& test_name) {
    std::cout << "Running " << test_name << std::endl;
}

// Direct handler tests do not start read_msg_loop(). Their only pending work
// is outgoing writes, so io.run() returns once those writes finish.
void finish_outgoing_writes() {
    io.restart();
    io.run();
}

void reset_server_state() {
    for (std::uint32_t session_idx = 0; session_idx < MAX_SESSIONS; ++session_idx) {
        if (sessions[session_idx].active) {
            close_session(session_idx);
        }
        test_client_sockets[session_idx].reset();
    }
    finish_outgoing_writes(); // Finish cancellation callbacks before reusing slots.

    accounts.fill(Account{});
    accounts_size = 0;
    user_id_to_account_idx.clear();
    for (ClientSession& session : sessions) {
        session.active = false;
        session.pending = 0;
        session.account_idx = NULL_IDX;
        session.write_buffers.clear();
        session.read_used = 0;
    }

    buy_orders.fill(OrderNode{});
    sell_orders.fill(OrderNode{});
    buy_price_level_to_order_ll.fill(OrderLinkedList{});
    sell_price_level_to_order_ll.fill(OrderLinkedList{});
    buy_order_id_to_idx.clear();
    sell_order_id_to_idx.clear();

    L1_BUY_BITMAP.fill(0);
    L2_BUY_BITMAP.fill(0);
    L3_BUY_BITMAP = 0;
    L1_SELL_BITMAP.fill(0);
    L2_SELL_BITMAP.fill(0);
    L3_SELL_BITMAP = 0;

    free_session_slots.clear();
    free_buy_order_slots.clear();
    free_sell_order_slots.clear();
    for (std::uint32_t order_idx = 0; order_idx < MAX_BUY_ORDERS; ++order_idx) {
        free_buy_order_slots.push_back(order_idx);
    }
    for (std::uint32_t order_idx = 0; order_idx < MAX_SELL_ORDERS; ++order_idx) {
        free_sell_order_slots.push_back(order_idx);
    }
}

// Bypass registration/login here: these tests focus on order handling. The
// Python tests exercise actual registration/login messages through the server.
void connect_logged_in_client(std::uint32_t session_idx, std::uint32_t account_idx) {
    boost::asio::ip::tcp::acceptor test_listener(io,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0));

    test_client_sockets[session_idx] = std::make_unique<tcp::socket>(io);
    test_client_sockets[session_idx]->connect(test_listener.local_endpoint());
    test_listener.accept(sessions[session_idx].sock);

    sessions[session_idx].active = true;
    sessions[session_idx].account_idx = account_idx;
    accounts[account_idx].session_idx = session_idx;
    if (accounts_size <= account_idx) {
        accounts_size = account_idx + 1;
    }
}

std::uint64_t make_order_lookup_key(std::uint32_t account_idx, std::uint32_t request_id) {
    return (static_cast<std::uint64_t>(account_idx) << 32) | request_id;
}

// This is the same 16-byte layout used by handle_buy_msg/handle_sell_msg.
// Cancel requests use the same helper with price=0 and quantity=0.
Message make_order_message(std::uint8_t command_type, std::uint32_t request_id,
                           std::uint32_t price, std::uint32_t quantity) {
    Message message{};
    message[0] = command_type;
    std::memcpy(message.data() + 4, &request_id, 4);
    std::memcpy(message.data() + 8, &price, 4);
    std::memcpy(message.data() + 12, &quantity, 4);
    return message;
}

// Small setup helpers. Each calls exactly the corresponding server handler.
void place_buy_order(std::uint32_t session_idx, std::uint32_t request_id,
                     std::uint32_t price, std::uint32_t quantity) {
    Message message = make_order_message(BUY_COMMAND, request_id, price, quantity);
    handle_buy_msg(session_idx, message);
}

void place_sell_order(std::uint32_t session_idx, std::uint32_t request_id,
                      std::uint32_t price, std::uint32_t quantity) {
    Message message = make_order_message(SELL_COMMAND, request_id, price, quantity);
    handle_sell_msg(session_idx, message);
}

Message receive_reply(std::uint32_t session_idx) {
    Message reply{};
    boost::asio::read(*test_client_sockets[session_idx], boost::asio::buffer(reply));
    return reply;
}

std::uint32_t read_uint32_field(const Message& message, std::size_t byte_offset) {
    std::uint32_t value;
    std::memcpy(&value, message.data() + byte_offset, 4);
    return value;
}

void check_reply_type(std::uint32_t session_idx, std::uint8_t expected_type) {
    Message reply = receive_reply(session_idx);
    check(reply[0] == expected_type, "Unexpected reply type for session " + std::to_string(session_idx));
}

void check_order_reply(std::uint32_t session_idx, std::uint8_t expected_type,
                       std::uint32_t expected_request_id, std::uint32_t expected_price,
                       std::uint32_t expected_quantity) {
    Message reply = receive_reply(session_idx);
    std::string context = "Session " + std::to_string(session_idx) + ": ";
    check(reply[0] == expected_type, context + "incorrect reply type");
    check(read_uint32_field(reply, 4) == expected_request_id, context + "incorrect request ID");
    check(read_uint32_field(reply, 8) == expected_price, context + "incorrect price");
    check(read_uint32_field(reply, 12) == expected_quantity, context + "incorrect quantity");
}

// A test case stores its readable name and the function to call.
struct TestCase {
    const char* name;
    void (*run)();
};

int run_tests(const std::vector<TestCase>& tests, int argc, char* argv[]) {
    if (argc > 2) {
        std::cerr << "Usage: test executable [test_function_name]\n";
        return 1;
    }
    const std::string requested = argc == 2 ? argv[1] : "";
    int executed = 0;
    int failed = 0;
    for (const TestCase& test : tests) {
        if (!requested.empty() && requested != test.name) {
            continue;
        }
        ++executed;
        try {
            test.run();
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "FAILED " << test.name << ": " << error.what() << '\n';
        }
    }
    reset_server_state();
    if (executed == 0) {
        std::cerr << "Unknown test: " << requested << '\n';
        return 1;
    }
    std::cout << executed << " scenarios: " << executed - failed
              << " passed, " << failed << " failed.\n";
    return failed == 0 ? 0 : 1;
}

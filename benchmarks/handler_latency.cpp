// Compile the real implementation, without changing or running its main().
#define main original_server_main
#include "../server.cpp"
#undef main

#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <stdexcept>
#include <string>

namespace benchmark {
using Clock = std::chrono::steady_clock;
constexpr std::uint32_t request_id = 100000;
constexpr std::uint32_t price = 10000;
constexpr std::uint64_t initial_cash = 1000000000000ULL;
constexpr std::uint64_t initial_shares = 1000000000ULL;
// The server copies the seven password bytes into the first seven bytes of a uint64_t.
constexpr std::uint64_t stored_password = std::endian::native == std::endian::big ? 123ULL << 8 : 123;
constexpr std::size_t max_outputs = MAX_WRITE_BUFFERS;
static_assert(MAX_ANNOUNCE_BUFFERS >= max_outputs);

enum class Operation { Rest, Match, Cancel, Duplicate, Insufficient, Register, Login, Logout, Cash, Shares };

struct Scenario {
    std::string name;
    Operation operation;
    bool buy = true;
    std::uint32_t background_orders = 0;
    std::uint32_t resting_orders = 1;
    std::uint32_t incoming_quantity = 1;
    std::uint32_t resting_quantity = 1;
    std::uint32_t cancel_position = 0;
};

struct AccountState {
    std::array<std::uint64_t, 2> cash;
    std::array<std::uint64_t, 2> shares;
};

// All sockets use the server's single io context. Callbacks are drained AFTER
// the timer stops. No peer thread or strategy thread runs during a sample.
tcp::socket peers[] = {tcp::socket(io), tcp::socket(io)};
udp::socket market_receiver(io);
asio::steady_timer deadline(io);
std::array<std::array<Message, max_outputs>, 2> replies;
std::array<Message, max_outputs> trades;
std::array<std::size_t, 2> reply_counts;
std::size_t trade_count = 0;
std::size_t reads_pending = 0;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint32_t field(const Message& message, std::size_t offset) {
    std::uint32_t value;
    std::memcpy(&value, message.data() + offset, 4);
    return value;
}

Message order(bool buy, std::uint32_t id, std::uint32_t limit, std::uint32_t quantity) {
    Message message{};
    message[0] = buy ? 5 : 6;
    std::memcpy(message.data() + 4, &id, 4);
    std::memcpy(message.data() + 8, &limit, 4);
    std::memcpy(message.data() + 12, &quantity, 4);
    return message;
}

Message cancel(bool buy, std::uint32_t id) {
    Message message = order(buy, id, 0, 0);
    message[0] = buy ? 7 : 8;
    return message;
}

auto& order_map(bool buy) {
    return buy ? buy_order_id_to_idx : sell_order_id_to_idx;
}

std::uint64_t key(std::uint32_t account, std::uint32_t id) {
    return (static_cast<std::uint64_t>(account) << 32) | id;
}

void check_order(bool buy, std::uint32_t account, std::uint32_t id,
                 std::uint32_t limit, std::uint32_t quantity) {
    auto entry = order_map(buy).find(key(account, id));
    require(entry != order_map(buy).end(), "Expected resting order is missing");
    const OrderNode& node = buy ? buy_orders[entry->second] : sell_orders[entry->second];
    require(node.account_idx == account && node.request_id == id &&
            node.price == limit && node.quantity == quantity, "Incorrect resting order");
}

void check_reply(const Message& message, std::uint8_t type, std::uint32_t id,
                 std::uint32_t execution_price, std::uint32_t quantity) {
    require(message[0] == type && field(message, 4) == id &&
            field(message, 8) == execution_price && field(message, 12) == quantity,
            "Unexpected reply or trade fields");
}

void complete_read() {
    if (--reads_pending == 0) deadline.cancel();
}

void read_reply(std::uint32_t session, std::size_t expected) {
    asio::async_read(peers[session], asio::buffer(replies[session][reply_counts[session]]),
        [session, expected](boost::system::error_code error, std::size_t size) {
            require(!error && size == Message{}.size(), "TCP reply read failed");
            ++reply_counts[session];
            if (reply_counts[session] < expected) read_reply(session, expected);
            complete_read();
        });
}

void read_trade(std::size_t expected) {
    market_receiver.async_receive(asio::buffer(trades[trade_count]),
        [expected](boost::system::error_code error, std::size_t size) {
            require(!error && size == Message{}.size(), "UDP announcement read failed");
            ++trade_count;
            if (trade_count < expected) read_trade(expected);
            complete_read();
        });
}

void drain_outputs(std::size_t first, std::size_t second, std::size_t announcements) {
    require(first <= max_outputs && second <= max_outputs && announcements <= max_outputs,
            "Benchmark output capacity exceeded");
    require(sessions[0].active && sessions[1].active, "A benchmark session disconnected");
    require(sessions[0].write_buffers.size() == first && sessions[1].write_buffers.size() == second &&
            announce_buffers.size() == announcements, "Unexpected number of handler outputs");
    reply_counts = {};
    trade_count = 0;
    reads_pending = first + second + announcements;
    io.restart();
    if (reads_pending != 0) {
        deadline.expires_after(std::chrono::seconds(5));
        deadline.async_wait([](boost::system::error_code error) {
            require(error == asio::error::operation_aborted, "Timed out draining TCP/UDP outputs");
        });
        if (first) read_reply(0, first);
        if (second) read_reply(1, second);
        if (announcements) read_trade(announcements);
    }
    io.run();
    require(reads_pending == 0 && sessions[0].pending == 0 && sessions[1].pending == 0 &&
            sessions[0].write_buffers.empty() && sessions[1].write_buffers.empty() &&
            announce_buffers.empty(), "Output queues were not fully drained");
}

void open_connections() {
    tcp::acceptor listener(io, tcp::endpoint(asio::ip::make_address(IP_ADDRESS), 0));
    for (std::uint32_t session = 0; session < 2; ++session) {
        peers[session].connect(listener.local_endpoint());
        listener.accept(sessions[session].sock);
        sessions[session].active = true;
    }
    // Mirror the server's multicast setup. TCP options retain their defaults.
    announce_sock.set_option(asio::ip::multicast::outbound_interface(
        asio::ip::make_address_v4(ANNOUNCE_INTERFACE)));
    announce_sock.set_option(asio::ip::multicast::enable_loopback(true));
    announce_sock.set_option(asio::ip::multicast::hops(1));
    market_receiver.open(udp::v4());
    market_receiver.set_option(udp::socket::reuse_address(true));
    market_receiver.bind(udp::endpoint(udp::v4(), ANNOUNCE_PORT));
    market_receiver.set_option(asio::ip::multicast::join_group(
        asio::ip::make_address_v4(ANNOUNCE_IP_ADDRESS),
        asio::ip::make_address_v4(ANNOUNCE_INTERFACE)));
}

void restore_funds() {
    for (std::uint32_t account = 0; account < 2; ++account) {
        accounts[account].balance = initial_cash;
        accounts[account].shares = initial_shares;
    }
}

void reset_engine() {
    drain_outputs(0, 0, 0);
    accounts.fill(Account{});
    accounts_size = 2;
    user_id_to_account_idx = decltype(user_id_to_account_idx){};
    for (std::uint32_t index = 0; index < 2; ++index) {
        accounts[index].user_id = index + 10;
        accounts[index].password = stored_password;
        accounts[index].session_idx = index;
        sessions[index].account_idx = index;
        user_id_to_account_idx.emplace(index + 10, index);
    }
    restore_funds();
    buy_orders.fill(OrderNode{});
    sell_orders.fill(OrderNode{});
    buy_price_level_to_order_ll.fill(OrderLinkedList{});
    sell_price_level_to_order_ll.fill(OrderLinkedList{});
    // Fresh maps prevent an earlier large-book case from changing bucket counts
    // in a later empty-book case. Warmup then exercises the normal growth path.
    buy_order_id_to_idx = decltype(buy_order_id_to_idx){};
    sell_order_id_to_idx = decltype(sell_order_id_to_idx){};
    L1_BUY_BITMAP.fill(0); L2_BUY_BITMAP.fill(0); L3_BUY_BITMAP = 0;
    L1_SELL_BITMAP.fill(0); L2_SELL_BITMAP.fill(0); L3_SELL_BITMAP = 0;
    free_buy_order_slots.clear();
    free_sell_order_slots.clear();
    for (std::uint32_t index = 0; index < MAX_BUY_ORDERS; ++index) free_buy_order_slots.push_back(index);
    for (std::uint32_t index = 0; index < MAX_SELL_ORDERS; ++index) free_sell_order_slots.push_back(index);
    trade_seq = 0;
}

void seed_orders(std::uint32_t session, bool buy, std::uint32_t count,
                 std::uint32_t quantity, bool background = false) {
    // Keep setup batches below the real per-session reply queue limit.
    for (std::uint32_t first = 0; first < count; first += 25) {
        std::uint32_t batch = std::min(25u, count - first);
        for (std::uint32_t index = first; index < first + batch; ++index) {
            auto limit = background ? (buy ? 9000 - index % 100 : 11000 + index % 100) : price;
            Message message = order(buy, index + 1, limit, quantity);
            handle_msg(session, message);
        }
        drain_outputs(session == 0 ? batch : 0, session == 1 ? batch : 0, 0);
        for (std::uint32_t index = 0; index < batch; ++index)
            require(replies[session][index][0] == (buy ? BUY_STORED_CODE : SELL_STORED_CODE),
                    "Setup order failed to rest");
    }
}

void cancel_unmeasured(std::uint32_t session, bool buy, std::uint32_t id) {
    Message message = cancel(buy, id);
    handle_msg(session, message);
    drain_outputs(session == 0, session == 1, 0);
    require(replies[session][0][0] == (buy ? CANCEL_BUY_SUCCESS_CODE : CANCEL_SELL_SUCCESS_CODE),
            "Cleanup cancellation failed");
}

Message prepare(const Scenario& scenario) {
    switch (scenario.operation) {
        case Operation::Match:
            seed_orders(1, !scenario.buy, scenario.resting_orders, scenario.resting_quantity);
            return order(scenario.buy, request_id, scenario.buy ? price + 10 : price - 10,
                         scenario.incoming_quantity);
        case Operation::Cancel:
            seed_orders(0, scenario.buy, scenario.resting_orders, 1);
            return cancel(scenario.buy, scenario.cancel_position + 1);
        case Operation::Duplicate: {
            Message original = order(scenario.buy, request_id, price, 1);
            handle_msg(0, original);
            drain_outputs(1, 0, 0);
            return order(scenario.buy, request_id, price + 1, 2);
        }
        case Operation::Insufficient:
            if (scenario.buy) accounts[0].balance = 0;
            else accounts[0].shares = 0;
            return order(scenario.buy, request_id, price, 1);
        case Operation::Register:
        case Operation::Login: {
            Message message{};
            message[0] = scenario.operation == Operation::Register ? 0 : 1;
            std::uint64_t user = scenario.operation == Operation::Register ? 777 : 10;
            std::uint64_t password = stored_password;
            std::memcpy(message.data() + 1, &password, 7);
            std::memcpy(message.data() + 8, &user, 8);
            if (scenario.operation == Operation::Login) {
                sessions[0].account_idx = NULL_IDX;
                accounts[0].session_idx = NULL_IDX;
            }
            return message;
        }
        case Operation::Logout: {
            Message message{};
            message[0] = 2;
            return message;
        }
        case Operation::Cash:
        case Operation::Shares: {
            Message message{};
            message[0] = scenario.operation == Operation::Cash ? 3 : 4;
            std::uint64_t amount = 100;
            std::memcpy(message.data() + 8, &amount, 8);
            return message;
        }
        default: return order(scenario.buy, request_id, price, 1);
    }
}

AccountState account_state() {
    return {{accounts[0].balance, accounts[1].balance}, {accounts[0].shares, accounts[1].shares}};
}

void validate_and_cleanup(const Scenario& scenario, const AccountState& before, std::uint32_t first_sequence) {
    auto expected = before;
    if (scenario.operation == Operation::Match) {
        auto filled = std::min(scenario.incoming_quantity, scenario.resting_orders * scenario.resting_quantity);
        auto remainder = scenario.incoming_quantity - filled;
        drain_outputs(scenario.resting_orders + (remainder != 0), scenario.resting_orders, scenario.resting_orders);
        auto quantity_left = filled;
        for (std::uint32_t index = 0; index < scenario.resting_orders; ++index) {
            auto quantity = std::min(quantity_left, scenario.resting_quantity);
            check_reply(replies[0][index], scenario.buy ? BUY_FILLED_CODE : SELL_FILLED_CODE, request_id, price, quantity);
            check_reply(replies[1][index], scenario.buy ? SELL_FILLED_CODE : BUY_FILLED_CODE, index + 1, price, quantity);
            // Public trades define sequence/price/quantity; byte 0 is ignored.
            require(field(trades[index], 4) == first_sequence + index &&
                    field(trades[index], 8) == price && field(trades[index], 12) == quantity,
                    "Unexpected trade fields");
            quantity_left -= quantity;
        }
        require(trade_seq == first_sequence + scenario.resting_orders, "Incorrect trade sequence advancement");
        auto limit = scenario.buy ? price + 10 : price - 10;
        if (remainder) {
            check_reply(replies[0][scenario.resting_orders], scenario.buy ? BUY_STORED_CODE : SELL_STORED_CODE,
                        request_id, limit, remainder);
            check_order(scenario.buy, 0, request_id, limit, remainder);
        } else require(!order_map(scenario.buy).contains(key(0, request_id)), "Fully filled order was stored");
        if (scenario.buy) {
            expected.cash[0] -= static_cast<std::uint64_t>(filled) * price + static_cast<std::uint64_t>(remainder) * limit;
            expected.shares[0] += filled;
            expected.cash[1] += static_cast<std::uint64_t>(filled) * price;
        } else {
            expected.shares[0] -= scenario.incoming_quantity;
            expected.cash[0] += static_cast<std::uint64_t>(filled) * price;
            expected.shares[1] += filled;
        }
        require(account_state().cash == expected.cash && account_state().shares == expected.shares, "Incorrect fill settlement");
        if (remainder) cancel_unmeasured(0, scenario.buy, request_id);
        if (filled < scenario.resting_orders * scenario.resting_quantity) {
            check_order(!scenario.buy, 1, 1, price, scenario.resting_quantity - filled);
            cancel_unmeasured(1, !scenario.buy, 1);
        }
    } else {
        drain_outputs(1, 0, 0);
        const Message& reply = replies[0][0];
        switch (scenario.operation) {
            case Operation::Rest:
                check_reply(reply, scenario.buy ? BUY_STORED_CODE : SELL_STORED_CODE, request_id, price, 1);
                check_order(scenario.buy, 0, request_id, price, 1);
                if (scenario.buy) expected.cash[0] -= price;
                else --expected.shares[0];
                break;
            case Operation::Cancel:
                check_reply(reply, scenario.buy ? CANCEL_BUY_SUCCESS_CODE : CANCEL_SELL_SUCCESS_CODE,
                            scenario.cancel_position + 1, price, 1);
                require(!order_map(scenario.buy).contains(key(0, scenario.cancel_position + 1)), "Cancelled order is still indexed");
                if (scenario.buy) expected.cash[0] += price;
                else ++expected.shares[0];
                break;
            case Operation::Duplicate:
                require(reply[0] == (scenario.buy ? BUY_INVALID_REQUEST_ID_CODE : SELL_INVALID_REQUEST_ID_CODE), "Duplicate ID was not rejected");
                check_order(scenario.buy, 0, request_id, price, 1);
                break;
            case Operation::Insufficient:
                require(reply[0] == (scenario.buy ? BUY_INSUFFICIENT_FUNDS_CODE : SELL_INSUFFICIENT_SHARES_CODE), "Insufficient funds/shares were not rejected");
                require(!order_map(scenario.buy).contains(key(0, request_id)), "Rejected order was stored");
                break;
            default:
                std::uint8_t expected_code = scenario.operation == Operation::Register ? OPEN_ACCOUNT_SUCCESS_CODE :
                    scenario.operation == Operation::Login ? LOGIN_SUCCESS_CODE :
                    scenario.operation == Operation::Logout ? LOGOUT_SUCCESS_CODE :
                    scenario.operation == Operation::Cash ? DEPOSIT_CASH_SUCCESS_CODE : DEPOSIT_SHARES_SUCCESS_CODE;
                require(reply[0] == expected_code, "Account operation failed");
                if (scenario.operation == Operation::Register)
                    require(accounts_size == 3 && user_id_to_account_idx.at(777) == 2 && accounts[2].password == stored_password,
                            "Registration did not create the account");
                if (scenario.operation == Operation::Login)
                    require(sessions[0].account_idx == 0 && accounts[0].session_idx == 0, "Login links are incorrect");
                if (scenario.operation == Operation::Logout)
                    require(sessions[0].account_idx == NULL_IDX && accounts[0].session_idx == NULL_IDX, "Logout links are incorrect");
                if (scenario.operation == Operation::Cash) expected.cash[0] += 100;
                if (scenario.operation == Operation::Shares) expected.shares[0] += 100;
                break;
        }
        require(account_state().cash == expected.cash && account_state().shares == expected.shares, "Incorrect account changes");
        if (scenario.operation == Operation::Rest || scenario.operation == Operation::Duplicate)
            cancel_unmeasured(0, scenario.buy, request_id);
        if (scenario.operation == Operation::Cancel)
            for (std::uint32_t index = 0; index < scenario.resting_orders; ++index)
                if (index != scenario.cancel_position) cancel_unmeasured(0, scenario.buy, index + 1);
        if (scenario.operation == Operation::Register) {
            user_id_to_account_idx.erase(777);
            accounts[2] = Account{};
            accounts_size = 2;
        }
        if (scenario.operation == Operation::Logout) {
            sessions[0].account_idx = 0;
            accounts[0].session_idx = 0;
        }
    }
    require(buy_order_id_to_idx.size() + sell_order_id_to_idx.size() == scenario.background_orders,
            "Cleanup did not restore the background book");
    require(free_buy_order_slots.size() + buy_order_id_to_idx.size() == MAX_BUY_ORDERS &&
            free_sell_order_slots.size() + sell_order_id_to_idx.size() == MAX_SELL_ORDERS,
            "Order slots leaked during a benchmark iteration");
    require((L3_BUY_BITMAP != 0) == !buy_order_id_to_idx.empty() &&
            (L3_SELL_BITMAP != 0) == !sell_order_id_to_idx.empty(), "Book bitmap/index disagreement");
    restore_funds();
}

std::vector<Scenario> scenarios() {
    std::vector<Scenario> result;
    for (bool buy : {true, false}) {
        std::string side = buy ? "buy" : "sell";
        result.push_back({side + "_rest_empty", Operation::Rest, buy});
        Scenario populated{side + "_rest_1000_orders", Operation::Rest, buy};
        populated.background_orders = 1000;
        result.push_back(populated);
        result.push_back({side + "_match_1", Operation::Match, buy});
        Scenario incoming{side + "_partial_then_rest", Operation::Match, buy};
        incoming.incoming_quantity = 2;
        result.push_back(incoming);
        Scenario resting{side + "_partial_resting_order", Operation::Match, buy};
        resting.resting_quantity = 2;
        result.push_back(resting);
        for (std::uint32_t count : {10u, 50u, 101u, 200u, 500u, 1000u}) {
            Scenario sweep{side + "_match_" + std::to_string(count), Operation::Match, buy};
            sweep.resting_orders = count;
            sweep.incoming_quantity = count;
            result.push_back(sweep);
        }
        for (const std::string position : {"only", "head", "middle", "tail"}) {
            Scenario cancellation{"cancel_" + side + "_" + position, Operation::Cancel, buy};
            cancellation.resting_orders = position == "only" ? 1 : 3;
            cancellation.cancel_position = position == "middle" ? 1 : position == "tail" ? 2 : 0;
            result.push_back(cancellation);
        }
        result.push_back({side + "_duplicate_id", Operation::Duplicate, buy});
        result.push_back({side + "_insufficient_funds", Operation::Insufficient, buy});
    }
    result.push_back({"register", Operation::Register});
    result.push_back({"login", Operation::Login});
    result.push_back({"logout", Operation::Logout});
    result.push_back({"deposit_cash", Operation::Cash});
    result.push_back({"deposit_shares", Operation::Shares});
    return result;
}

struct Statistics {
    double minimum, median, p95, p99, maximum, mean;
};

Statistics statistics(std::vector<std::int64_t> samples) {
    std::sort(samples.begin(), samples.end());
    auto percentile = [&](double fraction) {
        return static_cast<double>(samples[static_cast<std::size_t>(std::ceil(fraction * samples.size())) - 1]);
    };
    return {static_cast<double>(samples.front()), percentile(0.5), percentile(0.95), percentile(0.99),
            static_cast<double>(samples.back()), std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size()};
}

std::int64_t iteration(const Scenario& scenario, bool timed) {
    Message message = prepare(scenario);
    auto before = account_state();
    auto sequence = trade_seq;
    std::int64_t elapsed = 0;
    if (timed) {
        auto start = Clock::now();
        handle_msg(0, message);
        auto end = Clock::now();
        elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    } else handle_msg(0, message);
    validate_and_cleanup(scenario, before, sequence);
    return elapsed;
}

int run(int argc, char* argv[]) {
    std::size_t samples = 100, warmup = 10, repetitions = 3;
    bool verify = false, list = false;
    std::string selected, output;
    for (int index = 1; index < argc; ++index) {
        std::string option = argv[index];
        if (option == "--verify") verify = true;
        else if (option == "--list") list = true;
        else {
            require(index + 1 < argc, "Missing option value: " + option);
            std::string value = argv[++index];
            if (option == "--case") selected = value;
            else if (option == "--output") output = value;
            else if (option == "--samples" || option == "--warmup" || option == "--repetitions") {
                require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos, "Expected a nonnegative integer");
                auto number = std::stoull(value);
                if (option == "--samples") samples = number;
                if (option == "--warmup") warmup = number;
                if (option == "--repetitions") repetitions = number;
            } else throw std::runtime_error("Unknown option: " + option);
        }
    }
    require(samples > 0 && repetitions > 0, "Samples and repetitions must be positive");
    auto cases = scenarios();
    if (list) {
        for (const auto& scenario : cases) std::cout << scenario.name << '\n';
        return 0;
    }
    if (!selected.empty()) {
        std::erase_if(cases, [&](const Scenario& scenario) { return scenario.name != selected; });
        require(!cases.empty(), "Unknown benchmark case: " + selected);
    }
    std::ofstream csv;
    if (!verify && !output.empty()) {
        csv.open(output);
        require(csv.good(), "Cannot open output CSV: " + output);
        csv << "case,repetition,samples,min_ns,p50_ns,p95_ns,p99_ns,max_ns,mean_ns\n";
    }
    // Calibration is reported, never subtracted from the actual observations.
    if (!verify) {
        std::vector<std::int64_t> clock_samples;
        clock_samples.reserve(10000);
        for (int index = 0; index < 10000; ++index) {
            auto start = Clock::now();
            auto end = Clock::now();
            clock_samples.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        }
        auto clocks = statistics(clock_samples);
        std::cout << "Clock pair: p50=" << clocks.median << " ns, p99=" << clocks.p99 << " ns (not subtracted)\n";
        if (csv.is_open()) csv << "clock_pair,0,10000," << clocks.minimum << ',' << clocks.median << ','
            << clocks.p95 << ',' << clocks.p99 << ',' << clocks.maximum << ',' << clocks.mean << '\n';
        std::cout << "Samples/case/run=" << samples << ", warmup=" << warmup << ", repetitions=" << repetitions << '\n';
        std::cout << "Timed boundary: handle_msg() only, real TCP/UDP initiation included; completion excluded.\n";
        std::cout << std::left << std::setw(32) << "case" << " run       p50 ns       p95 ns       p99 ns\n";
    }
    open_connections();
    // Rotate the starting case between repetitions to reduce fixed-order bias.
    for (std::size_t repetition = 0; repetition < (verify ? 1 : repetitions); ++repetition) {
        for (std::size_t index = 0; index < cases.size(); ++index) {
            const auto& scenario = cases[(index + repetition * 7) % cases.size()];
            reset_engine();
            if (scenario.background_orders) seed_orders(1, scenario.buy, scenario.background_orders, 1, true);
            restore_funds();
            if (verify) {
                // Repeated reuse exercises cleanup, stale links and queue ownership.
                for (int attempt = 0; attempt < 5; ++attempt) iteration(scenario, false);
                std::cout << "Verified " << scenario.name << '\n';
                continue;
            }
            for (std::size_t attempt = 0; attempt < warmup; ++attempt) iteration(scenario, false);
            std::vector<std::int64_t> durations;
            durations.reserve(samples);
            for (std::size_t attempt = 0; attempt < samples; ++attempt) durations.push_back(iteration(scenario, true));
            auto stats = statistics(durations);
            std::cout << std::left << std::setw(32) << scenario.name << std::right << std::setw(4) << repetition + 1
                      << std::setw(13) << stats.median << std::setw(13) << stats.p95 << std::setw(13) << stats.p99 << std::endl;
            if (csv.is_open()) csv << scenario.name << ',' << repetition + 1 << ',' << samples << ',' << stats.minimum
                << ',' << stats.median << ',' << stats.p95 << ',' << stats.p99 << ',' << stats.maximum << ',' << stats.mean << '\n';
        }
    }
    drain_outputs(0, 0, 0);
    for (std::uint32_t index = 0; index < 2; ++index) close_session(index);
    io.restart(); io.run();
    return 0;
}
} // namespace benchmark

int main(int argc, char* argv[]) {
    try { return benchmark::run(argc, argv); }
    catch (const std::exception& error) {
        std::cerr << "Benchmark failed: " << error.what() << '\n';
        return 1;
    }
}

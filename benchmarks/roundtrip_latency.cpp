// A wire-protocol client. The unmodified server runs in a separate process.
#include <algorithm>
#include <array>
#include <boost/asio.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using Message = std::array<std::uint8_t, 16>;
using Clock = std::chrono::steady_clock;
asio::io_context io;
tcp::socket taker(io), maker(io);
asio::steady_timer deadline(io);

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}
Message order(std::uint8_t type, std::uint32_t id, std::uint32_t price = 0, std::uint32_t quantity = 0) {
    Message msg{};
    msg[0] = type;
    std::memcpy(msg.data() + 4, &id, 4);
    std::memcpy(msg.data() + 8, &price, 4);
    std::memcpy(msg.data() + 12, &quantity, 4);
    return msg;
}
std::uint32_t field(const Message& msg, std::size_t offset) {
    std::uint32_t value;
    std::memcpy(&value, msg.data() + offset, 4);
    return value;
}
void check_order(const Message& msg, std::uint8_t code, std::uint32_t id, std::uint32_t quantity) {
    require(msg[0] == code && field(msg, 4) == id && field(msg, 8) == 100 && field(msg, 12) == quantity,
            "Unexpected order reply fields");
}
struct Timings { std::int64_t first, last; };

// Own all borrowed buffers until BOTH reads and the write complete. Prepare the
// reads and deadline before timing. Only one command/batch is outstanding.
Timings exchange(tcp::socket& sender, const std::vector<Message>& requests,
                 std::vector<Message>& replies, std::vector<Message>& maker_replies) {
    io.restart();
    int pending = maker_replies.empty() ? 2 : 3;
    bool failed = false;
    Clock::time_point start, first, last;
    auto complete = [&](boost::system::error_code error) {
        if (error) failed = true;
        if (--pending == 0) deadline.cancel();
    };
    std::size_t received = 0;
    const std::size_t expected = replies.size() * sizeof(Message);
    std::function<void()> read_next;
    read_next = [&] {
        auto* data = reinterpret_cast<std::uint8_t*>(replies.data());
        // Match client.hpp's maximum read size while retaining all frames
        // in the validation vector rather than compacting a receive buffer.
        const auto available = std::min(std::size_t{64} * sizeof(Message), expected - received);
        sender.async_read_some(asio::buffer(data + received, available),
            [&](boost::system::error_code error, std::size_t bytes) {
                const auto now = Clock::now();
                if (error) { complete(error); return; }
                const auto previous = received;
                received += bytes;
                if (previous < sizeof(Message) && received >= sizeof(Message)) first = now;
                if (received == expected) { last = now; complete(error); }
                else read_next();
            });
    };
    read_next();
    if (!maker_replies.empty())
        asio::async_read(maker, asio::buffer(maker_replies),
            [&](boost::system::error_code error, std::size_t) { complete(error); });
    deadline.expires_after(std::chrono::seconds(5));
    deadline.async_wait([&](boost::system::error_code error) {
        if (!error) {
            failed = true;
            boost::system::error_code ignored;
            taker.close(ignored);
            maker.close(ignored);
        }
    });
    // Exact measurement boundary: no strategy, client queue, or dispatch before send.
    start = Clock::now();
    asio::async_write(sender, asio::buffer(requests),
        [&](boost::system::error_code error, std::size_t) { complete(error); });
    io.run();
    require(!failed && pending == 0, "Write/read failed or timed out; sample is not a success");
    return {std::chrono::duration_cast<std::chrono::nanoseconds>(first - start).count(),
            std::chrono::duration_cast<std::chrono::nanoseconds>(last - start).count()};
}
Message command(tcp::socket& socket, const Message& msg) {
    std::vector<Message> replies(1), none;
    exchange(socket, {msg}, replies, none);
    return replies[0];
}
void authenticate(tcp::socket& socket, std::uint64_t user) {
    Message msg{};
    std::memcpy(msg.data() + 8, &user, 8);
    require(command(socket, msg)[0] == 1, "Registration failed");
    msg[0] = 1;
    require(command(socket, msg)[0] == 4, "Login failed");
    const std::uint64_t funds = 1000000000000ULL;
    for (std::uint8_t code : {3, 4}) {
        msg = {}; msg[0] = code;
        std::memcpy(msg.data() + 8, &funds, 8);
        require(command(socket, msg)[0] == (code == 3 ? 11 : 13), "Deposit failed");
    }
}
struct Scenario { std::string name; bool buy; bool cancel; std::uint32_t matches; };
std::vector<Scenario> scenarios() {
    std::vector<Scenario> cases;
    for (bool buy : {true, false}) {
        std::string side = buy ? "buy" : "sell";
        cases.push_back({side + "_rest", buy, false, 0});
        cases.push_back({"cancel_" + side, buy, true, 0});
        for (std::uint32_t count : {1, 50, 101, 200, 500, 1000})
            cases.push_back({side + "_match_" + std::to_string(count), buy, false, count});
    }
    return cases;
}
Timings iteration(const Scenario& scenario) {
    bool buy = scenario.buy;
    if (scenario.matches) {
        std::vector<Message> requests, replies(scenario.matches), none;
        for (std::uint32_t id = 1; id <= scenario.matches; ++id)
            requests.push_back(order(buy ? 6 : 5, id, 100, 1));
        exchange(maker, requests, replies, none); // Seed opposite book outside timing.
        for (std::uint32_t i = 0; i < scenario.matches; ++i)
            check_order(replies[i], buy ? 32 : 23, i + 1, 1);
        std::vector<Message> fills(scenario.matches), maker_fills(scenario.matches);
        auto times = exchange(taker, {order(buy ? 5 : 6, 100000, 100, scenario.matches)}, fills, maker_fills);
        for (std::uint32_t i = 0; i < scenario.matches; ++i) {
            check_order(fills[i], buy ? 21 : 30, 100000, 1);
            check_order(maker_fills[i], buy ? 30 : 21, i + 1, 1);
        }
        return times;
    }
    auto place = order(buy ? 5 : 6, 100000, 100, 1);
    auto cancel = order(buy ? 7 : 8, 100000);
    if (scenario.cancel) check_order(command(taker, place), buy ? 23 : 32, 100000, 1);
    std::vector<Message> replies(1), none;
    auto times = exchange(taker, {scenario.cancel ? cancel : place}, replies, none);
    check_order(replies[0], scenario.cancel ? (buy ? 33 : 36) : (buy ? 23 : 32), 100000, 1);
    if (!scenario.cancel) check_order(command(taker, cancel), buy ? 33 : 36, 100000, 1);
    return times;
}
void report(std::ofstream& csv, const std::string& name, int repetition, std::vector<std::int64_t> values) {
    std::sort(values.begin(), values.end());
    auto percentile = [&](double fraction) { return values[static_cast<std::size_t>(std::ceil(fraction * values.size())) - 1]; };
    csv << name << ',' << repetition << ',' << values.size() << ',' << values.front() << ','
        << percentile(.5) << ',' << percentile(.95) << ',' << percentile(.99) << ',' << values.back() << ','
        << std::accumulate(values.begin(), values.end(), 0.0) / values.size() << '\n';
    std::cout << name << " run " << repetition << ": p50=" << percentile(.5)
              << " ns p99=" << percentile(.99) << " ns\n";
}
int main(int argc, char* argv[]) {
    try {
        int samples = 100, warmup = 10, repetitions = 3;
        bool verify = false, list = false;
        std::string selected, output;
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--verify") verify = true;
            else if (arg == "--list") list = true;
            else {
                require(i + 1 < argc, "Missing option value");
                std::string value = argv[++i];
                if (arg == "--case") selected = value;
                else if (arg == "--output") output = value;
                else if (arg == "--samples" || arg == "--warmup" || arg == "--repetitions") {
                    require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos,
                            "Expected a nonnegative integer");
                    int number = std::stoi(value);
                    if (arg == "--samples") samples = number;
                    if (arg == "--warmup") warmup = number;
                    if (arg == "--repetitions") repetitions = number;
                }
                else throw std::runtime_error("Unknown option: " + arg);
            }
        }
        auto cases = scenarios();
        if (list) { for (auto& scenario : cases) std::cout << scenario.name << '\n'; return 0; }
        require(samples > 0 && warmup >= 0 && repetitions > 0, "Invalid sample counts");
        if (!selected.empty()) {
            std::erase_if(cases, [&](auto& scenario) { return scenario.name != selected; });
            require(!cases.empty(), "Unknown benchmark case");
        }
        if (verify) { samples = 5; warmup = 0; repetitions = 1; }
        std::ofstream csv;
        if (!verify) {
            csv.open(output);
            require(csv.good(), "Cannot open output CSV");
            csv << "case,repetition,samples,min_ns,p50_ns,p95_ns,p99_ns,max_ns,mean_ns\n";
        }
        auto endpoint = tcp::endpoint(asio::ip::make_address("127.0.0.1"), 9000);
        taker.connect(endpoint); maker.connect(endpoint);
        // Preserve server/client TCP defaults, including Nagle. No client.hpp dispatch.
        authenticate(taker, 91000001); authenticate(maker, 91000002);
        for (int repetition = 1; repetition <= repetitions; ++repetition) {
            std::rotate(cases.begin(), cases.begin() + (repetition == 1 ? 0 : 3 % cases.size()), cases.end());
            for (auto& scenario : cases) {
                for (int i = 0; i < warmup; ++i) iteration(scenario);
                std::vector<std::int64_t> first, last;
                first.reserve(samples); last.reserve(samples);
                for (int i = 0; i < samples; ++i) {
                    auto times = iteration(scenario);
                    first.push_back(times.first); last.push_back(times.last);
                }
                if (!verify) {
                    report(csv, scenario.name + "_first_reply", repetition, first);
                    report(csv, scenario.name + "_final_reply", repetition, last);
                }
            }
        }
        std::cout << cases.size() << " round-trip workloads verified; no missing private replies.\n";
    } catch (const std::exception& error) {
        std::cerr << "Round-trip benchmark failed: " << error.what() << '\n'; return 1;
    }
}

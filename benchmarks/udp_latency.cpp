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
// Keep successful per-datagram validation allocation-free.
void require(bool ok, const char* reason) {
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
#include <condition_variable>
#include <mutex>
#include <thread>
#include <exception>
#include <filesystem>

// Only the live server thread touches the in-progress fields. Finished
// observations cross to the measuring thread through the mutex/CV.
struct UdpProbe {
    Clock::time_point start;
    std::uint32_t id = 0, expected = 0, completed = 0, sequence = 0;
    std::int64_t first = 0;
    bool valid = true;
    struct Result { std::uint32_t id = 0; std::int64_t first = 0, last = 0; bool valid = false; };
    Result result;
    std::mutex mutex;
    std::condition_variable ready;
    void begin(const Message& msg, std::uint32_t next_sequence) {
        if ((msg[0] != 5 && msg[0] != 6) || field(msg, 4) < 100000) return;
        start = Clock::now();
        id = field(msg, 4);
        expected = field(msg, 12);
        completed = 0;
        sequence = next_sequence;
        valid = expected > 0;
    }
    void sent(const Message& msg, bool error) {
        if (id == 0 || completed >= expected) return;
        valid = valid && !error && field(msg, 4) == sequence + completed;
        const bool is_first = completed == 0;
        const bool is_last = completed + 1 == expected;
        // Two clock reads per order, not one clock read for every trade.
        if (is_first || is_last) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            if (is_first) first = elapsed;
            if (is_last) {
                std::lock_guard lock(mutex);
                result = {id, first, elapsed, valid};
            }
        }
        ++completed;
        if (is_last) ready.notify_one();
    }
    Result wait(std::uint32_t request) {
        std::unique_lock lock(mutex);
        require(ready.wait_for(lock, std::chrono::seconds(5), [&] { return result.id == request; }),
                "Timed out waiting for server UDP completions");
        require(result.valid, "UDP send failed or server sequence incorrect");
        return result;
    }
} probe;

#include "udp_baseline_server.inc"

struct ServerRunner {
    std::exception_ptr error;
    std::thread thread{[this] {
        try { udp_server::run_server(); }
        catch (...) { error = std::current_exception(); }
    }};
    ~ServerRunner() { udp_server::io.stop(); thread.join(); }
};

using udp = asio::ip::udp;
udp::socket market(io);
udp::endpoint publisher;
std::uint32_t next_sequence = 0, next_request = 100000;
struct UdpTimings {
    std::int64_t server_first, server_last, subscriber_first, subscriber_last,
                 private_first, private_last;
};
UdpTimings iteration(bool buy, std::uint32_t matches) {
    std::vector<Message> seeds, replies(matches), none;
    for (std::uint32_t id = 1; id <= matches; ++id)
        seeds.push_back(order(buy ? 6 : 5, id, 100, 1));
    exchange(maker, seeds, replies, none);
    for (std::uint32_t i = 0; i < matches; ++i)
        check_order(replies[i], buy ? 32 : 23, i + 1, 1);

    const auto request_id = next_request++;
    const std::vector<Message> request{order(buy ? 5 : 6, request_id, 100, matches)};
    std::vector<Message> fills(matches), maker_fills(matches);
    Message announcement;
    std::vector<bool> seen(matches, false);
    std::size_t public_count = 0, private_bytes = 0;
    int pending = 4;
    bool failed = false;
    Clock::time_point start, first_public, last_public, first_private, last_private;
    auto complete = [&](boost::system::error_code ec) {
        failed = failed || bool(ec);
        if (--pending == 0) deadline.cancel();
    };
    std::function<void()> receive_public, receive_private;
    receive_public = [&] {
        market.async_receive_from(asio::buffer(announcement), publisher,
            [&](boost::system::error_code ec, std::size_t bytes) {
                const auto now = Clock::now();
                if (ec) { complete(ec); return; }
                require(bytes == sizeof(Message), "UDP datagram size incorrect");
                const std::uint32_t index = field(announcement, 4) - next_sequence;
                require(index < matches, "Unexpected UDP sequence range");
                require(!seen[index], "Duplicate UDP announcement");
                require(index == public_count, "Reordered UDP announcement");
                require(field(announcement, 8) == 100 && field(announcement, 12) == 1,
                        "UDP trade fields incorrect");
                seen[index] = true;
                if (public_count++ == 0) first_public = now;
                if (public_count == matches) { last_public = now; complete(ec); }
                else receive_public();
            });
    };
    receive_private = [&] {
        auto* data = reinterpret_cast<std::uint8_t*>(fills.data());
        const auto available = std::min(std::size_t{64} * sizeof(Message), fills.size() * sizeof(Message) - private_bytes);
        taker.async_read_some(asio::buffer(data + private_bytes, available),
            [&](boost::system::error_code ec, std::size_t bytes) {
                const auto now = Clock::now();
                if (ec) { complete(ec); return; }
                const auto previous = private_bytes;
                private_bytes += bytes;
                if (previous < sizeof(Message) && private_bytes >= sizeof(Message)) first_private = now;
                if (private_bytes == fills.size() * sizeof(Message)) { last_private = now; complete(ec); }
                else receive_private();
            });
    };
    io.restart();
    receive_public();
    receive_private();
    asio::async_read(maker, asio::buffer(maker_fills),
        [&](boost::system::error_code ec, std::size_t) { complete(ec); });
    deadline.expires_after(std::chrono::seconds(5));
    deadline.async_wait([&](boost::system::error_code ec) {
        if (!ec) {
            failed = true;
            boost::system::error_code ignored;
            taker.close(ignored); maker.close(ignored); market.close(ignored);
        }
    });
    start = Clock::now();
    asio::async_write(taker, asio::buffer(request),
        [&](boost::system::error_code ec, std::size_t) { complete(ec); });
    io.run();
    require(!failed && pending == 0,
            "UDP sample failed/timed out: received " + std::to_string(public_count) +
            " of " + std::to_string(matches) + " announcements; run not accepted");
    require(public_count == matches, "Missing UDP announcements");
    const auto server = probe.wait(request_id);
    for (std::uint32_t i = 0; i < matches; ++i) {
        check_order(fills[i], buy ? 21 : 30, request_id, 1);
        check_order(maker_fills[i], buy ? 30 : 21, i + 1, 1);
    }
    next_sequence += matches;
    auto elapsed = [&](auto point) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(point - start).count();
    };
    return {server.first, server.last, elapsed(first_public), elapsed(last_public),
            elapsed(first_private), elapsed(last_private)};
}
void report(std::ofstream& csv, const std::string& name, int repetition, std::vector<std::int64_t> values) {
    std::sort(values.begin(), values.end());
    auto percentile = [&](double p) { return values[static_cast<std::size_t>(std::ceil(p * values.size())) - 1]; };
    csv << name << ',' << repetition << ',' << values.size() << ',' << values.front() << ','
        << percentile(.5) << ',' << percentile(.95) << ',' << percentile(.99) << ',' << values.back() << ','
        << std::accumulate(values.begin(), values.end(), 0.0) / values.size() << '\n';
    std::cout << name << " run " << repetition << ": p50=" << percentile(.5) << " ns\n";
}
int main(int argc, char* argv[]) {
    try {
        int samples = 100, warmup = 10, repetitions = 3;
        bool verify = false, list = false;
        std::string selected, output;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--verify") verify = true;
            else if (arg == "--list") list = true;
            else {
                require(i + 1 < argc, "Missing option value");
                const std::string value = argv[++i];
                if (arg == "--case") selected = value;
                else if (arg == "--output") output = value;
                else {
                    require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos, "Expected nonnegative integer");
                    const int number = std::stoi(value);
                    if (arg == "--samples") samples = number;
                    else if (arg == "--warmup") warmup = number;
                    else if (arg == "--repetitions") repetitions = number;
                    else throw std::runtime_error("Unknown option: " + arg);
                }
            }
        }
        struct Case { std::string name; bool buy; std::uint32_t count; };
        std::vector<Case> cases;
        for (bool buy : {true, false})
            for (std::uint32_t count : {1, 50, 101, 200, 500, 1000})
                cases.push_back({std::string(buy ? "buy" : "sell") + "_match_" + std::to_string(count), buy, count});
        if (list) { for (const auto& c : cases) std::cout << c.name << '\n'; return 0; }
        require(samples > 0 && repetitions > 0 && warmup >= 0, "Invalid sample counts");
        if (!selected.empty()) {
            std::erase_if(cases, [&](const auto& c) { return c.name != selected; });
            require(!cases.empty(), "Unknown case");
        }
        if (verify) { samples = 3; warmup = 0; repetitions = 1; }
        std::ofstream csv;
        if (!verify) {
            csv.open(output);
            require(csv.good(), "Cannot open CSV");
            csv << "case,repetition,samples,min_ns,p50_ns,p95_ns,p99_ns,max_ns,mean_ns\n";
        }
        market.open(udp::v4());
        market.set_option(asio::socket_base::reuse_address(true));
        market.bind(udp::endpoint(udp::v4(), udp_server::ANNOUNCE_PORT));
        market.set_option(asio::ip::multicast::join_group(
            asio::ip::make_address_v4(udp_server::ANNOUNCE_IP_ADDRESS),
            asio::ip::make_address_v4(udp_server::ANNOUNCE_INTERFACE)));
        asio::socket_base::receive_buffer_size buffer;
        market.get_option(buffer);
        std::cout << "UDP receive buffer bytes=" << buffer.value() << "; defaults retained\n";
        ServerRunner server;
        const auto endpoint = tcp::endpoint(asio::ip::make_address("127.0.0.1"), 9000);
        taker.connect(endpoint); maker.connect(endpoint);
        authenticate(taker, 92000001); authenticate(maker, 92000002);
        const std::array<const char*, 6> suffixes{"server_first_send", "server_last_send", "subscriber_first", "subscriber_last", "private_first", "private_last"};
        struct Sample { std::string name; int run, index; UdpTimings times; };
        std::vector<Sample> raw;
        if (!verify) raw.reserve(cases.size() * samples * repetitions);
        std::uint64_t measured_announcements = 0;
        for (int run = 1; run <= repetitions; ++run) {
            if (run > 1) std::rotate(cases.begin(), cases.begin() + 3 % cases.size(), cases.end());
            for (const auto& c : cases) {
                for (int i = 0; i < warmup; ++i) iteration(c.buy, c.count);
                std::array<std::vector<std::int64_t>, 6> values;
                for (auto& v : values) v.reserve(samples);
                for (int i = 0; i < samples; ++i) {
                    const auto t = iteration(c.buy, c.count);
                    if (!verify) raw.push_back({c.name, run, i, t});
                    measured_announcements += c.count;
                    const std::array<std::int64_t, 6> times{t.server_first, t.server_last, t.subscriber_first, t.subscriber_last, t.private_first, t.private_last};
                    for (std::size_t j = 0; j < times.size(); ++j) values[j].push_back(times[j]);
                }
                if (!verify)
                    for (std::size_t j = 0; j < suffixes.size(); ++j)
                        report(csv, c.name + "_" + suffixes[j], run, values[j]);
            }
        }
        if (!verify) {
            const auto directory = std::filesystem::path(output).parent_path();
            std::ofstream samples_file(directory / "samples.csv");
            require(samples_file.good(), "Cannot open raw sample file");
            samples_file << "case,repetition,sample,server_first_ns,server_last_ns,subscriber_first_ns,subscriber_last_ns,private_first_ns,private_last_ns\n";
            for (const auto& row : raw) {
                const auto& t = row.times;
                samples_file << row.name << ',' << row.run << ',' << row.index << ','
                    << t.server_first << ',' << t.server_last << ',' << t.subscriber_first << ','
                    << t.subscriber_last << ',' << t.private_first << ',' << t.private_last << '\n';
            }
            samples_file.close();
            require(samples_file.good(), "Cannot write raw sample file");
            std::ofstream details(directory / "details.json");
            require(details.good(), "Cannot open details file");
            details << "{\n  \"udp_receive_buffer_bytes\": " << buffer.value()
                    << ",\n  \"measured_announcements\": " << measured_announcements
                    << ",\n  \"missing\": 0, \"duplicates\": 0, \"reordered\": 0, \"send_errors\": 0,"
                    << "\n  \"timestamp_reads_per_order\": \"handler entry plus first/last send callback\","
                    << "\n  \"server_execution\": \"instrumented source copy; dedicated io_context thread; same process as receiver\"\n}\n";
            details.close();
            require(details.good(), "Cannot write benchmark details");
        }
        std::cout << cases.size() << " UDP workloads passed; missing/duplicate/reordered/send-error counts=0\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "UDP benchmark failed: " << error.what() << '\n';
        return 1;
    }
}

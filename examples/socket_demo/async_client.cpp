#include <array>
#include <boost/asio.hpp>
#include <iostream>
#include <queue>
#include <string>
#include <thread>

using boost::asio::ip::tcp;
using Message = std::array<char, 256>;

boost::asio::io_context io;
tcp::socket sock(io);
Message read_buffer{};
std::queue<Message> outgoing;
bool connected = false;
bool stopped = false;
bool input_finished = false;
std::size_t replies_pending = 0;
int exit_status = 0;

void stop() {
    stopped = true;
    connected = false;
    boost::system::error_code ignored;
    sock.close(ignored);
}

void fail(boost::system::error_code error) {
    if (!stopped) {
        std::cerr << "Connection failed: " << error.message() << std::endl;
        exit_status = 1;
    }
    stop();
}

void write_next() {
    boost::asio::async_write(sock, boost::asio::buffer(outgoing.front()),
        [](boost::system::error_code error, std::size_t) {
            if (error) { fail(error); return; }
            outgoing.pop();
            if (!outgoing.empty()) write_next();
        });
}

// Called on the io thread, including when stdin is handled by another thread.
void send_msg(const Message& message) {
    if (stopped) return;
    outgoing.push(message);
    ++replies_pending;
    if (connected && outgoing.size() == 1) write_next();
}

void read_msg() {
    boost::asio::async_read(sock, boost::asio::buffer(read_buffer),
        [](boost::system::error_code error, std::size_t) {
            if (error) { fail(error); return; }
            std::size_t length = 0;
            while (length < read_buffer.size() && read_buffer[length] != '\0') ++length;
            std::cout << "Server replied: " << std::string(read_buffer.data(), length) << std::endl;
            if (replies_pending != 0) --replies_pending;
            if (input_finished && replies_pending == 0) stop();
            else read_msg();
        });
}

int main() {
    tcp::endpoint server(boost::asio::ip::make_address("127.0.0.1"), 9002);
    sock.async_connect(server, [](boost::system::error_code error) {
        if (error) { fail(error); return; }
        if (stopped) return;
        connected = true;
        std::cout << "Connected. Enter messages; end stdin to quit." << std::endl;
        read_msg();
        if (!outgoing.empty()) write_next();
    });

    // getline() blocks, so keep it on the main thread and run socket callbacks
    // on another. Only callbacks and posted functions access the network state.
    std::thread network_thread([] { io.run(); });
    std::string text;
    while (std::getline(std::cin, text)) {
        if (text.size() >= Message{}.size()) {
            std::cerr << "Use at most 255 bytes.\n";
            continue;
        }
        Message message{};
        text.copy(message.data(), text.size());
        boost::asio::post(io, [message] { send_msg(message); });
    }
    boost::asio::post(io, [] {
        input_finished = true;
        // This echo demo waits for all submitted replies before closing.
        if (replies_pending == 0) stop();
    });
    network_thread.join();
    return exit_status;
}

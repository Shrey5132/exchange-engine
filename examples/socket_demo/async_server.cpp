#include <array>
#include <boost/asio.hpp>
#include <iostream>
#include <queue>
#include <string>

using boost::asio::ip::tcp;
using Message = std::array<char, 256>;

boost::asio::io_context io;
tcp::socket sock(io);
Message read_buffer{};
std::queue<Message> outgoing;
bool stopped = false;

void stop() {
    stopped = true;
    boost::system::error_code ignored;
    sock.close(ignored);
}

void write_next() {
    boost::asio::async_write(sock, boost::asio::buffer(outgoing.front()),
        [](boost::system::error_code error, std::size_t) {
            if (error) { stop(); return; }
            outgoing.pop();
            if (!outgoing.empty()) write_next();
        });
}

void send_msg(const Message& message) {
    outgoing.push(message); // Own the bytes until the write callback runs.
    if (outgoing.size() == 1) write_next();
}

void read_msg() {
    boost::asio::async_read(sock, boost::asio::buffer(read_buffer),
        [](boost::system::error_code error, std::size_t) {
            if (stopped) return;
            if (error) {
                std::cout << "Connection ended: " << error.message() << std::endl;
                stop();
                return;
            }
            std::size_t length = 0;
            while (length < read_buffer.size() && read_buffer[length] != '\0') ++length;
            std::cout << "Client sent: " << std::string(read_buffer.data(), length) << std::endl;
            send_msg(read_buffer); // Copy before the next read reuses read_buffer.
            read_msg(); // Schedule the next read; this does not block or call its callback now.
        });
}

int main() {
    try {
        tcp::acceptor listener(io, tcp::endpoint(
            boost::asio::ip::make_address("127.0.0.1"), 9002));
        std::cout << "Waiting for one client on 127.0.0.1:9002..." << std::endl;
        listener.async_accept(sock, [](boost::system::error_code error) {
            if (error) {
                std::cerr << error.message() << '\n';
                return;
            }
            std::cout << "Client connected." << std::endl;
            read_msg();
        });
        io.run(); // Runs accept/read/write callbacks on this thread.
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

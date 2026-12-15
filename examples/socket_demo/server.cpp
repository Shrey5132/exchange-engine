#include <array>
#include <boost/asio.hpp>
#include <iostream>
#include <string>

using boost::asio::ip::tcp;

boost::asio::io_context io;
tcp::socket sock(io);
constexpr std::size_t MSG_SIZE = 256;

// These two helpers intentionally match the client, keeping each file standalone.
void send_msg(const std::string& text) {
    if (text.size() >= MSG_SIZE)
        throw std::runtime_error("Message must be at most 255 bytes");

    std::array<char, MSG_SIZE> message{};
    text.copy(message.data(), text.size());
    boost::asio::write(sock, boost::asio::buffer(message));
}

std::string read_msg() {
    std::array<char, MSG_SIZE> message{};
    boost::asio::read(sock, boost::asio::buffer(message));
    std::size_t length = 0;
    while (length < MSG_SIZE && message[length] != '\0')
        ++length;
    return std::string(message.data(), length);
}

int main() {
    try {
        tcp::acceptor listener(io, tcp::endpoint(
            boost::asio::ip::make_address("127.0.0.1"), 9002));
        std::cout << "Waiting for one client on 127.0.0.1:9002..." << std::endl;
        listener.accept(sock);
        std::cout << "Client connected." << std::endl;

        while (true) {
            std::string message = read_msg();
            std::cout << "Client sent: " << message << std::endl;
            send_msg(message); // Echo the same message back.
        }
    } catch (const boost::system::system_error& error) {
        if (error.code() == boost::asio::error::eof) {
            std::cout << "Client disconnected.\n";
            return 0;
        }
        std::cerr << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

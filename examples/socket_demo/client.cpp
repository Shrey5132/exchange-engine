#include <array>
#include <boost/asio.hpp>
#include <iostream>
#include <string>

using boost::asio::ip::tcp;

boost::asio::io_context io;
tcp::socket sock(io);
constexpr std::size_t MSG_SIZE = 256;

void send_msg(const std::string& text) {
    if (text.size() >= MSG_SIZE)
        throw std::runtime_error("Message must be at most 255 bytes");

    std::array<char, MSG_SIZE> message{}; // All bytes initially zero.
    text.copy(message.data(), text.size());
    boost::asio::write(sock, boost::asio::buffer(message));
}

std::string read_msg() {
    std::array<char, MSG_SIZE> message{};
    boost::asio::read(sock, boost::asio::buffer(message));

    // Read only the text before the first zero byte, if there is one.
    std::size_t length = 0;
    while (length < MSG_SIZE && message[length] != '\0')
        ++length;
    return std::string(message.data(), length);
}

int main() {
    try {
        tcp::endpoint server(boost::asio::ip::make_address("127.0.0.1"), 9002);
        sock.connect(server);
        std::cout << "Connected. Enter a message, or use Ctrl+D (Windows: Ctrl+Z, Enter) to quit.\n";

        std::string message;
        while (std::getline(std::cin, message)) {
            if (message.size() >= MSG_SIZE) {
                std::cout << "Use at most 255 bytes.\n";
                continue;
            }
            send_msg(message);
            std::cout << "Server replied: " << read_msg() << std::endl;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

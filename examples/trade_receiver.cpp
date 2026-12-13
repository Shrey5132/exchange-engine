// Run multiple copies to see each subscriber receive the same public trades.
#include <array>
#include <boost/asio.hpp>
#include <cstdint>
#include <cstring>
#include <iostream>

using boost::asio::ip::udp;

int main(int argc, char* argv[]) {
    if (argc > 2) {
        std::cerr << "Usage: trade_receiver [local_interface_ipv4]\n";
        return 1;
    }
    try {
        auto group = boost::asio::ip::make_address_v4("239.255.0.1");
        auto local_interface = boost::asio::ip::make_address_v4(
            argc == 2 ? argv[1] : "127.0.0.1");
        boost::asio::io_context io;
        udp::socket socket(io, udp::v4());
        // Set before bind so independent listeners can share the feed's port.
        socket.set_option(udp::socket::reuse_address(true));
        socket.bind(udp::endpoint(udp::v4(), 9001));
        socket.set_option(boost::asio::ip::multicast::join_group(group, local_interface));
        std::cout << "Listening on " << group << ":9001 via " << local_interface << std::endl;

        bool received_trade = false;
        std::uint32_t expected_sequence = 0;
        while (true) {
            // One spare byte lets us reject oversized datagrams as well as short ones.
            std::array<std::uint8_t, 17> message{};
            udp::endpoint sender;
            boost::system::error_code error;
            std::size_t size = socket.receive_from(boost::asio::buffer(message), sender, 0, error);
            if (error == boost::asio::error::message_size)
                continue;
            if (error)
                throw boost::system::system_error(error);
            if (size != 16 || message[0] != 0)
                continue;

            // Same native-endian field layout as server.cpp; no account IDs are public.
            std::uint32_t sequence, price, quantity;
            std::memcpy(&sequence, message.data() + 4, 4);
            std::memcpy(&price, message.data() + 8, 4);
            std::memcpy(&quantity, message.data() + 12, 4);
            if (received_trade && sequence != expected_sequence)
                std::cout << "Sequence discontinuity: expected " << expected_sequence
                          << ", received " << sequence << std::endl;
            received_trade = true;
            expected_sequence = sequence + 1;
            std::cout << "Trade " << sequence << ": price=" << price
                      << " cents quantity=" << quantity << std::endl;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

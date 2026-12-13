/*
improvements to test:
    - TCP read buffer increase size (via some option)
    - TCP acting as a buffer vs SPSC queue + engine thread
    - batch read and writes
    - std::queue vs boost::circular_buffer for write_buffers
    - std::unordered_map vs absl::flat_hash_map for user_id_to_account_idx
    - std::unordered_map vs absl::flat_hash_map for order_id_to_idx
    - ensure no hot path memory allocations (stuff like queue, unordered_map and socket may be causing)
    - packing structs
    - one hash map for all price levels vs one hash map for each and every price level 
    (one overall hash map is probably better since orders are not distributed evenly among price levels, 
    and instead are concentrated around a few competitive price points, 
    so the benefit from multiple hash maps is likely very small and the downside of higher memory usage outweighs it)
*/

/*
features left to add:
    - client side abstractions for trading bots
    - terminal commands for users
    - relaying trades and other stock info via udp
    - support for other order types like market orders
    - not sure if the current in-memory approach is what i want so maybe database for accounts
*/

#include <algorithm>
#include <array>
#include <bit>
#include <boost/asio.hpp>
#include <boost/circular_buffer.hpp>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <queue>
#include <unordered_map>
#include <vector>

constexpr const char* IP_ADDRESS = "127.0.0.1";
constexpr std::uint32_t PORT = 9000;
constexpr const char* ANNOUNCE_IP_ADDRESS = "239.255.0.1";
constexpr std::uint32_t ANNOUNCE_PORT = 9001;
// use loopback for local bots, select this machine's LAN IPv4 address for a LAN feed
constexpr const char* ANNOUNCE_INTERFACE = "127.0.0.1";

constexpr std::uint32_t NULL_IDX = UINT32_MAX;

constexpr std::uint32_t MAX_ACCOUNTS = 10000;
constexpr std::uint32_t MAX_SESSIONS = 1000;
constexpr std::uint32_t MAX_BUY_ORDERS = 100000;
constexpr std::uint32_t MAX_SELL_ORDERS = 100000;

// largest allowed value of these constants (given the current architecture) = 64^3 = 262144
constexpr std::uint32_t MAX_BUY_PRICE_LEVELS = 100000; 
constexpr std::uint32_t MAX_SELL_PRICE_LEVELS = 100000;

constexpr std::uint32_t L1_BUY_BITMAP_SIZE = (MAX_BUY_PRICE_LEVELS + 63) / 64;
constexpr std::uint32_t L1_SELL_BITMAP_SIZE = (MAX_SELL_PRICE_LEVELS + 63) / 64;
constexpr std::uint32_t L2_BUY_BITMAP_SIZE = (L1_BUY_BITMAP_SIZE + 63) / 64;
constexpr std::uint32_t L2_SELL_BITMAP_SIZE = (L1_SELL_BITMAP_SIZE + 63) / 64;

constexpr std::uint32_t MSG_SIZE = 16;
constexpr std::uint32_t MAX_WRITE_BUFFERS = 100;
constexpr std::uint32_t MAX_ANNOUNCE_BUFFERS = 1000;

using Message = std::array<std::uint8_t, MSG_SIZE>;

// implies "command led to some meaningful changes"
// guarantees the end of execution of the command
constexpr std::uint8_t SUCCESS_CODE = 0x00;
constexpr Message SUCCESS = {
    SUCCESS_CODE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

// implies "command led to no meaningful changes" (it may still change garbage data)
// guarantees the end of execution of the command
constexpr std::uint8_t FAILURE_CODE = 0x01;
constexpr Message FAILURE = {
    FAILURE_CODE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

// guarantees the end of execution of the command
constexpr std::uint8_t SERVER_ERROR_CODE = 0x02;
constexpr Message SERVER_ERROR = {
    SERVER_ERROR_CODE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

constexpr std::uint8_t REJECT_BUY_CODE = 0x03;
constexpr std::uint8_t REJECT_SELL_CODE = 0x04;

constexpr std::uint8_t FILL_BUY_CODE = 0x05;
Message FILL_BUY_TEMPLATE = {
    FILL_BUY_CODE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

constexpr std::uint8_t FILL_SELL_CODE = 0x06;
Message FILL_SELL_TEMPLATE = {
    FILL_SELL_CODE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

constexpr std::uint8_t BUY_ORDER_IN_BOOK_CODE = 0x07;
constexpr std::uint8_t SELL_ORDER_IN_BOOK_CODE = 0x08;

constexpr std::uint8_t CANCEL_BUY_FAILURE_CODE = 0x09;
constexpr std::uint8_t CANCEL_BUY_SUCCESS_CODE = 0x0A;
constexpr std::uint8_t CANCEL_SELL_FAILURE_CODE = 0x0B;
constexpr std::uint8_t CANCEL_SELL_SUCCESS_CODE = 0x0C;

Message TRADE_TEMPLATE = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

boost::asio::io_context io;
boost::asio::ip::tcp::acceptor acceptor(io, 
        boost::asio::ip::tcp::endpoint(
            boost::asio::ip::make_address(IP_ADDRESS), PORT));
using TCPSocket = boost::asio::ip::tcp::socket;

boost::asio::ip::udp::socket announce_socket(io, boost::asio::ip::udp::v4());
boost::asio::ip::udp::endpoint announce_destination(
    boost::asio::ip::make_address(ANNOUNCE_IP_ADDRESS), ANNOUNCE_PORT);
boost::circular_buffer<Message> announce_buffers(MAX_ANNOUNCE_BUFFERS);

std::uint32_t trade_msg_id = 0;

struct Account {
    std::uint64_t user_id;
    std::uint64_t password = 0;
    std::uint64_t balance = 0;
    std::uint64_t shares = 0;
    std::uint32_t session_idx = NULL_IDX;
};
std::array<Account, MAX_ACCOUNTS> accounts;
std::uint32_t accounts_size = 0;
std::unordered_map<uint64_t, std::uint32_t> user_id_to_account_idx;

struct ClientSession {
    TCPSocket sock = TCPSocket(io);
    Message read_buffer;
    std::queue<Message> write_buffers;
    bool active = false;
    std::uint32_t pending = 0; // the number of pending callbacks in the session
    std::uint32_t account_idx = NULL_IDX;
};
std::array<ClientSession, MAX_SESSIONS> sessions;
std::vector<std::uint32_t> free_session_slots;

struct OrderNode {
    std::uint32_t prev;
    std::uint32_t next;
    std::uint32_t account_idx;
    std::uint32_t request_id;
    std::uint32_t price;
    std::uint32_t quantity;
};
struct OrderLinkedList {
    std::uint32_t head_idx = NULL_IDX;
    std::uint32_t tail_idx;
};
std::array<OrderNode, MAX_BUY_ORDERS> buy_orders;
std::array<OrderNode, MAX_SELL_ORDERS> sell_orders;
std::vector<std::uint32_t> free_buy_order_slots;
std::vector<std::uint32_t> free_sell_order_slots;
std::array<OrderLinkedList, MAX_BUY_PRICE_LEVELS> buy_price_level_to_order_ll;
std::array<OrderLinkedList, MAX_SELL_PRICE_LEVELS> sell_price_level_to_order_ll;
std::array<std::uint64_t, L1_BUY_BITMAP_SIZE> L1_BUY_BITMAP;
std::array<std::uint64_t, L1_SELL_BITMAP_SIZE> L1_SELL_BITMAP;
std::array<std::uint64_t, L2_BUY_BITMAP_SIZE> L2_BUY_BITMAP;
std::array<std::uint64_t, L2_SELL_BITMAP_SIZE> L2_SELL_BITMAP;
std::uint64_t L3_BUY_BITMAP = 0;
std::uint64_t L3_SELL_BITMAP = 0;
std::unordered_map<std::uint64_t, std::uint32_t> buy_order_id_to_idx;
std::unordered_map<std::uint64_t, std::uint32_t> sell_order_id_to_idx;

void accept_clients_loop();
void open_session(std::uint32_t session_idx, TCPSocket sock);
void read_msg_loop(std::uint32_t session_idx);
void write_msg(std::uint32_t session_idx, const Message& msg);
void write_msg_loop(std::uint32_t session_idx);
void close_session(std::uint32_t session_idx);
void release_session(std::uint32_t session_idx);
void announce_msg(const Message& msg);
void announce_msg_loop();

void handle_msg(std::uint32_t session_idx, Message& msg);
void handle_open_account_msg(std::uint32_t session_idx, Message &msg);
void handle_login_msg(std::uint32_t session_idx, Message &msg);
void handle_logout_msg(std::uint32_t session_idx, Message &msg);
void handle_close_session_msg(std::uint32_t session_idx, Message &msg);
void handle_deposit_cash_msg(std::uint32_t session_idx, Message &msg);
void handle_deposit_shares_msg(std::uint32_t session_idx, Message &msg);

void handle_buy_msg(std::uint32_t session_idx, Message &msg);
std::uint32_t get_best_ask();
void set_bids_bit(std::uint32_t price);
void clear_asks_bit(std::uint32_t price);

void handle_sell_msg(std::uint32_t session_idx, Message &msg);
std::uint32_t get_best_bid();
void set_asks_bit(std::uint32_t price);
void clear_bids_bit(std::uint32_t price);

void handle_cancel_buy_msg(std::uint32_t session_idx, Message &msg);
void handle_cancel_sell_msg(std::uint32_t session_idx, Message &msg);

constexpr std::array handlers = {
    handle_open_account_msg, handle_login_msg, handle_logout_msg, handle_close_session_msg, 
    handle_deposit_cash_msg, handle_deposit_shares_msg, 
    handle_buy_msg, handle_sell_msg, handle_cancel_buy_msg, handle_cancel_sell_msg
};

void accept_clients_loop() {
    acceptor.async_accept(
        [](boost::system::error_code ec, TCPSocket sock) {
            if (ec) {
                if (ec != boost::asio::error::operation_aborted && acceptor.is_open())
                    accept_clients_loop();
                return;
            }
            if (free_session_slots.empty()) {
                std::cout << "server at max session capacity";
            } else {
                std::uint32_t session_idx = free_session_slots.back();
                free_session_slots.pop_back();
                open_session(session_idx, std::move(sock));
            }
            accept_clients_loop();
        });
}

void open_session(std::uint32_t session_idx, TCPSocket sock) {
    ClientSession &s = sessions[session_idx];
    s.sock = std::move(sock);
    s.active = true;
    read_msg_loop(session_idx);
}

void read_msg_loop(std::uint32_t session_idx) {
    ClientSession &s = sessions[session_idx];
    ++s.pending;
    boost::asio::async_read(s.sock, boost::asio::buffer(s.read_buffer),
        [session_idx](boost::system::error_code ec, std::uint32_t) {
            ClientSession& s = sessions[session_idx];
            --s.pending;
            if (!s.active) {
                if (s.pending == 0) release_session(session_idx);
                return;
            }
            if (ec) { 
                close_session(session_idx); 
                return; 
            }
            handle_msg(session_idx, s.read_buffer);
            if (s.active) 
                read_msg_loop(session_idx);
        });
}

void write_msg(std::uint32_t session_idx, const Message& msg) {
    ClientSession &s = sessions[session_idx];
    if (!s.active) 
        return;
    if (s.write_buffers.size() == MAX_WRITE_BUFFERS) {
        close_session(session_idx);
        return;
    }
    s.write_buffers.push(msg);
    if (s.write_buffers.size() == 1) 
        write_msg_loop(session_idx);
}

void write_msg_loop(std::uint32_t session_idx) {
    ClientSession &s = sessions[session_idx];
    ++s.pending;
    boost::asio::async_write(s.sock, boost::asio::buffer(s.write_buffers.front()),
        [session_idx](boost::system::error_code ec, std::uint32_t) {
            ClientSession& s = sessions[session_idx];
            --s.pending;
            if (!s.active) {
                if (s.pending == 0) release_session(session_idx);
                return;
            }
            if (ec) { 
                close_session(session_idx); 
                return; 
            }
            s.write_buffers.pop();
            if (!s.write_buffers.empty()) 
                write_msg_loop(session_idx);
        });
}

void close_session(std::uint32_t session_idx) {
    ClientSession& s = sessions[session_idx];
    if (!s.active) 
        return;
    s.active = false;
    if (s.account_idx != NULL_IDX) {
        accounts[s.account_idx].session_idx = NULL_IDX;
        s.account_idx = NULL_IDX;
    }
    boost::system::error_code ignored;
    s.sock.shutdown(TCPSocket::shutdown_both, ignored);
    s.sock.close(ignored);
    if (s.pending == 0) 
        release_session(session_idx);
}

void release_session(std::uint32_t session_idx) {
    sessions[session_idx].write_buffers = std::queue<Message>();
    free_session_slots.push_back(session_idx);
}

void announce_msg(const Message& msg) {
    // drop new announcements when full
    if (announce_buffers.full())
        return;
    announce_buffers.push_back(msg);
    if (announce_buffers.size() == 1)
        announce_msg_loop();
}

void announce_msg_loop() {
    announce_socket.async_send_to(
        boost::asio::buffer(announce_buffers.front()), announce_destination,
        [](boost::system::error_code ec, std::size_t) {
            if (ec)
                std::cout << "announcement failed: " << ec.message();
            announce_buffers.pop_front();
            if (!announce_buffers.empty())
                announce_msg_loop();
        });
}

void handle_msg(std::uint32_t session_idx, Message& msg) {
    std::uint8_t code = msg[0];
    if (code >= handlers.size()) {
        write_msg(session_idx, FAILURE);
        return;
    }
    handlers[code](session_idx, msg);        
}

void handle_open_account_msg(std::uint32_t session_idx, Message& msg) {
    if (accounts_size == MAX_ACCOUNTS) {
        std::cout << "server at max account capacity";
        write_msg(session_idx, SERVER_ERROR);
        return;
    }
    Account &a = accounts[accounts_size];
    std::memcpy(&(a.user_id), msg.data() + 8, 8);
    if (!user_id_to_account_idx.try_emplace(a.user_id, accounts_size).second) {
        write_msg(session_idx, FAILURE);
        return;
    }
    ++accounts_size;
    std::memcpy(&(a.password), msg.data() + 1, 7);
    write_msg(session_idx, SUCCESS);
}

void handle_login_msg(std::uint32_t session_idx, Message& msg) {
    ClientSession &s = sessions[session_idx];
    if (s.account_idx != NULL_IDX) {
        write_msg(session_idx, FAILURE);
        return;
    }

    std::uint64_t user_id;
    std::uint64_t password = 0;
    std::memcpy(&user_id, msg.data() + 8, 8);
    std::memcpy(&password, msg.data() + 1, 7);
    
    auto entry = user_id_to_account_idx.find(user_id);
    if (entry == user_id_to_account_idx.end() ||
        accounts[entry->second].password != password ||
        accounts[entry->second].session_idx != NULL_IDX) {
        write_msg(session_idx, FAILURE);
        return;
    }

    s.account_idx = entry->second;
    accounts[entry->second].session_idx = session_idx;
    write_msg(session_idx, SUCCESS);
}

void handle_logout_msg(std::uint32_t session_idx, Message&) {
    ClientSession &s = sessions[session_idx];
    if (s.account_idx == NULL_IDX) {
        write_msg(session_idx, FAILURE);
        return;
    }
    accounts[s.account_idx].session_idx = NULL_IDX;
    s.account_idx = NULL_IDX;
    write_msg(session_idx, SUCCESS);
}

void handle_close_session_msg(std::uint32_t session_idx, Message&) {
    close_session(session_idx);
}

void handle_deposit_cash_msg(std::uint32_t session_idx, Message& msg) {
    ClientSession& s = sessions[session_idx];
    if (s.account_idx == NULL_IDX) {
        write_msg(session_idx, FAILURE);
        return;
    }
    std::uint64_t amount;
    std::memcpy(&amount, msg.data() + 8, 8);
    if (amount == 0) {
        write_msg(session_idx, FAILURE);
        return;
    }
    accounts[s.account_idx].balance += amount;
    write_msg(session_idx, SUCCESS);
}

void handle_deposit_shares_msg(std::uint32_t session_idx, Message& msg) {
    ClientSession& s = sessions[session_idx];
    if (s.account_idx == NULL_IDX) {
        write_msg(session_idx, FAILURE);
        return;
    }
    std::uint64_t amount;
    std::memcpy(&amount, msg.data() + 8, 8);
    if (amount == 0) {
        write_msg(session_idx, FAILURE);
        return;
    }
    accounts[s.account_idx].shares += amount;
    write_msg(session_idx, SUCCESS);
}

void handle_buy_msg(std::uint32_t session_idx, Message& msg) {
    // initial checks + data copying
    // if no slots are free, reject the order even if it doesn't end up on the orderbook
    if (free_buy_order_slots.empty()) {
        std::cout << "server at max buy order capacity";
        msg[0] = SERVER_ERROR_CODE;
        write_msg(session_idx, msg);
        return;
    }

    ClientSession &s = sessions[session_idx];

    if (s.account_idx == NULL_IDX) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::uint32_t order_idx = free_buy_order_slots.back();
    OrderNode &o = buy_orders[order_idx];

    std::memcpy(&o.price, msg.data() + 8, 4);
    if (o.price == 0 || o.price >= MAX_BUY_PRICE_LEVELS) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::memcpy(&o.quantity, msg.data() + 12, 4);
    if (o.quantity == 0) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }    

    Account &buyer = accounts[s.account_idx];
    std::uint64_t cost = static_cast<std::uint64_t>(o.price) * o.quantity;
    if (buyer.balance < cost) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }
    
    std::memcpy(&o.request_id, msg.data() + 4, 4);
    std::uint64_t order_id = (static_cast<std::uint64_t>(s.account_idx) << 32) | o.request_id;
    if (buy_order_id_to_idx.contains(order_id)) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    o.account_idx = s.account_idx;
    buyer.balance -= cost;

    // match
    while (true) {
        if (L3_SELL_BITMAP == 0)
            break;
        std::uint32_t best_ask = get_best_ask();
        if (best_ask > o.price)
            break;

        OrderLinkedList &rest_o_ll = sell_price_level_to_order_ll[best_ask];
        OrderNode &rest_o = sell_orders[rest_o_ll.head_idx];
        Account &seller = accounts[rest_o.account_idx];

        // self trade prevention policy: reject the remaining quantity
        if (o.account_idx == rest_o.account_idx) {
            buyer.balance += static_cast<std::uint64_t>(o.price) * o.quantity;
            msg[0] = REJECT_BUY_CODE;
            std::memcpy(msg.data() + 8, &o.price, 4);
            std::memcpy(msg.data() + 12, &o.quantity, 4);
            write_msg(session_idx, msg);
            return;
        }

        std::uint32_t fill_quantity = std::min(o.quantity, rest_o.quantity);
        o.quantity -= fill_quantity;
        rest_o.quantity -= fill_quantity;
        buyer.balance += static_cast<std::uint64_t>(o.price - best_ask) * fill_quantity;
        buyer.shares += fill_quantity;
        seller.balance += static_cast<std::uint64_t>(best_ask) * fill_quantity;

        msg[0] = FILL_BUY_CODE;
        std::memcpy(msg.data() + 8, &best_ask, 4);
        std::memcpy(msg.data() + 12, &fill_quantity, 4);
        write_msg(session_idx, msg);

        if (seller.session_idx != NULL_IDX) {
            std::memcpy(FILL_SELL_TEMPLATE.data() + 4, &rest_o.request_id, 4);
            std::memcpy(FILL_SELL_TEMPLATE.data() + 8, &best_ask, 4);
            std::memcpy(FILL_SELL_TEMPLATE.data() + 12, &fill_quantity, 4);
            write_msg(seller.session_idx, FILL_SELL_TEMPLATE);
        }

        // announce trade
        std::memcpy(TRADE_TEMPLATE.data() + 4, &trade_msg_id, 4);
        ++trade_msg_id;
        std::memcpy(TRADE_TEMPLATE.data() + 8, &best_ask, 4);
        std::memcpy(TRADE_TEMPLATE.data() + 12, &fill_quantity, 4);
        announce_msg(TRADE_TEMPLATE);

        if (rest_o.quantity == 0) {
            std::uint32_t rest_o_idx = rest_o_ll.head_idx;
            if (rest_o_ll.head_idx == rest_o_ll.tail_idx) {
                rest_o_ll.head_idx = NULL_IDX;
                clear_asks_bit(best_ask);
            } else {
                rest_o_ll.head_idx = rest_o.next;
            }
            std::uint64_t rest_o_id = (static_cast<std::uint64_t>(rest_o.account_idx) << 32) | rest_o.request_id;
            sell_order_id_to_idx.erase(rest_o_id);
            free_sell_order_slots.push_back(rest_o_idx);
        }

        if (o.quantity == 0)
            return;
    }

    // store
    free_buy_order_slots.pop_back();
    buy_order_id_to_idx.insert({order_id, order_idx});
    OrderLinkedList &order_ll = buy_price_level_to_order_ll[o.price];
    if (order_ll.head_idx == NULL_IDX) {
        order_ll.head_idx = order_idx;
        order_ll.tail_idx = order_idx;
        set_bids_bit(o.price);
    } else {
        o.prev = order_ll.tail_idx;
        buy_orders[o.prev].next = order_idx;
        order_ll.tail_idx = order_idx;
    }

    // write msg
    msg[0] = BUY_ORDER_IN_BOOK_CODE;
    std::memcpy(msg.data() + 8, &o.price, 4);
    std::memcpy(msg.data() + 12, &o.quantity, 4);
    write_msg(session_idx, msg);
}

std::uint32_t get_best_ask() {
    std::uint32_t l3 = std::countr_zero(L3_SELL_BITMAP);
    std::uint32_t l2 = l3 * 64 + std::countr_zero(L2_SELL_BITMAP[l3]);
    std::uint32_t l1 = l2 * 64 + std::countr_zero(L1_SELL_BITMAP[l2]);
    return l1;
}

void set_bids_bit(std::uint32_t price) {
    std::uint32_t l1_idx = price / 64;
    std::uint32_t l1_bit = price % 64;
    std::uint32_t l2_idx = l1_idx / 64;
    std::uint32_t l2_bit = l1_idx % 64;
    std::uint32_t l3_bit = l2_idx;

    L1_BUY_BITMAP[l1_idx] |= (1ULL << l1_bit);
    L2_BUY_BITMAP[l2_idx] |= (1ULL << l2_bit);
    L3_BUY_BITMAP |= (1ULL << l3_bit);
}

void clear_asks_bit(std::uint32_t price) {
    std::uint32_t l1_idx = price / 64;
    std::uint32_t l1_bit = price % 64;
    L1_SELL_BITMAP[l1_idx] &= ~(1ULL << l1_bit);

    if (L1_SELL_BITMAP[l1_idx] == 0) {
        std::uint32_t l2_idx = l1_idx / 64;
        std::uint32_t l2_bit = l1_idx % 64;
        L2_SELL_BITMAP[l2_idx] &= ~(1ULL << l2_bit);

        if (L2_SELL_BITMAP[l2_idx] == 0) {
            std::uint32_t l3_bit = l2_idx;
            L3_SELL_BITMAP &= ~(1ULL << l3_bit);
        }
    }
}

void handle_sell_msg(std::uint32_t session_idx, Message& msg) {
    // initial checks + data copying
    // if no slots are free, reject the order even if it doesn't end up on the orderbook
    if (free_sell_order_slots.empty()) {
        std::cout << "server at max sell order capacity";
        msg[0] = SERVER_ERROR_CODE;
        write_msg(session_idx, msg);
        return;
    }

    ClientSession &s = sessions[session_idx];

    if (s.account_idx == NULL_IDX) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::uint32_t order_idx = free_sell_order_slots.back();
    OrderNode &o = sell_orders[order_idx];

    std::memcpy(&o.price, msg.data() + 8, 4);
    if (o.price == 0 || o.price >= MAX_SELL_PRICE_LEVELS) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::memcpy(&o.quantity, msg.data() + 12, 4);
    if (o.quantity == 0) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    Account &seller = accounts[s.account_idx];
    if (seller.shares < o.quantity) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::memcpy(&o.request_id, msg.data() + 4, 4);
    std::uint64_t order_id = (static_cast<std::uint64_t>(s.account_idx) << 32) | o.request_id;
    if (sell_order_id_to_idx.contains(order_id)) {
        msg[0] = FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    o.account_idx = s.account_idx;
    seller.shares -= o.quantity;

    // match
    while (true) {
        if (L3_BUY_BITMAP == 0)
            break;
        std::uint32_t best_bid = get_best_bid();
        if (best_bid < o.price)
            break;

        OrderLinkedList &rest_o_ll = buy_price_level_to_order_ll[best_bid];
        OrderNode &rest_o = buy_orders[rest_o_ll.head_idx];
        Account &buyer = accounts[rest_o.account_idx];
        
        // self trade prevention policy: reject the remaining quantity
        if (o.account_idx == rest_o.account_idx) {
            seller.shares += o.quantity;
            msg[0] = REJECT_SELL_CODE;
            std::memcpy(msg.data() + 8, &o.price, 4);
            std::memcpy(msg.data() + 12, &o.quantity, 4);
            write_msg(session_idx, msg);
            return;
        }

        std::uint32_t fill_quantity = std::min(o.quantity, rest_o.quantity);
        o.quantity -= fill_quantity;
        rest_o.quantity -= fill_quantity;
        buyer.shares += fill_quantity;
        seller.balance += static_cast<std::uint64_t>(best_bid) * fill_quantity;

        msg[0] = FILL_SELL_CODE;
        std::memcpy(msg.data() + 8, &best_bid, 4);
        std::memcpy(msg.data() + 12, &fill_quantity, 4);
        write_msg(session_idx, msg);

        if (buyer.session_idx != NULL_IDX) {
            std::memcpy(FILL_BUY_TEMPLATE.data() + 4, &rest_o.request_id, 4);
            std::memcpy(FILL_BUY_TEMPLATE.data() + 8, &best_bid, 4);
            std::memcpy(FILL_BUY_TEMPLATE.data() + 12, &fill_quantity, 4);
            write_msg(buyer.session_idx, FILL_BUY_TEMPLATE);
        }

        // announce trade
        std::memcpy(TRADE_TEMPLATE.data() + 4, &trade_msg_id, 4);
        ++trade_msg_id;
        std::memcpy(TRADE_TEMPLATE.data() + 8, &best_bid, 4);
        std::memcpy(TRADE_TEMPLATE.data() + 12, &fill_quantity, 4);
        announce_msg(TRADE_TEMPLATE);

        if (rest_o.quantity == 0) {
            std::uint32_t rest_o_idx = rest_o_ll.head_idx;
            if (rest_o_ll.head_idx == rest_o_ll.tail_idx) {
                rest_o_ll.head_idx = NULL_IDX;
                clear_bids_bit(best_bid);
            } else {
                rest_o_ll.head_idx = rest_o.next;
            }   
            std::uint64_t rest_o_id = (static_cast<std::uint64_t>(rest_o.account_idx) << 32) | rest_o.request_id;
            buy_order_id_to_idx.erase(rest_o_id);
            free_buy_order_slots.push_back(rest_o_idx);
        }

        if (o.quantity == 0)
            return;
    }

    // store
    free_sell_order_slots.pop_back();
    sell_order_id_to_idx.insert({order_id, order_idx});
    OrderLinkedList &order_ll = sell_price_level_to_order_ll[o.price];
    if (order_ll.head_idx == NULL_IDX) {
        order_ll.head_idx = order_idx;
        order_ll.tail_idx = order_idx;
        set_asks_bit(o.price);
    } else {
        o.prev = order_ll.tail_idx;
        sell_orders[o.prev].next = order_idx;
        order_ll.tail_idx = order_idx;
    }

    // write msg
    msg[0] = SELL_ORDER_IN_BOOK_CODE;
    std::memcpy(msg.data() + 8, &o.price, 4);
    std::memcpy(msg.data() + 12, &o.quantity, 4);
    write_msg(session_idx, msg);
}

std::uint32_t get_best_bid() {
    std::uint32_t l3 = 63 - std::countl_zero(L3_BUY_BITMAP);
    std::uint32_t l2 = l3 * 64 + 63 - std::countl_zero(L2_BUY_BITMAP[l3]);
    std::uint32_t l1 = l2 * 64 + 63 - std::countl_zero(L1_BUY_BITMAP[l2]);
    return l1;
}

void set_asks_bit(std::uint32_t price) {
    std::uint32_t l1_idx = price / 64;
    std::uint32_t l1_bit = price % 64;
    std::uint32_t l2_idx = l1_idx / 64;
    std::uint32_t l2_bit = l1_idx % 64;
    std::uint32_t l3_bit = l2_idx;

    L1_SELL_BITMAP[l1_idx] |= (1ULL << l1_bit);
    L2_SELL_BITMAP[l2_idx] |= (1ULL << l2_bit);
    L3_SELL_BITMAP |= (1ULL << l3_bit);
}

void clear_bids_bit(std::uint32_t price) {
    std::uint32_t l1_idx = price / 64;
    std::uint32_t l1_bit = price % 64;
    L1_BUY_BITMAP[l1_idx] &= ~(1ULL << l1_bit);

    if (L1_BUY_BITMAP[l1_idx] == 0) {
        std::uint32_t l2_idx = l1_idx / 64;
        std::uint32_t l2_bit = l1_idx % 64;
        L2_BUY_BITMAP[l2_idx] &= ~(1ULL << l2_bit);

        if (L2_BUY_BITMAP[l2_idx] == 0) {
            std::uint32_t l3_bit = l2_idx;
            L3_BUY_BITMAP &= ~(1ULL << l3_bit);
        }
    }
}

void handle_cancel_buy_msg(std::uint32_t session_idx, Message& msg) {
    ClientSession &s = sessions[session_idx];
    if (s.account_idx == NULL_IDX) {
        msg[0] = CANCEL_BUY_FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::uint32_t request_id;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::uint64_t order_id = (static_cast<std::uint64_t>(s.account_idx) << 32) | request_id;
    auto entry = buy_order_id_to_idx.find(order_id);
    if (entry == buy_order_id_to_idx.end()) {
        msg[0] = CANCEL_BUY_FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::uint32_t order_idx = entry->second;
    OrderNode &o = buy_orders[order_idx];
    OrderLinkedList &order_ll = buy_price_level_to_order_ll[o.price];

    if (order_idx == order_ll.head_idx && order_idx == order_ll.tail_idx) {
        order_ll.head_idx = NULL_IDX;
        clear_bids_bit(o.price);
    } else if (order_idx == order_ll.head_idx) {
        order_ll.head_idx = o.next;
    } else if (order_idx == order_ll.tail_idx) {
        order_ll.tail_idx = o.prev;
    } else {
        buy_orders[o.prev].next = o.next;
        buy_orders[o.next].prev = o.prev;
    }

    accounts[s.account_idx].balance += static_cast<std::uint64_t>(o.price) * o.quantity;
    buy_order_id_to_idx.erase(entry);
    msg[0] = CANCEL_BUY_SUCCESS_CODE;
    std::memcpy(msg.data() + 8, &o.price, 4);
    std::memcpy(msg.data() + 12, &o.quantity, 4);
    free_buy_order_slots.push_back(order_idx);
    write_msg(session_idx, msg);
}

void handle_cancel_sell_msg(std::uint32_t session_idx, Message& msg) {
    ClientSession &s = sessions[session_idx];
    if (s.account_idx == NULL_IDX) {
        msg[0] = CANCEL_SELL_FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::uint32_t request_id;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::uint64_t order_id = (static_cast<std::uint64_t>(s.account_idx) << 32) | request_id;
    auto entry = sell_order_id_to_idx.find(order_id);
    if (entry == sell_order_id_to_idx.end()) {
        msg[0] = CANCEL_SELL_FAILURE_CODE;
        write_msg(session_idx, msg);
        return;
    }

    std::uint32_t order_idx = entry->second;
    OrderNode &o = sell_orders[order_idx];
    OrderLinkedList &order_ll = sell_price_level_to_order_ll[o.price];

    if (order_idx == order_ll.head_idx && order_idx == order_ll.tail_idx) {
        order_ll.head_idx = NULL_IDX;
        clear_asks_bit(o.price);
    } else if (order_idx == order_ll.head_idx) {
        order_ll.head_idx = o.next;
    } else if (order_idx == order_ll.tail_idx) {
        order_ll.tail_idx = o.prev;
    } else {
        sell_orders[o.prev].next = o.next;
        sell_orders[o.next].prev = o.prev;
    }

    accounts[s.account_idx].shares += o.quantity;
    sell_order_id_to_idx.erase(entry);
    msg[0] = CANCEL_SELL_SUCCESS_CODE;
    std::memcpy(msg.data() + 8, &o.price, 4);
    std::memcpy(msg.data() + 12, &o.quantity, 4);
    free_sell_order_slots.push_back(order_idx);
    write_msg(session_idx, msg);
}

int main() {
    announce_socket.set_option(boost::asio::ip::multicast::outbound_interface(
        boost::asio::ip::make_address_v4(ANNOUNCE_INTERFACE)));
    announce_socket.set_option(boost::asio::ip::multicast::enable_loopback(true));
    announce_socket.set_option(boost::asio::ip::multicast::hops(1));

    free_session_slots.reserve(MAX_SESSIONS);
    for (std::uint32_t i = 0; i < MAX_SESSIONS; ++i)
        free_session_slots.push_back(i);

    free_buy_order_slots.reserve(MAX_BUY_ORDERS);
    for (std::uint32_t i = 0; i < MAX_BUY_ORDERS; ++i)
        free_buy_order_slots.push_back(i);

    free_sell_order_slots.reserve(MAX_SELL_ORDERS);
    for (std::uint32_t i = 0; i < MAX_SELL_ORDERS; ++i)
        free_sell_order_slots.push_back(i);

    accept_clients_loop();
    io.run();
    return 0;
}

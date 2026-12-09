#pragma once

#define main original_server_main
#include "../server.cpp"
#undef main
#include <cassert>
#include <memory>

const std::uint32_t NONE = static_cast<std::uint32_t>(-1);
std::array<std::unique_ptr<TCPSocket>, MAX_SESSIONS> clients;

void flush() { io.restart(); io.run(); }
void reset() {
    for (std::uint32_t i=0; i<MAX_SESSIONS; ++i) {
        if (sessions[i].active) close_session(i);
        clients[i].reset();
    }
    flush();
    accounts.fill(Account{}); accounts_size=3;
    for (ClientSession& s:sessions) {
        s.active=false; s.pending=0; s.account_idx=NONE; s.write_buffers={};
    }
    buy_orders.fill(OrderNode{}); sell_orders.fill(OrderNode{});
    buy_price_level_to_order_ll.fill(OrderLinkedList{});
    sell_price_level_to_order_ll.fill(OrderLinkedList{});
    buy_order_id_to_idx.clear(); sell_order_id_to_idx.clear();
    L1_BUY_BITMAP.fill(0); L1_SELL_BITMAP.fill(0);
    L2_BUY_BITMAP.fill(0); L2_SELL_BITMAP.fill(0);
    L3_BUY_BITMAP=0; L3_SELL_BITMAP=0;
    free_session_slots.clear(); free_buy_order_slots.clear(); free_sell_order_slots.clear();
    for (std::uint32_t i=0;i<MAX_BUY_ORDERS;++i) free_buy_order_slots.push_back(i);
    for (std::uint32_t i=0;i<MAX_SELL_ORDERS;++i) free_sell_order_slots.push_back(i);
}
void connect_session(std::uint32_t i) {
    boost::asio::ip::tcp::acceptor listener(io,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"),0));
    clients[i]=std::make_unique<TCPSocket>(io);
    clients[i]->connect(listener.local_endpoint()); listener.accept(sessions[i].sock);
    sessions[i].active=true; sessions[i].account_idx=i; accounts[i].session_idx=i;
}
std::uint64_t id(std::uint32_t a,std::uint32_t r) {return (std::uint64_t(a)<<32)|r;}
Message order(std::uint8_t type,std::uint32_t req,std::uint32_t price,std::uint32_t qty) {
    Message m{};m[0]=type;
    std::memcpy(m.data()+4,&req,4);std::memcpy(m.data()+8,&price,4);std::memcpy(m.data()+12,&qty,4);
    return m;
}
void buy(std::uint32_t s,std::uint32_t r,std::uint32_t p,std::uint32_t q) {Message m=order(6,r,p,q);handle_buy_msg(s,m);}
void sell(std::uint32_t s,std::uint32_t r,std::uint32_t p,std::uint32_t q) {Message m=order(7,r,p,q);handle_sell_msg(s,m);}
Message receive(std::uint32_t i) {Message m;boost::asio::read(*clients[i],boost::asio::buffer(m));return m;}
std::uint32_t number(const Message& m,int p) {std::uint32_t n;std::memcpy(&n,m.data()+p,4);return n;}
void type(std::uint32_t s,std::uint8_t expected) {assert(receive(s)[0]==expected);}
void fill(std::uint32_t s,std::uint8_t kind,std::uint32_t r,std::uint32_t p,std::uint32_t q) {
    Message m=receive(s);assert(m[0]==kind && number(m,4)==r && number(m,8)==p && number(m,12)==q);
}

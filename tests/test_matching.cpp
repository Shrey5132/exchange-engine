#include "test_support.hpp"

int main() {
    reset();
    // Both bitmap directions, including every valid price and word/group boundaries.
    for(std::uint32_t p=1;p<MAX_BUY_PRICE_LEVELS;++p)set_bids_bit(p);
    for(std::uint32_t p=MAX_BUY_PRICE_LEVELS-1;p>0;--p) {
        assert(L3_BUY_BITMAP && get_best_bid()==p);clear_bids_bit(p);
    }
    assert(L3_BUY_BITMAP==0);
    for(auto w:L1_BUY_BITMAP)assert(w==0);for(auto w:L2_BUY_BITMAP)assert(w==0);
    for(std::uint32_t p=1;p<MAX_SELL_PRICE_LEVELS;++p)set_asks_bit(p);
    for(std::uint32_t p=1;p<MAX_SELL_PRICE_LEVELS;++p) {
        assert(L3_SELL_BITMAP && get_best_ask()==p);clear_asks_bit(p);
    }
    assert(L3_SELL_BITMAP==0);

    reset();for(int i=0;i<3;++i)connect_session(i);
    accounts[0].shares=10;accounts[1].balance=1000;accounts[2].balance=1000;
    buy(1,11,110,2);buy(2,22,110,3);buy(1,33,100,5);
    sell(0,1,90,6);
    assert(accounts[0].balance==650 && accounts[0].shares==4);
    assert(accounts[1].shares==3 && accounts[2].shares==3);
    assert(accounts[1].balance==280 && accounts[2].balance==670);
    assert(buy_order_id_to_idx.size()==1 && sell_order_id_to_idx.empty());
    auto rem=buy_order_id_to_idx.at(id(1,33));assert(buy_orders[rem].quantity==4);
    assert(get_best_bid()==100 && buy_price_level_to_order_ll[110].head_idx==NONE);
    assert(free_buy_order_slots.size()==MAX_BUY_ORDERS-1 && free_sell_order_slots.size()==MAX_SELL_ORDERS);
    flush();
    fill(0,6,1,110,2);fill(0,6,1,110,3);fill(0,6,1,100,1);
    type(1,7);type(1,7);fill(1,5,11,110,2);fill(1,5,33,100,1);
    type(2,7);fill(2,5,22,110,3);

    reset();connect_session(0);connect_session(1);
    accounts[0].shares=10;accounts[1].balance=1000;
    buy(1,1,110,2);sell(0,1,100,5);
    auto ask=sell_order_id_to_idx.at(id(0,1));
    assert(sell_orders[ask].quantity==3 && accounts[0].shares==5 && accounts[0].balance==220);
    assert(accounts[1].shares==2 && accounts[1].balance==780);
    assert(L3_BUY_BITMAP==0 && get_best_ask()==100);
    flush();fill(0,6,1,110,2);Message rested=receive(0);assert(rested[0]==8 && number(rested,4)==1 && number(rested,8)==100 && number(rested,12)==3);
    type(1,7);fill(1,5,1,110,2);

    reset();connect_session(0);connect_session(1);
    accounts[0].shares=10;accounts[1].balance=1000;
    buy(1,1,90,2);sell(0,1,100,3);
    assert(get_best_bid()==90 && get_best_ask()==100 && accounts[0].shares==7);
    assert(accounts[1].shares==0 && accounts[0].balance==0);

    // Sell self-trade prevention after a valid fill preserves its own resting bid.
    reset();connect_session(0);connect_session(2);
    accounts[0].shares=10;accounts[0].balance=1000;accounts[2].balance=1000;
    buy(0,1,100,5);buy(2,1,110,2);sell(0,2,90,5);
    assert(accounts[0].balance==720 && accounts[0].shares==8);
    assert(accounts[2].shares==2 && accounts[2].balance==780);
    assert(buy_orders[buy_order_id_to_idx.at(id(0,1))].quantity==5);
    assert(sell_order_id_to_idx.empty() && get_best_bid()==100);
    flush();type(0,7);fill(0,6,2,110,2);Message reject=receive(0);assert(reject[0]==4 && number(reject,4)==2 && number(reject,8)==90 && number(reject,12)==3);
    type(2,7);fill(2,5,1,110,2);

    // Buy mirror: price improvement + self-trade prevention and reserved shares.
    reset();connect_session(0);connect_session(1);
    accounts[0].shares=5;accounts[0].balance=1000;accounts[1].shares=2;
    sell(1,1,80,2);sell(0,1,90,5);buy(0,2,100,5);
    assert(accounts[0].balance==840 && accounts[0].shares==2);
    assert(accounts[1].balance==160 && accounts[1].shares==0);
    assert(sell_orders[sell_order_id_to_idx.at(id(0,1))].quantity==5 && buy_order_id_to_idx.empty());
    flush();type(0,8);fill(0,5,2,80,2);fill(0,3,2,100,3);type(1,8);fill(1,6,1,80,2);

    // Duplicate and invalid sells do not consume inventory, pool entries, or bids.
    reset();connect_session(0);connect_session(1);
    accounts[0].shares=10;accounts[1].balance=1000;
    sell(0,1,100,2);buy(1,1,99,1);
    auto free_count=free_sell_order_slots.size();
    sell(0,1,99,1);sell(0,2,0,1);sell(0,2,MAX_SELL_PRICE_LEVELS,1);sell(0,2,100,0);sell(0,2,100,9);
    assert(accounts[0].shares==8 && accounts[0].balance==0 && accounts[1].shares==0);
    assert(free_sell_order_slots.size()==free_count && sell_order_id_to_idx.size()==1);
    flush();type(0,8);for(int i=0;i<5;++i)assert(receive(0)[0]==FAILURE_CODE);type(1,7);

    reset();connect_session(0);accounts[0].session_idx=NONE;sessions[0].account_idx=NONE;
    sell(0,1,100,1);flush();assert(receive(0)[0]==FAILURE_CODE);
    reset();connect_session(0);connect_session(1);accounts[0].shares=10;accounts[1].balance=1000;
    buy(1,1,100,5);free_sell_order_slots.clear();sell(0,1,90,5);
    assert(accounts[0].shares==10 && buy_orders[buy_order_id_to_idx.at(id(1,1))].quantity==5);
    flush();assert(receive(0)[0]==SERVER_ERROR_CODE);type(1,7);

    // Reuse a removed head at a DIFFERENT price; its old next pointer must not survive.
    reset();connect_session(0);connect_session(1);accounts[0].shares=10;accounts[1].balance=1000;
    buy(1,1,100,1);buy(1,2,100,1);sell(0,1,100,1);buy(1,3,90,1);sell(0,2,90,2);
    assert(buy_order_id_to_idx.empty() && L3_BUY_BITMAP==0 && free_buy_order_slots.size()==MAX_BUY_ORDERS);
    assert(accounts[0].balance==290 && accounts[1].shares==3);
    reset();connect_session(0);connect_session(1);accounts[0].shares=10;accounts[1].balance=1000;
    sell(0,1,100,1);sell(0,2,100,1);buy(1,1,100,1);sell(0,3,110,1);buy(1,2,110,2);
    assert(sell_order_id_to_idx.empty() && L3_SELL_BITMAP==0 && free_sell_order_slots.size()==MAX_SELL_ORDERS);
    assert(accounts[0].balance==310 && accounts[1].balance==690 && accounts[1].shares==3);

    // Widen execution cash multiplication beyond 32 bits.
    reset();connect_session(0);connect_session(1);accounts[0].shares=100000;accounts[1].balance=1000000000000ULL;
    buy(1,1,99999,100000);sell(0,1,99998,100000);
    assert(accounts[0].balance==9999900000ULL && accounts[1].shares==100000);
    assert(accounts[1].balance==990000100000ULL);

    // An outgoing queue can close the incoming seller mid-match. Finish settlement
    // and still recognize its own resting bid after the session identity is cleared.
    reset();connect_session(0);connect_session(1);accounts[0].shares=200;
    accounts[0].balance=1000;accounts[1].balance=100000;
    buy(0,1,90,5);flush();type(0,7);
    for(std::uint32_t r=1;r<=120;++r) {
        buy(1,r,100,1);
        if(r%30==0) {flush();for(int i=0;i<30;++i)type(1,7);}
    }
    sell(0,2,90,123);
    assert(!sessions[0].active && accounts[0].session_idx==NONE);
    assert(accounts[0].shares==80 && accounts[0].balance==12550);
    assert(accounts[1].shares==120 && accounts[1].balance==88000);
    assert(buy_order_id_to_idx.size()==1 && buy_orders[buy_order_id_to_idx.at(id(0,1))].quantity==5);
    assert(sell_order_id_to_idx.empty() && get_best_bid()==90);
    reset();
    std::cout<<"Passed: two-sided FIFO matching, settlement/reservations, refunds, self-trade prevention, notifications, validation, capacity, slot reuse, 64-bit arithmetic, disconnect safety, and exhaustive bitmap traversal.\n";
}

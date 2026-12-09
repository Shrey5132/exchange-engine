#include "test_support.hpp"

int main() {
    for (bool sell_side : {false, true}) {
        reset();connect_session(0);connect_session(1);
        accounts[0].balance=10000;accounts[0].shares=20;
        accounts[1].balance=10000;accounts[1].shares=20;
        if (sell_side) {sell(0,123,100,7);buy(1,456,100,2);}
        else {buy(0,123,100,7);sell(1,456,100,2);}
        flush();receive(0);receive(0);receive(1);
        Message m=order(sell_side ? 9 : 8,123,0xdeadbeef,0xffffffff);
        m[1]=42;m[2]=43;m[3]=44;
        handle_msg(0,m);flush();
        Message expected=m;
        assert(m[0]==(sell_side ? CANCEL_SELL_SUCCESS_CODE : CANCEL_BUY_SUCCESS_CODE));
        assert(number(m,4)==123 && number(m,8)==100 && number(m,12)==5);
        assert(m[1]==42 && m[2]==43 && m[3]==44);
        assert(receive(0)==expected);
        assert(accounts[0].balance==(sell_side ? 10200 : 9800));
        assert(accounts[0].shares==(sell_side ? 18 : 22));
        assert(buy_order_id_to_idx.empty() && sell_order_id_to_idx.empty());
        for(bool logged_out : {false,true}) {
            if(logged_out) {sessions[0].account_idx=NONE;accounts[0].session_idx=NONE;}
            m=order(sell_side ? 9 : 8,123,11,12);m[1]=42;
            expected=m;expected[0]=sell_side ? CANCEL_SELL_FAILURE_CODE : CANCEL_BUY_FAILURE_CODE;
            handle_msg(0,m);flush();assert(m==expected && receive(0)==expected);
        }
    }
    reset();std::cout<<"Passed cancel reply codes, request preservation, partial cancellation details, refunds, repeated cancellation and logged-out failures.\n";
}

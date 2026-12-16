"""Simple account/order-book model used only by the randomized socket test.

The real server uses pools, linked lists and bitmaps. This model deliberately
uses dictionaries and sorts orders by price/time; it is easier to inspect.
Data classes below only store state. Free functions perform each operation,
following the same account / buy / sell / cancellation split as server.cpp.
"""

from collections import defaultdict
import test_network_support as network


class ModelAccount:
    def __init__(self, balance, shares):
        self.balance = balance
        self.shares = shares


class ModelOrder:
    def __init__(self, account_idx, request_id, price, quantity, arrival_number):
        self.account_idx = account_idx
        self.request_id = request_id
        self.price = price
        self.quantity = quantity
        self.arrival_number = arrival_number


class ModelState:
    def __init__(self, account_count):
        self.accounts = []
        for account_idx in range(account_count):
            self.accounts.append(ModelAccount(balance=1000000, shares=1000))
        self.buy_orders = {}  # (account_idx, request_id) -> ModelOrder
        self.sell_orders = {}
        self.next_arrival_number = 0


def ask_price_time_priority(order):
    return (order.price, order.arrival_number)


def bid_price_time_priority(order):
    return (-order.price, order.arrival_number)


def handle_buy_msg(state, buyer_idx, request_id, price, quantity):
    """Update expected state and return the replies each client should receive."""
    expected_replies = defaultdict(list)
    buyer = state.accounts[buyer_idx]
    order_key = (buyer_idx, request_id)
    cost = price * quantity

    # Validate before reserving any cash or changing resting orders.
    failure = None
    if price <= 0 or price >= 100000:
        failure = network.BUY_INVALID_PRICE_CODE
    elif quantity == 0:
        failure = network.BUY_INVALID_QUANTITY_CODE
    elif buyer.balance < cost:
        failure = network.BUY_INSUFFICIENT_FUNDS_CODE
    elif order_key in state.buy_orders:
        failure = network.BUY_INVALID_REQUEST_ID_CODE
    if failure is not None:
        expected_replies[buyer_idx].append(
            network.make_order_message(failure, request_id, price, quantity)
        )
        return expected_replies

    buyer.balance -= cost
    remaining_quantity = quantity
    resting_sells = sorted(state.sell_orders.values(), key=ask_price_time_priority)
    for resting_sell in resting_sells:
        if resting_sell.price > price:
            break
        if resting_sell.account_idx == buyer_idx:
            buyer.balance += price * remaining_quantity
            expected_replies[buyer_idx].append(
                network.make_order_message(
                    network.BUY_REJECTED_CODE, request_id, price, remaining_quantity
                )
            )
            return expected_replies

        seller_idx = resting_sell.account_idx
        seller = state.accounts[seller_idx]
        fill_quantity = min(remaining_quantity, resting_sell.quantity)
        execution_price = resting_sell.price
        remaining_quantity -= fill_quantity
        resting_sell.quantity -= fill_quantity
        buyer.balance += (price - execution_price) * fill_quantity
        buyer.shares += fill_quantity
        seller.balance += execution_price * fill_quantity

        expected_replies[buyer_idx].append(
            network.make_order_message(
                network.BUY_FILLED_CODE, request_id, execution_price, fill_quantity
            )
        )
        expected_replies[seller_idx].append(
            network.make_order_message(
                network.SELL_FILLED_CODE, resting_sell.request_id, execution_price, fill_quantity
            )
        )
        if resting_sell.quantity == 0:
            del state.sell_orders[(seller_idx, resting_sell.request_id)]
        if remaining_quantity == 0:
            return expected_replies

    state.next_arrival_number += 1
    state.buy_orders[order_key] = ModelOrder(
        buyer_idx, request_id, price, remaining_quantity, state.next_arrival_number
    )
    expected_replies[buyer_idx].append(
        network.make_order_message(
            network.BUY_STORED_CODE, request_id, price, remaining_quantity
        )
    )
    return expected_replies


def handle_sell_msg(state, seller_idx, request_id, price, quantity):
    expected_replies = defaultdict(list)
    seller = state.accounts[seller_idx]
    order_key = (seller_idx, request_id)

    failure = None
    if price <= 0 or price >= 100000:
        failure = network.SELL_INVALID_PRICE_CODE
    elif quantity == 0:
        failure = network.SELL_INVALID_QUANTITY_CODE
    elif seller.shares < quantity:
        failure = network.SELL_INSUFFICIENT_SHARES_CODE
    elif order_key in state.sell_orders:
        failure = network.SELL_INVALID_REQUEST_ID_CODE
    if failure is not None:
        expected_replies[seller_idx].append(
            network.make_order_message(failure, request_id, price, quantity)
        )
        return expected_replies

    seller.shares -= quantity
    remaining_quantity = quantity
    resting_buys = sorted(state.buy_orders.values(), key=bid_price_time_priority)
    for resting_buy in resting_buys:
        if resting_buy.price < price:
            break
        if resting_buy.account_idx == seller_idx:
            seller.shares += remaining_quantity
            expected_replies[seller_idx].append(
                network.make_order_message(
                    network.SELL_REJECTED_CODE, request_id, price, remaining_quantity
                )
            )
            return expected_replies

        buyer_idx = resting_buy.account_idx
        buyer = state.accounts[buyer_idx]
        fill_quantity = min(remaining_quantity, resting_buy.quantity)
        execution_price = resting_buy.price
        remaining_quantity -= fill_quantity
        resting_buy.quantity -= fill_quantity
        buyer.shares += fill_quantity
        seller.balance += execution_price * fill_quantity

        expected_replies[seller_idx].append(
            network.make_order_message(
                network.SELL_FILLED_CODE, request_id, execution_price, fill_quantity
            )
        )
        expected_replies[buyer_idx].append(
            network.make_order_message(
                network.BUY_FILLED_CODE, resting_buy.request_id, execution_price, fill_quantity
            )
        )
        if resting_buy.quantity == 0:
            del state.buy_orders[(buyer_idx, resting_buy.request_id)]
        if remaining_quantity == 0:
            return expected_replies

    state.next_arrival_number += 1
    state.sell_orders[order_key] = ModelOrder(
        seller_idx, request_id, price, remaining_quantity, state.next_arrival_number
    )
    expected_replies[seller_idx].append(
        network.make_order_message(
            network.SELL_STORED_CODE, request_id, price, remaining_quantity
        )
    )
    return expected_replies


def handle_cancel_buy_msg(state, account_idx, request_id):
    expected_replies = defaultdict(list)
    order_key = (account_idx, request_id)
    if order_key not in state.buy_orders:
        expected_replies[account_idx].append(
            network.make_order_message(network.CANCEL_BUY_INVALID_REQUEST_ID_FAILURE_CODE, request_id)
        )
        return expected_replies

    order = state.buy_orders.pop(order_key)
    state.accounts[account_idx].balance += order.price * order.quantity
    expected_replies[account_idx].append(
        network.make_order_message(
            network.CANCEL_BUY_SUCCESS_CODE, request_id, order.price, order.quantity
        )
    )
    return expected_replies


def handle_cancel_sell_msg(state, account_idx, request_id):
    expected_replies = defaultdict(list)
    order_key = (account_idx, request_id)
    if order_key not in state.sell_orders:
        expected_replies[account_idx].append(
            network.make_order_message(network.CANCEL_SELL_INVALID_REQUEST_ID_FAILURE_CODE, request_id)
        )
        return expected_replies

    order = state.sell_orders.pop(order_key)
    state.accounts[account_idx].shares += order.quantity
    expected_replies[account_idx].append(
        network.make_order_message(
            network.CANCEL_SELL_SUCCESS_CODE, request_id, order.price, order.quantity
        )
    )
    return expected_replies

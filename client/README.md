# Client transport

`client.hpp` is the complete header-only client: one global TCP session, one market-data socket, fixed 16-byte messages, and free functions. Include it in your strategy or terminal code; no client implementation file or library binary is needed. Boost.Asio and Boost.CircularBuffer headers are required, along with the platform thread/socket libraries. The optional `exchange_client` CMake interface target supplies those build settings and the include path.

## Current scope

Transport and request encoding are implemented. `handle_msg` routes reply codes 0–38 through the handler array. Codes are grouped by operation: account operations 1–14, buy 15–23, sell 24–32, cancel buy 33–35, and cancel sell 36–38; code 0 reports invalid commands. Each `_msg(Message&)` function decodes its payload and calls the corresponding editable handler without the `_msg` suffix. The header declares application event handlers but provides no default definitions. Define the declared handlers in your application, giving unused events empty bodies. `terminal.cpp` shows a complete example with printing handlers. Define application handlers in one source file; the header's helper functions and shared globals are inline, so including it in multiple source files does not create duplicate definitions.

The terminal and buy/cancel bot example use the current header-only API. The bot supplies its own event handlers, places one buy with an explicit ID and cancels any resting remainder. Register and fund its account beforehand.

## Connection and execution

The header starts no threads. Run `io.run()` for TCP callbacks and `market_io.run()` for market-data callbacks, with one thread per context.

Public functions use `asio::dispatch`: calls from their owning context execute immediately; calls from another thread, including before `run()` starts, queue the operation. Arguments are captured by value. TCP queue access and socket operations happen on the owning thread. There are no separate `post_` functions.

`open_session()` connects to the cached `server_endpoint` on the TCP context and starts reading replies. The connection attempt itself is synchronous. A failed connection leaves the session inactive. `close_session()` closes TCP and cancels pending operations; it does not close the market socket. Buffers remain alive until cancellation callbacks finish, and reopening is ignored while those callbacks are pending. If a context's `run()` has returned, call its `restart()` before running it again. Dispatch does not start or restart an event loop. `server_endpoint` initially uses `IP_ADDRESS:PORT`; configure it before starting the context when overriding the address or port. The terminal sets it from its command-line options.

## Writes and request helpers

`write_msg(msg)` captures a copy and dispatches to `io`, then copies the message into the bounded outgoing circular buffer. Only one asynchronous write runs at a time. A full queue or a write error closes TCP. Inactive sessions ignore writes. Local write completion does not confirm server acceptance.

```cpp
open_account(user_id, password);
login(user_id, password);
logout();
deposit_cash(cents);
deposit_shares(quantity);
buy(request_id, price_in_cents, quantity);
sell(request_id, price_in_cents, quantity);
cancel_buy(original_request_id);
cancel_sell(original_request_id);
```

Each helper constructs a local 16-byte message on the TCP context. The caller supplies buy/sell request IDs and uses the same ID when cancelling. The client does not allocate IDs or maintain an order map. Password encoding copies seven bytes from the supplied integer. Integer fields follow the server's native byte order; client and server must use the same byte order.

Buy/sell reply handlers receive `(request_id, price, quantity)`. Each failure reason has its own handler, such as `handle_buy_invalid_price` or `handle_sell_insufficient_shares`. Failed cancellation handlers receive only `request_id`; successful cancellations also receive price and remaining quantity. Registration/login handlers receive the numeric `user_id`, deposit handlers receive the 64-bit `amount`, and logout handlers take no arguments. `handle_invalid_command(Message&)` receives the raw echoed message. Password bytes are not passed to the decoded application handlers.

```cpp
void handle_buy_filled(std::uint32_t request_id,
                       std::uint32_t price,
                       std::uint32_t quantity);
void handle_cancel_buy_invalid_request_id_failure(std::uint32_t request_id);
void handle_login_success(std::uint64_t user_id);
void handle_deposit_cash_success(std::uint64_t amount);
void handle_trade(std::uint32_t sequence,
                  std::uint32_t price,
                  std::uint32_t quantity);
```

The full reply-code table is in the [wire protocol](../README.md#wire-protocol). Earlier client handlers for generic success/failure and the older reply numbers must be updated to this API.

Edit the handler bodies to update application state, print messages, or trigger a strategy. No order history, trade history, or error-reporting policy is imposed.

## Public trade reception

`open_market()` opens a UDP socket, enables address reuse, binds `ANNOUNCE_PORT`, and joins `ANNOUNCE_IP_ADDRESS` on `ANNOUNCE_INTERFACE`. These constants default to the existing local multicast feed. `read_market_msg_loop()` receives directly into the 16-byte `market_read_buffer` and passes successful receives to `handle_market_msg`, which ignores bytes 0–3, decodes sequence, price and quantity and calls `handle_trade`. The server reuses private fill messages for announcements, so byte 0 is not a market event discriminator. It assumes trusted participants sending valid 16-byte datagrams, so it does not validate their size. The multicast feed does not authenticate senders; the network is assumed to prevent malicious participants from injecting forged announcements. Receive errors close the market socket. Sequence-gap handling is left to `handle_trade`.

The market socket uses its own `market_io` context. For separate TCP and market threads, queue both opens before starting their loops:

```cpp
open_session();
open_market();
std::thread tcp_thread([] { io.run(); });
std::thread market_thread([] { market_io.run(); });

// Later, request shutdown on each owning thread.
close_session();
close_market();
tcp_thread.join();
market_thread.join();
```

Include `<thread>` in the application using this example. Market callbacks, including `handle_market_msg`, run on the thread executing `market_io.run()`. Shared application state accessed by both threads needs synchronization.

`open_market()` and `close_market()` dispatch to `market_io`. `close_market()` leaves the group by closing the socket. Drain its cancellation callback before reopening. If `market_io.run()` has returned, call `market_io.restart()` before running it again. TCP login is not required to listen to public trades.

## Terminal

With the server running, start the terminal in another shell:

```sh
python project.py terminal
```

The terminal has an input thread, a TCP thread and a market-data thread. It keeps both contexts running while waiting for commands, including before subscribing to trades. The `--host` and `--port` launcher options configure the TCP IPv4 address and port. The multicast interface remains the configured loopback address in `client.hpp`.

Example commands (passwords are numeric and supplied on the same line):

```text
register 42 123
login 42 123
deposit cash 100000
buy 101 10000 5
cancel buy 101
trades
trades off
logout
quit
```

Use `help` for every command. Buy/sell syntax is `buy REQUEST_ID PRICE_CENTS QUANTITY` and `sell REQUEST_ID PRICE_CENTS QUANTITY`. Replies and public trades print asynchronously; `Queued` is not server acceptance. Terminal parsing and display functions are in `terminal.cpp`, alongside its event handlers. The header does not impose any console output or application event behavior.

To build only the terminal after configuring the project:

```sh
cmake --build build --config Release --target terminal --parallel 2
```

Run `python project.py test client` for terminal/bot integration tests or `python project.py test client_core` for transport tests. Both suites support `--list` and selecting one scenario with `--case`.

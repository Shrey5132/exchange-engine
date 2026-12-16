# Exchange Engine

## What it is

A single-instrument limit order matching server written in C++20. Clients connect over TCP, authenticate, deposit simulated cash or shares, place buy/sell orders, and cancel resting orders.

## Motivation

This project is a personal rebuild and extension of the exchange engine from our original NUS Orbital team project [O(1) Exchange](https://github.com/O-1-Exchange/o1-exchange-engine), with a stronger focus on understanding the implementation and exploring trading systems in depth.

Although I learned a lot from the original project, I was unhappy with how heavily we relied on AI, especially in the second half. Attempts to understand or refine the code often resulted in hundreds of lines being added or rewritten, making it harder to develop a stable understanding of the system. Some features also grew beyond their intended role—the comparison between `CURRENT` and `LEGACY` implementations, for example, became a larger focus than I had originally envisioned.

Working in a team meant balancing different priorities. Orbital also required both a frontend and a backend, so we spent considerable effort on application features outside my main interest: how an exchange processes orders correctly and efficiently.

This rebuild gives me space to pursue those questions directly. I want to deepen my understanding of C++, its standard library, socket programming, and the tradeoffs involved in low-latency systems. I still use AI for explanations, reviews, and implementation assistance, but my goal is to understand the entire codebase and develop the judgment to make and evaluate changes independently.

The intended direction is a terminal-based trading platform, with a protocol that bots can use directly. Raw TCP avoids the WebSocket handshake and framing overhead, though any practical latency advantage needs to be measured. Eventually, I would like the platform to support experimentation with trading strategies and automated clients.

For this version, I also want performance work to be systematic: establish reproducible benchmarks, measure proposed optimisations, and document improvements and regressions rather than assume that a change is faster. Beyond performance, I want to explore additional order types, more complete execution and account reporting, and other features that make the engine a more capable trading system.

## Features

- Price/time priority with FIFO orders at each price level.
- Full and partial fills at the resting order's price.
- Cash/share reservation, settlement, cancellation refunds, and buy-side price improvement refunds.
- Self-trade prevention: reject the incoming remainder when it reaches the account's own order; earlier fills stand.
- Account registration/login and one active session per account.
- Orders remain in the book after logout or disconnect.
- Multiple clients, fixed 16-byte messages, asynchronous reads/writes, and bounded outgoing queues.
- Preallocated order-node pools, linked lists per price, and three-level bitmaps for finding the best bid/ask.
- UDP multicast trade announcements for independent bots and market-data listeners.
- Procedural client functions and a terminal for orders, cancellations and multicast trade reception; application state handling remains customizable.

## Setup and run

1. Install **Python 3.9+** if not already installed. If your system calls Python `python3` or `py`, use that instead of `python` in all the following terminal commands.
2. Clone this repository locally.
3. In the `exchange-engine` directory, run:

```sh
python project.py setup # install required software if not present + set up environment + build server
python project.py setup --sanitize # additionally required if working with sanitized builds
```

4. Build, run and/or test.

```sh
python project.py build # build server
python project.py run # build + start server

python project.py test # build and run all tests in all test suites
python project.py test --list # list all test suites and scenarios
python project.py test test_suite_name # build and run all tests in a test suite
python project.py test test_suite_name --list # list all scenarios in a test suite
python project.py test test_suite_name --case scenario_name # build and run a scenario in a test suite
```

Add `--sanitize` to the end of any command to instead make it work with a sanitized build. The builds are stored separately so commands for sanitized and unsanitized builds do not interfere.

The server listens on `127.0.0.1:9000`. Stop it with Ctrl+C before setup, rebuilding, or running tests. State is held in memory and lost when the server exits.

Normal builds use Release optimisations. Sanitizer builds use Debug settings with AddressSanitizer on Windows/MSVC, and AddressSanitizer plus UndefinedBehaviorSanitizer on macOS/Linux. Use normal builds for latency measurements.

## Trading client

The client follows the server's procedural style. Command functions dispatch to separate TCP and market-data contexts. Applications supply event handlers to consume decoded replies and trades. See [client transport and API](client/README.md).

Run `python project.py terminal` in another shell while the server is running. Use `help` for commands; buy/sell orders take an explicit request ID, for example `buy 101 10000 5`. The bot example and client test suites use the same header-only API.

## Architecture

A single thread runs the Boost.Asio event loop. Reads complete once a full 16-byte message is available. Its handler validates the request, updates the book/accounts synchronously, and queues replies. Outgoing messages are copied into a per-session queue and written one at a time asynchronously.

Matching and socket callbacks therefore share a thread; there is no engine task queue or worker thread. A large matching operation delays other callbacks. Session storage is permanent, and session slots are reused only after outstanding callbacks finish.

The best-price bitmap selects a nonempty price level. Orders at that level form a doubly linked FIFO list. `head_idx` and `tail_idx` define the list boundaries; pointers beyond either boundary may be stale. Active orders are indexed by side and `(account index, client request ID)` for cancellation.

Trade announcements use UDP multicast group `239.255.0.1` on port `9001`. Each 16-byte event carries a 32-bit sequence at bytes 4–7, execution price at bytes 8–11, and executed quantity at bytes 12–15, using the same native byte order as TCP. Receivers ignore bytes 0–3. The server reuses a private fill message, so byte 0 can contain either fill code; it does not identify the trade direction. The sequence starts at zero on server startup and wraps after 32 bits. Both matching directions generate one event per match, including matches involving an offline resting-order owner.

The sender retains at most 1,000 announcements, including the one in flight. When full, it drops newly arriving events; the sequence still advances for dropped events, allowing receivers to detect gaps when a later event arrives. Send errors are logged and not retried; successful local sends do not confirm delivery to receivers. Listeners independently join the multicast group; TCP login does not subscribe a client to market data.

## Receiving trade announcements

Run `python project.py build`, then start `build/trade_receiver` in two separate terminals (`build/Release/trade_receiver.exe` on Windows). Run the server in another terminal. Both receivers subscribe to the same trades when orders match; UDP delivery is best-effort. Stop receivers with Ctrl+C. The example only listens; it does not submit orders.

The default interface is `127.0.0.1` for same-machine testing, with multicast loopback enabled. For a multicast-capable LAN, change `ANNOUNCE_INTERFACE` in `server.cpp` to the server's LAN IPv4 address and rebuild. On each receiving machine, run `trade_receiver LOCAL_INTERFACE_IPV4` with that machine's own LAN address. The sender's multicast TTL is 1, limiting traffic to the local network; router, firewall, VPN and Wi-Fi settings can still prevent delivery. TCP order entry remains bound to `IP_ADDRESS` independently.

The feed assumes a trusted network with no malicious participants injecting forged datagrams. Market-data packets are not authenticated: receiving a packet at the multicast group address does not prove it came from the exchange. TCP account authentication does not protect the multicast feed.

This feed supports native multicast only. It includes no internet tunnels, relays, retransmission or historical replay. The receiver reports sequence discontinuities; these can indicate loss, reordering, duplication or a server restart. Like the existing Python tests, the example assumes its host has the same byte order as the server.

## Wire protocol

Every message is **16 bytes**, without delimiters. Integer fields are unsigned. Prices are in cents. Cash is in cents; shares and quantities are whole units. Unused request bytes are ignored by the server.

Multi-byte integer fields use the **server host's native byte order**: the wire protocol is little-endian on a little-endian server and big-endian on a big-endian server. The server copies integer bytes directly without endian conversion. Clients must use the server's byte order when encoding requests and decoding replies, regardless of their own machine's byte order. Byte order is not negotiated over the connection; message sizes and field offsets stay the same.

The Python tests launch the server on the same machine and use native-endian packing/unpacking (`struct` formats with `=` and `sys.byteorder`), so they automatically match a little-endian or big-endian local server. Field sizes and explicit padding remain fixed. Big-endian execution has not yet been verified on a real or emulated big-endian target.

Commands and replies have separate type namespaces, so their numeric codes overlap.

| Command | Type | Fields |
| --- | --- | --- |
| Register | 0 | Password: bytes 1–7; numeric user ID: bytes 8–15 |
| Login | 1 | Same fields as register |
| Logout | 2 | No additional fields |
| Deposit cash | 3 | 64-bit amount: bytes 8–15 |
| Deposit shares | 4 | 64-bit amount: bytes 8–15 |
| Buy | 5 | Request ID: bytes 4–7; price: bytes 8–11; quantity: bytes 12–15 |
| Sell | 6 | Same fields as buy |
| Cancel buy | 7 | Original order's request ID: bytes 4–7 |
| Cancel sell | 8 | Original order's request ID: bytes 4–7 |

Clients close their TCP socket to disconnect; there is no close-session command.

Order request IDs must be unique among an account's currently resting orders on the same side. Cancellation uses the authenticated account and request ID; the client does not supply an account identity in order commands.

| Reply | Type | Meaning |
| --- | --- | --- |
| Invalid command | 0 | Unrecognized command type |
| Open account success | 1 | Account created |
| Open account failure | 2 | User ID already exists |
| Open account server error | 3 | Account capacity reached |
| Login success | 4 | Session authenticated |
| Login already logged in | 5 | This session already has an account |
| Login user not found | 6 | Unknown user ID |
| Login incorrect password | 7 | Password does not match |
| Login already logged in elsewhere | 8 | Account has another active session |
| Logout success | 9 | Account detached from session |
| Logout failure | 10 | Session is not logged in |
| Deposit cash success | 11 | Cash credited |
| Deposit cash failure | 12 | Session is not logged in |
| Deposit shares success | 13 | Shares credited |
| Deposit shares failure | 14 | Session is not logged in |
| Buy not logged in | 15 | Session is not logged in |
| Buy invalid price | 16 | Price outside supported range |
| Buy invalid quantity | 17 | Quantity is zero |
| Buy insufficient funds | 18 | Insufficient available balance |
| Buy invalid request id | 19 | Same-side resting order already uses this ID |
| Buy rejected | 20 | Self-trade prevention rejects the incoming remainder |
| Buy filled | 21 | Execution price and executed quantity |
| Buy server error | 22 | No free node for the unfilled remainder |
| Buy stored | 23 | Limit price and remaining quantity placed in book |
| Sell not logged in | 24 | Session is not logged in |
| Sell invalid price | 25 | Price outside supported range |
| Sell invalid quantity | 26 | Quantity is zero |
| Sell insufficient shares | 27 | Insufficient available shares |
| Sell invalid request id | 28 | Same-side resting order already uses this ID |
| Sell rejected | 29 | Self-trade prevention rejects the incoming remainder |
| Sell filled | 30 | Execution price and executed quantity |
| Sell server error | 31 | No free node for the unfilled remainder |
| Sell stored | 32 | Limit price and remaining quantity placed in book |
| Cancel buy success | 33 | Cancelled order's price and remaining quantity |
| Cancel buy not logged in failure | 34 | Session is not logged in |
| Cancel buy invalid request id failure | 35 | No matching resting order for this account and side |
| Cancel sell success | 36 | Cancelled order's price and remaining quantity |
| Cancel sell not logged in failure | 37 | Session is not logged in |
| Cancel sell invalid request id failure | 38 | No matching resting order for this account and side |

Account, authentication, deposit and invalid-command replies echo the request with only byte 0 changed. Registration/login replies therefore retain the numeric user ID and password bytes; deposit replies retain the amount. Zero deposits succeed without changing holdings.

Order replies retain the request ID at bytes 4–7. Price and quantity, where present, occupy bytes 8–11 and 12–15. Validation failures echo the request fields. Self-trade and capacity rejections report the limit price and rejected remainder, which is refunded; any earlier fills stand. Successful cancellations report the cancelled limit price and remaining quantity. Failed cancellations provide only the original request ID. Bytes 1–3 are unused and must be ignored.

A fill is sent per matched resting order to each connected participant. Fully filled incoming orders finish with their last fill; there is no extra success message. Offline notifications are skipped and are not replayed. Reply codes are grouped by operation: account operations 1–14, buy 15–23, sell 24–32, cancel buy 33–35, and cancel sell 36–38; code 0 reports invalid commands. This numbering replaces the earlier interleaved buy/sell codes; clients must use the updated definitions. Command codes and payload layouts are unchanged.

The packing helpers in `tests/test_network_support.py` define the message layout; `tests/test_server.py` shows example conversations with the server.

Seven suites (`matching`, `cancel_replies`, `announce`, `end_to_end`, `accept_reset`, `client`, and `client_core`) contain 94 scenarios. Announcement checks cover bounded-queue overflow, buffer lifetime, both matching directions, offline resting-order owners, and multiple multicast subscribers. Client checks exercise terminal and bot processes, explicit request IDs, authentication, both cancellation sides, idle fill delivery, multicast reception, dispatch behavior and shutdown. Sequence interpretation and error-reporting policy remain application responsibilities. CI runs the tests and launcher checks in normal and sanitizer builds on Windows, macOS, and Linux.

## Handler latency benchmarks

Run `python project.py benchmark` for the Release-mode handler benchmarks, or
`python project.py benchmark --verify --sanitize` for untimed workload validation.
Results include per-run percentiles and machine/build metadata. These measure
`handle_msg()` including reply/announcement initiation, not client round-trip time
or asynchronous write completion. See [methodology and workloads](benchmarks/README.md).
The [initial Apple M4 baseline](benchmarks/results/2026-12-15-apple-m4/README.md)
includes the full results and per-run variability for the earlier server revision, before these reply-code and order-allocation changes. It is not a measurement of the current server.
The benchmark's 31 workloads also have a separate untimed CTest verification;
CI does not enforce machine-dependent latency thresholds.

## Current limits

- One instrument; limit orders only; the market-data feed reports trades, with no quotes or order-book updates, persistence, or account/order snapshot endpoint.
- Prices from 1 to 99,999 cents; positive 32-bit quantities; 64-bit account balances and share holdings.
- Up to 10,000 accounts, 1,000 sessions, and 100,000 resting orders per side.
- A full order pool still permits immediate matching. Only an unfilled remainder that needs a node is rejected and refunded; earlier fills stand.
- Trying to enqueue a reply when 100 messages are already queued causes disconnection. One large sweep can trigger this even for a client that reads promptly, because matching finishes before write callbacks resume. Settlement continues after disconnection.
- Credentials are numeric values transmitted without encryption and stored directly in memory. Deposits are trusted simulation inputs, with bounded amounts assumed. This is a local simulation, not a production exchange or secure account service.

## Improvements to test

These are experiments to benchmark, not assumed performance improvements:

- Increase the TCP socket receive-buffer size and measure its effect.
- Compare processing directly from TCP callbacks with an SPSC queue and a separate engine thread.
- Batch socket reads and writes.
- Compare `std::queue` with `boost::circular_buffer` for per-session TCP outgoing messages.
- Compare `std::unordered_map` with `absl::flat_hash_map` for account lookup and order lookup separately.
- Identify and remove hot-path allocations, including those in queues, hash maps, and socket operations.
- Measure the effects of struct packing on memory use and access speed.
- Compare one order lookup map across price levels with a map per price level. Orders tend to concentrate at competitive prices, so separate maps may cost more memory without much benefit.

## Features to add

- More bot strategies and client tools built on the shared client interface.
- Account/order snapshots and client reconnection support.
- Additional market-data messages beyond the existing UDP multicast trade feed.
- Additional order types, such as market orders.
- Evaluate persistent account storage instead of keeping everything in memory.

## Layout

```text
server.cpp                      Server, protocol, accounts, matching and order books
project.py                      Dependency setup, build/run commands and test selection
CMakeLists.txt                  C++20 build, test targets and sanitizer option
client/client.hpp               Header-only TCP/multicast helpers and event handler declarations
client/terminal.cpp             Interactive commands and terminal event handlers
client/README.md                Client commands, threading and bot usage
examples/buy_cancel_bot.cpp     Small authenticated buy/cancel API example
examples/socket_demo/           Standalone synchronous/asynchronous TCP learning examples
tests/test_client.py            Terminal/bot integration checks
tests/test_client_core.cpp      Header-only transport and dispatch checks
tests/test_server.py            Named multi-client socket scenarios
tests/test_network_support.py   Socket/process helpers and Python case selection
tests/reference_model.py        Independent model for randomized checks
tests/test_accept_reset.py      Accept-loop reset regression
tests/check_project_workflow.py Checks setup reuse, selection and server launch through project.py
examples/trade_receiver.cpp     Minimal multicast trade-feed listener
tests/test_announce.cpp         UDP trade events, multicast subscribers and queue overflow
tests/test_matching.cpp         Focused matching/accounting checks
tests/test_cancel_replies.cpp   Cancellation reply checks
tests/test_support.hpp          Shared C++ test fixture
.github/workflows/ci.yml        Normal/sanitizer workflow checks on macOS, Linux and Windows
```

## License

[MIT](LICENSE). Third-party dependencies retain their own licenses.

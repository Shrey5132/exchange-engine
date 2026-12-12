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

## Architecture

A single thread runs the Boost.Asio event loop. Reads complete once a full 16-byte message is available. Its handler validates the request, updates the book/accounts synchronously, and queues replies. Outgoing messages are copied into a per-session queue and written one at a time asynchronously.

Matching and socket callbacks therefore share a thread; there is no engine task queue or worker thread. A large matching operation delays other callbacks. Session storage is permanent, and session slots are reused only after outstanding callbacks finish.

The best-price bitmap selects a nonempty price level. Orders at that level form a doubly linked FIFO list. `head_idx` and `tail_idx` define the list boundaries; pointers beyond either boundary may be stale. Active orders are indexed by side and `(account index, client request ID)` for cancellation.

## Wire protocol

Every message is **16 bytes**, without delimiters. Integer fields are unsigned. Prices are in cents. Cash is in cents; shares and quantities are whole units. All unused request bytes should be zero.

Multi-byte integer fields use the **server host's native byte order**: the wire protocol is little-endian on a little-endian server and big-endian on a big-endian server. The server copies integer bytes directly without endian conversion. Clients must use the server's byte order when encoding requests and decoding replies, regardless of their own machine's byte order. Byte order is not negotiated over the connection; message sizes and field offsets stay the same.

The Python tests launch the server on the same machine and use native-endian packing/unpacking (`struct` formats with `=` and `sys.byteorder`), so they automatically match a little-endian or big-endian local server. Field sizes and explicit padding remain fixed. Big-endian execution has not yet been verified on a real or emulated big-endian target.

Commands and replies have separate type namespaces, so their numeric codes overlap.

| Command | Type | Fields |
| --- | --- | --- |
| Register | 0 | Password: bytes 1–7; numeric user ID: bytes 8–15 |
| Login | 1 | Same fields as register |
| Logout | 2 | No additional fields |
| Close connection | 3 | No additional fields; closes without a reply |
| Deposit cash | 4 | 64-bit amount: bytes 8–15 |
| Deposit shares | 5 | 64-bit amount: bytes 8–15 |
| Buy | 6 | Request ID: bytes 4–7; price: bytes 8–11; quantity: bytes 12–15 |
| Sell | 7 | Same fields as buy |
| Cancel buy | 8 | Original order's request ID: bytes 4–7 |
| Cancel sell | 9 | Original order's request ID: bytes 4–7 |

Order request IDs must be unique among an account's currently resting orders on the same side. Cancellation uses the authenticated account and request ID; the client does not supply an account identity in order commands.

| Reply | Type | Meaning |
| --- | --- | --- |
| Success | 0 | Generic command success |
| Failure | 1 | Command rejected without business-state changes |
| Server error | 2 | Capacity or server-side rejection |
| Rejected buy remainder | 3 | Self-trade prevention; limit price and rejected quantity |
| Rejected sell remainder | 4 | Same policy for a sell |
| Buy fill | 5 | Execution price and executed quantity |
| Sell fill | 6 | Execution price and executed quantity |
| Buy resting | 7 | Limit price and remaining quantity |
| Sell resting | 8 | Limit price and remaining quantity |
| Cancel buy failure | 9 | No matching active buy order, or not logged in |
| Cancel buy success | 10 | Cancelled order's price and remaining quantity |
| Cancel sell failure | 11 | No matching active sell order, or not logged in |
| Cancel sell success | 12 | Cancelled order's price and remaining quantity |

Order-related replies retain the request ID at bytes 4–7. Price and quantity, where present, occupy bytes 8–11 and 12–15. Generic authentication/deposit replies contain only the type and zeros. Order rejections generally echo the request fields. A fill is sent per matched resting order to each connected participant. Fully filled incoming orders finish with their last fill; there is no extra success message. Offline notifications are skipped and are not replayed.

The packing helpers in `tests/test_network_support.py` define the message layout; `tests/test_server.py` shows example conversations with the server.

## Current limits

- One instrument; limit orders only; no market-data feed, persistence, or account/order snapshot endpoint.
- Prices from 1 to 99,999 cents; positive 32-bit quantities; 64-bit account balances and share holdings.
- Up to 10,000 accounts, 1,000 sessions, and 100,000 resting orders per side.
- A full order pool rejects new orders on that side even if they could immediately fill.
- Trying to enqueue a reply when 100 messages are already queued causes disconnection. One large sweep can trigger this even for a client that reads promptly, because matching finishes before write callbacks resume. Settlement continues after disconnection.
- Credentials are numeric values transmitted without encryption and stored directly in memory. Deposits are trusted simulation inputs, with bounded amounts assumed. This is a local simulation, not a production exchange or secure account service.

## Improvements to test

These are experiments to benchmark, not assumed performance improvements:

- Batch socket reads and writes.
- Compare `std::queue` with `boost::circular_buffer` for outgoing messages.
- Compare `std::unordered_map` with `absl::flat_hash_map` for account lookup and order lookup separately.
- Identify and remove hot-path allocations, including those in queues, hash maps, and socket operations.
- Measure the effects of struct packing on memory use and access speed.
- Compare one order lookup map across price levels with a map per price level. Orders tend to concentrate at competitive prices, so separate maps may cost more memory without much benefit.

## Features to add

- Client-side abstractions for trading bots.
- Terminal commands for human users.
- Trade and market-data distribution over UDP.
- Additional order types, such as market orders.
- Evaluate persistent account storage instead of keeping everything in memory.

## Layout

```text
server.cpp                      Server, protocol, accounts, matching and order books
project.py                      Dependency setup, build/run commands and test selection
CMakeLists.txt                  C++20 build, test targets and sanitizer option
tests/test_server.py            Named multi-client socket scenarios
tests/test_network_support.py   Socket/process helpers and Python case selection
tests/reference_model.py        Independent model for randomized checks
tests/test_accept_reset.py      Accept-loop reset regression
tests/check_project_workflow.py Checks setup reuse, selection and server launch through project.py
tests/test_matching.cpp         Focused matching/accounting checks
tests/test_cancel_replies.cpp   Cancellation reply checks
tests/test_support.hpp          Shared C++ test fixture
.github/workflows/ci.yml        Normal/sanitizer workflow checks on macOS, Linux and Windows
```
## License

[MIT](LICENSE). Third-party dependencies retain their own licenses.

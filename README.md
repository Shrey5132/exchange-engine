# Exchange Engine

A single-instrument limit order matching server written in C++20. Clients connect over TCP, authenticate, deposit simulated cash or shares, place buy/sell orders, and cancel resting orders.

This is a learning project focused on matching, order-book data structures, account settlement, and asynchronous socket programming. It uses structs and free functions, with the server implementation kept in one file so the flow is easy to follow. Latency has not been benchmarked.

## Features

- Price/time priority with FIFO orders at each price level.
- Full and partial fills at the resting order's price.
- Cash/share reservation, settlement, cancellation refunds, and buy-side price improvement refunds.
- Self-trade prevention: reject the incoming remainder when it reaches the account's own order; earlier fills stand.
- Account registration/login and one active session per account.
- Orders remain in the book after logout or disconnect.
- Multiple clients, fixed 16-byte messages, asynchronous reads/writes, and bounded outgoing queues.
- Preallocated order-node pools, linked lists per price, and three-level bitmaps for finding the best bid/ask.

## Build and run

Requirements: a C++20 compiler, CMake 3.20+, Boost 1.74+, and a little-endian machine. Python 3.9+ is needed for the integration tests. The current setup targets macOS/Linux.

On macOS with Homebrew:

```sh
brew install cmake boost
```

On Ubuntu/Debian:

```sh
sudo apt-get install build-essential cmake libboost-dev python3
```

Build and run:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/server
```

The server listens on **127.0.0.1:9000**. It stays quiet until handling an error or capacity condition. Stop it with Ctrl+C. State is in memory and is lost when the process exits. If CMake cannot locate a custom Boost installation, pass its prefix with `-DCMAKE_PREFIX_PATH=/path/to/prefix`.

## Tests

Stop any running server on port 9000 before testing:

```sh
ctest --test-dir build --output-on-failure
```

For AddressSanitizer and UndefinedBehaviorSanitizer:

```sh
cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Debug -DENABLE_SANITIZERS=ON
cmake --build build-sanitize --parallel
ctest --test-dir build-sanitize --output-on-failure
```

The tests cover matching, reservations/refunds, both cancellation sides, fragmented/pipelined frames, authentication, offline orders, disconnects, and node reuse. The end-to-end suite includes 32 connected clients, 1,100 accepted-connection disconnect cycles, and 2,500 seeded randomized commands checked against an independent account/order-book model. A separate regression test repeatedly resets connections during acceptance and verifies that new and existing clients stay responsive.

Python tests launch fresh server processes and communicate through real sockets. Results and server logs are written under `build/test-results/`. These are correctness checks, not latency measurements. The focused C++ tests include `server.cpp` with its entry point renamed to access internal state without changing the server's interface.

Run the socket suite directly with:

```sh
python3 tests/test_server.py ./build/server --output-dir build/test-results/manual
```

## Architecture

A single thread runs the Boost.Asio event loop. Reads complete once a full 16-byte message is available. Its handler validates the request, updates the book/accounts synchronously, and queues replies. Outgoing messages are copied into a per-session queue and written one at a time asynchronously.

Matching and socket callbacks therefore share a thread; there is no engine task queue or worker thread. A large matching operation delays other callbacks. Session storage is permanent, and session slots are reused only after outstanding callbacks finish.

The best-price bitmap selects a nonempty price level. Orders at that level form a doubly linked FIFO list. `head_idx` and `tail_idx` define the list boundaries; pointers beyond either boundary may be stale. Active orders are indexed by side and `(account index, client request ID)` for cancellation.

## Wire protocol

Every message is **16 bytes**, without delimiters. All integer fields are unsigned and little-endian. Prices are in cents. Cash is in cents; shares and quantities are whole units. All unused request bytes should be zero.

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

The packing helpers in `tests/test_server.py` show how to construct requests and decode the expected responses.

## Current limits

- One instrument; limit orders only; no market-data feed, persistence, or account/order snapshot endpoint.
- Prices from 1 to 99,999 cents; positive 32-bit quantities; 64-bit account balances and share holdings.
- Up to 10,000 accounts, 1,000 sessions, and 100,000 resting orders per side.
- A full order pool rejects new orders on that side even if they could immediately fill.
- An outgoing queue reaching 100 messages causes disconnection. One large sweep can trigger this even for a client that reads promptly, because matching finishes before write callbacks resume. Settlement continues after disconnection.
- Credentials are numeric values transmitted without encryption and stored directly in memory. Deposits are trusted simulation inputs, with bounded amounts assumed. This is a local simulation, not a production exchange or secure account service.

## Layout

```text
server.cpp                  Server, protocol, accounts, matching and order books
CMakeLists.txt              C++20 build, test targets and sanitizer option
tests/test_server.py        Multi-client socket tests and reference model
tests/test_accept_reset.py  Accept-loop reset regression
tests/test_matching.cpp     Focused matching/accounting checks
tests/test_cancel_replies.cpp  Cancellation reply checks
tests/test_support.hpp      Shared C++ test fixture
.github/workflows/ci.yml    Linux build/test jobs with and without sanitizers
```

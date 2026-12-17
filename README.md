# Exchange Engine

A single-instrument limit order matching server written in C++20. Clients connect over TCP, authenticate, deposit simulated cash or shares, place buy/sell orders, and cancel resting orders.

[Setup](#setup) · [Commands](#commands) · [Terminal](#terminal) · [Architecture](#architecture) · [Client API](#client-api) · [Wire protocol](#wire-protocol) · [Benchmarks](#benchmarks) · [Known issues and limits](#known-issues-and-limits)

## Motivation

This project is a personal rebuild and extension of the exchange engine from our original NUS Orbital team project [O(1) Exchange](https://github.com/O-1-Exchange/o1-exchange-engine), with a stronger focus on understanding the implementation and exploring trading systems in depth.

Although I learned a lot from the original project, I was unhappy with how heavily we relied on AI, especially in the second half. Attempts to understand or refine the code often resulted in hundreds of lines being added or rewritten, making it harder to develop a stable understanding of the system. Some features also grew beyond their intended role—the comparison between `CURRENT` and `LEGACY` implementations, for example, became a larger focus than I had originally envisioned.

Working in a team meant balancing different priorities. Orbital also required both a frontend and a backend, so we spent considerable effort on application features outside my main interest: how an exchange processes orders correctly and efficiently.

This rebuild gives me space to pursue those questions directly. I want to deepen my understanding of C++, its standard library, socket programming, and the tradeoffs involved in low-latency systems. I still use AI for explanations, reviews, and implementation assistance, but my goal is to understand the entire codebase and develop the judgment to make and evaluate changes independently.

The intended direction is a terminal-based trading platform, with a protocol that bots can use directly. Raw TCP avoids the WebSocket handshake and framing overhead, though any practical latency advantage needs to be measured. Eventually, I would like the platform to support experimentation with trading strategies and automated clients.

For this version, I also want performance work to be systematic: establish reproducible benchmarks, measure proposed optimisations, and document improvements and regressions rather than assume that a change is faster. Beyond performance, I want to explore additional order types, more complete execution and account reporting, and other features that make the engine a more capable trading system.

## Features

- Price/time priority, with FIFO orders at each price.
- Full and partial fills at the resting order's price, with cash/share reservation and refunds.
- Self-trade prevention: reject the incoming remainder; earlier fills stand.
- Explicit request IDs and cancellation scoped to account and side.
- Asynchronous TCP replies and a UDP multicast trade feed.
- A terminal client, header-only client transport, functional tests and latency benchmarks.

## Setup

Install the following prerequisites before running `setup`:

| Requirement | Version / components |
| --- | --- |
| Python | 3.9+; standard library only, no pip packages or virtual environment |
| C++ compiler | C++20 support: Apple Clang, GCC/Clang, or Visual Studio 2022 C++ tools and Windows SDK |
| CMake | 3.21+; includes CTest |
| Build tool | Make/Ninja on Unix, or MSBuild with Visual Studio |
| Boost | 1.74+ headers, including Asio and CircularBuffer, with its CMake package files |
| Git | For checkout and benchmark revision metadata |

On macOS, install Apple's Command Line Tools and use `brew install cmake boost` if using Homebrew. On Ubuntu/Debian, install `build-essential cmake libboost-dev python3 git`. Keep the tools on your `PATH`. For a nonstandard Boost installation, set `CMAKE_PREFIX_PATH` to its installation prefix before setup.

On Windows, install Visual Studio's **Desktop development with C++**, Python and CMake. One way to supply Boost is an existing vcpkg installation:

```powershell
vcpkg install boost-asio:x64-windows boost-circular-buffer:x64-windows
$env:CMAKE_TOOLCHAIN_FILE = 'C:/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake'
python project.py setup
```

Use `python` or `py` instead of `python3` on systems that use those names. From the repository root:

```sh
python3 project.py setup
python3 project.py test
python3 project.py run
# In a second terminal:
python3 project.py terminal
```

`setup` configures CMake and builds the server, terminal, tests and benchmarks in **Release mode under `build/`**. It uses the installed dependencies without installing software or changing system settings.

The server listens on `127.0.0.1:9000`. Ctrl+C stops it; all state is lost. Stop it before setup, building all targets, tests or benchmarks. The terminal builds only its own target and can start while the server runs. Use one test/benchmark process at a time because they share the server's fixed port.

Generated binaries, test logs and local benchmark results are stored under `build/`, which is ignored by Git.

## Commands

Every command accepts `-h` / `--help`. Square brackets denote optional arguments.

| Command after `python3 project.py` | Behavior |
| --- | --- |
| `setup` | Configure and build all targets using installed prerequisites; safe to repeat |
| `build` | Rebuild all targets |
| `run` | Build and start the server |
| `terminal [HOST [PORT]]` | Build and start the terminal; numeric IP, defaults `127.0.0.1 9000` |
| `test [SUITE [CASE]]` | Build and run all tests, one suite, or one case |
| `test [SUITE] --list` | List cases without compiling or starting sockets |
| `bench [handler\|roundtrip\|load\|udp] [CASE]` | Build and measure all workloads or one named workload; default `handler` |
| `bench [handler\|roundtrip\|load\|udp] --list` | Build and list workloads |
| `bench [handler\|roundtrip\|load\|udp] [CASE] --verify` | Build and check workloads without publishing timings |

Test suites: `matching`, `cancel_replies`, `announce`, `end_to_end`, `accept_reset`, `client`, `client_core`. Case names come from `--list`; their `test_` prefix is optional. Running `test` without a suite also verifies all four benchmark harnesses through CTest.

```sh
python3 project.py test matching execution_cash_is_calculated_using_64_bits
python3 project.py test client_core --list
python3 project.py bench roundtrip buy_match_1000
```

Benchmark options are `--samples N` (default 100), `--warmup N` (10), and `--repetitions N` (3). Samples and repetitions must be positive; warmup may be zero. `--list` and `--verify` are mutually exclusive. Counts apply per workload per repetition, and per client in load mode. Load mode also accepts `--clients` and `--window` as comma-separated lists; sample/warmup counts must be even. Larger sweeps make high sample counts expensive.

The launcher defaults to two compiler processes. Set `CMAKE_BUILD_PARALLEL_LEVEL` to change build parallelism. It resolves paths relative to this checkout, regardless of the shell's current directory. To use CMake directly:

```sh
cmake -S . -B build
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
```

CI builds and runs the full test suite on Linux, macOS and Windows, including a repeated setup check. Tests cover matching/accounting, cancellation, multicast, fragmented frames, session reuse, queue overflow and real terminal behavior. A randomized socket test compares 2,500 commands against an independent sorted-book model. Disconnect regressions each exceed the 1,000-session capacity. Launcher checks for test selection, process startup and error handling can also be run with `python3 tests/check_project_workflow.py` after setup. CI does not enforce latency thresholds.

## Terminal

Run `python3 project.py terminal` while the server is running. Commands are:

```text
register USER_ID PASSWORD
login USER_ID PASSWORD
logout
deposit cash CENTS
deposit shares QUANTITY
buy REQUEST_ID PRICE_CENTS QUANTITY
sell REQUEST_ID PRICE_CENTS QUANTITY
cancel buy REQUEST_ID
cancel sell REQUEST_ID
trades
trades off
help
disconnect
quit
```

For example: `register 42 123`, `login 42 123`, `deposit cash 100000`, `buy 101 10000 5`, `cancel buy 101`. Prices and cash are integer cents. Numeric input accepts decimal or `0x` hexadecimal; passwords are limited to 56 bits and visible in terminal input. Registration does not log in automatically.

Replies arrive asynchronously, including fills while stdin is idle. `Queued` means submitted locally, not accepted by the server. `Trades on` confirms the local subscription is active. Public trades need no login. The terminal prints sequence values but does not implement gap recovery. EOF, `disconnect` and `quit` close immediately; they do not wait for queued requests to be confirmed. Restart the terminal to reconnect. The TCP address can be overridden; the multicast group/interface remain the constants in `client.hpp`.

## Architecture

One thread runs the server's Boost.Asio event loop. Each TCP read receives up to 64 frames, retains an incomplete trailing frame, and calls the handler synchronously for each complete 16-byte message. Validation, matching and settlement finish before the loop runs more callbacks. There is no separate engine thread or request queue.

Each price has a FIFO doubly linked list of indices into preallocated order arrays. Three bitmap levels locate the best occupied price. Side-specific hash maps find orders by `(account index, request ID)`. An incoming order uses local variables; it allocates a pool node only for a remainder that must rest. A full pool permits immediate fills and rejects/refunds only an unstorable remainder.

`head_idx` and `tail_idx` delimit each list. Links outside those boundaries may be stale and are never followed; this is intentional. TCP session storage also stays allocated, and slots become reusable only after all pending callbacks finish. Each session owns a fixed-capacity circular buffer of reply copies, with one asynchronous write in flight. Writes reference both occupied sections directly and batch all replies queued when the write begins. The client uses the same TCP read/write batching. Matching continues if output overflow disconnects a participant.

Orders survive logout/disconnection. One session may log into each account at a time. Offline private notifications are skipped without replay. The public feed uses `239.255.0.1:9001`, loopback interface `127.0.0.1`, multicast loopback enabled and TTL 1. Every match generates one announcement; a full 1,000-message announcement queue drops new messages while the sequence still advances. There is no relay, retransmission or historical feed.

## Client API

`client/client.hpp` is a header-only transport with one global TCP session, one market socket, request helpers and a reply-handler array. The `exchange_client` CMake interface target supplies its include path and build settings.

Define the declared `handle_*_msg(Message&)` functions in your application. The array selects a handler using reply codes 0–38 and passes it the original 16-byte frame. Define unused handlers with empty bodies. `handle_market_msg(Message&)` receives a public trade. See `client/terminal.cpp` for a complete application. Decode fields with `memcpy` to avoid alignment and aliasing assumptions:

```cpp
void handle_buy_filled_msg(Message& msg) {
    std::uint32_t request_id, price, quantity;
    std::memcpy(&request_id, msg.data() + 4, 4);
    std::memcpy(&price, msg.data() + 8, 4);
    std::memcpy(&quantity, msg.data() + 12, 4);
    // Update the application here.
}
```

Order replies contain the request ID, price and quantity at offsets 4, 8 and 12. Public trades use the same offsets for sequence, price and quantity. Account/deposit fields use a 64-bit value at offset 8; failed cancellations supply only the ID at 4. Handlers receive a borrowed frame valid during the call; copy it if retaining it. Credential replies contain password bytes, so avoid logging the whole frame.

Request helpers are `open_account(user_id, password)`, `login(user_id, password)`, `logout()`, `deposit_cash(amount)`, `deposit_shares(amount)`, `buy(id, price, quantity)`, `sell(id, price, quantity)`, `cancel_buy(id)` and `cancel_sell(id)`. They initialize unused bytes to zero. Passwords encode the low 56 bits in native byte order. IDs are caller-supplied; the header maintains no strategy state or order history.

The header starts no threads. Run `io.run()` for TCP and `market_io.run()` for market data, **one thread per context**. Public helpers dispatch to their owning context and capture arguments by value: calls already on that thread execute immediately, other calls queue work. Shared application state used by both contexts needs synchronization. Keep work guards if a loop must stay alive while idle, as the terminal does.

`open_session()` performs a synchronous connection on the TCP context and starts asynchronous reads. Set `server_endpoint` before starting the loop to change the destination. `close_session()` cancels TCP operations; `open_market()` and `close_market()` independently manage multicast. Reopening is ignored until old cancellation callbacks drain. After a context's `run()` returns, call `restart()` before running it again. Callbacks and application handlers must not throw out of an unattended worker thread.

Inactive sessions ignore writes; queue overflow and transport errors close the relevant socket. Applications are responsible for detecting connection closure and reconnecting. Reply dispatch assumes the exchange server sends defined reply codes. The market receiver assumes the exchange server is the only publisher to the configured multicast group and always sends valid 16-byte messages. It receives directly into a `Message` buffer and passes it to `handle_market_msg`. Applications handle sequence tracking.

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

A fill is sent per matched resting order to each connected participant. Fully filled incoming orders finish with their last fill; there is no extra success message. Offline notifications are skipped and are not replayed. Reply codes are grouped by operation: account operations 1–14, buy 15–23, sell 24–32, cancel buy 33–35, and cancel sell 36–38; code 0 reports invalid commands.

The packing helpers in `tests/test_network_support.py` define the message layout; `tests/test_server.py` shows example conversations with the server.

Public UDP trades also use 16-byte frames: ignore bytes 0–3, read the 32-bit sequence at 4, price at 8 and quantity at 12. Byte 0 is reused from a private fill and does not reliably indicate the incoming side. Sequence starts at zero, wraps modulo 2³² and resets on server restart. A discontinuity can indicate loss, reordering, duplication or a restart; no recovery is provided.

## Benchmarks

Handler, roundtrip and load measurements were recorded on **17 December 2026**, with the UDP baseline on **18 December 2026**, on an Apple M4 (16 GiB RAM), macOS 15.7.3, Release `-O3 -DNDEBUG`, on AC power. Values below are medians of three runs' p50s unless labelled p99. [Full results, methodology and commands](benchmarks/results.md) cover every workload, including both buy and sell sweeps.

| Category | Representative workload | Result |
| --- | --- | --- |
| Handler | Resting buy / cancel only buy | 9.88 / 9.33 µs |
| Handler | Match 1 / 50 / 1,000 resting orders | 31.04 / 31.08 / 62.71 µs |
| Roundtrip | Match 1 / 50 / 1,000 orders: final private reply | 57.12 / 120.33 / 356.75 µs |
| Roundtrip | Match 1,000 orders: first private reply | 72.29 µs |
| Multi-client load | 8 clients, 64 outstanding requests each | 876,500 requests/s; 488 µs p50, 789 µs p99 |
| Multi-client load | 64 clients, 64 outstanding requests each | 944,153 requests/s; 4.02 ms p50, 6.17 ms p99 |
| UDP server | 1,000-match buy: handler entry to last send completion | 24.59 ms |
| UDP subscriber | 1,000-match buy: client submission to last announcement received | 24.62 ms |

Handler timing excludes output completion; roundtrip timing ends in client receive callbacks and excludes public UDP reception. Load tests use the actual client to place/cancel buys, generate no trades, and share the host with the server. Their request rate depends on responses, so these figures are not an isolated server capacity measurement.

```sh
python3 project.py bench handler
python3 project.py bench roundtrip
python3 project.py bench load --samples 2000 --warmup 200
python3 project.py bench udp
```

The UDP suite separately measures handler entry to send completion and client submission to subscriber receipt, including first/last announcements. It uses real sockets and an instrumented build-directory copy of the server on a dedicated event-loop thread. [Full UDP methodology and results](benchmarks/results.md#udp).

The isolated suites used 100 samples and 10 warmups per case per run; the load matrix used 2,000 samples and 200 warmups per client. Isolated p99 estimates are coarse at that sample count. Run without competing builds/tests, keep power conditions comparable, and inspect per-run variation before attributing small differences to changes.

## Known issues and limits

- Trying to enqueue a reply when 1,000 are queued disconnects the session, even if its client reads promptly. A 1,000-fill sweep leaves no room for another reply, including a remainder status. Settlement continues after disconnection, and there is no private replay or account/order snapshot endpoint to reconcile missing reports.
- One instrument and limit orders only; no quotes, order-book feed, persistence, snapshot queries or reconnect reconciliation.
- Prices 1–99,999 cents; positive 32-bit quantities; 64-bit cash/share fields. Up to 10,000 accounts, 1,000 sessions and 100,000 resting orders per side.
- Numeric credentials are transmitted unencrypted, stored directly and echoed in registration/login replies. Deposits are trusted simulation inputs, not external transfers. The server-only multicast feed has no replay or loss recovery.
- The protocol has no version or byte-order negotiation. C++ peers must share byte order; big-endian execution is not verified. Request IDs identify live orders per account/side, not replay-safe transactions: resending an already filled order can execute it again.
- The client has one global session/feed and requires one thread per context. TCP connect is synchronous; transport failure has no dedicated application callback. The terminal reports a closed connection when a trading command is attempted.
- Test coverage does not include exhaustive account/session/order-capacity socket tests, malformed-stream fuzzing, fixed-rate arrival load, or UDP delivery latency under competing clients. The UDP benchmark currently covers isolated sweeps.

## Improvements to test

Planned performance experiments:

- Increase the TCP socket receive-buffer size and measure its effect.
- Compare processing directly from TCP callbacks with an SPSC queue and a separate engine thread.
- Tune TCP read/write batching under different loads.
- Compare `std::unordered_map` with `absl::flat_hash_map` for account lookup and order lookup separately.
- Identify and remove hot-path allocations, including those in queues, hash maps, and socket operations.
- Measure the effects of struct packing on memory use and access speed.
- Compare one order lookup map across price levels with a map per price level. Orders tend to concentrate at competitive prices, so separate maps may cost more memory without much benefit.

## Features to add

- Trading strategies and more client tools built on the shared client interface.
- Account/order snapshots and client reconnection support.
- Additional market-data messages beyond the existing UDP multicast trade feed.
- Additional order types, such as market orders.
- Evaluate persistent account storage instead of keeping everything in memory.

## Layout

```text
server.cpp                     Server, protocol, accounts and matching
project.py                     Configure/build/run/test/benchmark launcher
CMakeLists.txt                 One Release build and CTest registration
client/client.hpp              Header-only transport and raw reply handlers
client/terminal.cpp            Terminal parsing, decoding and display
benchmarks/handler_latency.cpp Direct handler measurements
benchmarks/roundtrip_latency.cpp Client-observed first/final reply measurements
benchmarks/run_roundtrip.py    Server lifetime for network benchmarks
benchmarks/udp_latency.cpp     UDP send-completion and subscriber latency
benchmarks/make_udp_server.py  Instrument a build-directory server copy
benchmarks/load_latency.cpp    One real-client load worker
benchmarks/run_load.py         Multi-client barrier, samples and load summaries
benchmarks/results.md         Full results and benchmark methodology
benchmarks/results.csv        Current recorded dataset, all four modes
benchmarks/metadata.json      Source, build and environment metadata
tests/                        C++ fixtures, socket tests and launcher checks
.github/workflows/ci.yml       Linux/macOS/Windows build and test workflow
```

## License

[MIT](LICENSE). Third-party dependencies retain their own licenses.

# Initial handler baseline: Apple M4, 15 December 2026

These historical measurements predate the reply-code and late order-allocation changes. They do not describe the current server. The measured server source matches commit `271e10c`:
`b601355be91ea01e20f2827cdb2fce0d246a435879ea310781e03fee4fc476a2`.
The benchmark was new, uncommitted code during measurement. Its SHA-256, the
launcher/build hashes, compiler version and working-tree state are recorded in
[metadata.json](metadata.json), so the Git revision alone is not the benchmark version. The original benchmark source is preserved as [handler_latency.cpp.txt](handler_latency.cpp.txt), with the exact hash recorded in the metadata. To rebuild this historical harness, use it with the server from that commit rather than the current server.

Machine: Apple M4, 10 logical CPUs, 16 GiB RAM, macOS 15.7.3, Apple Clang 17,
Boost 1.90.0, Release `-O3 -DNDEBUG`, no sanitizers. AC power and Low Power Mode
off were recorded before/after; no thermal/performance warning was reported.
Allocated swap stayed at 879.25 MiB. These snapshots do not prove an absence of
interruptions or core/frequency changes during every sample.

Command (after the standard setup):

```sh
python project.py benchmark --settle-seconds 30 --output-dir build/benchmark-results/baseline-2026-12-15
```

31 cases × 3 repetitions × 10,000 timed samples = **930,000 timed operations**.
Each case/repetition also has 1,000 untimed warmup operations. Every iteration
validated actual TCP replies, multicast events, account settlement, queue drain
and restoration. Normal and ASan/UBSan workload verification also passed.

## Selected results

Values below are the median of the three per-run p50s/p99s, not pooled percentiles.

| Operation | p50 (µs) | p99 (µs) |
| --- | ---: | ---: |
| buy_rest_empty | 10.08 | 12.62 |
| sell_rest_empty | 10.08 | 12.54 |
| buy_match_1 | 31.62 | 35.88 |
| sell_match_1 | 32.21 | 36.83 |
| buy_match_50 | 35.67 | 39.08 |
| sell_match_50 | 35.67 | 39.12 |
| cancel_buy_middle | 10.25 | 12.62 |
| cancel_sell_middle | 10.25 | 12.79 |

See [all 31 cases](results.md) and [every repetition's statistics](samples-summary.csv).
The CSV retains p95, minimum, maximum and mean as well. The clock-pair calibration
had p50 41 ns and p99 42 ns; no overhead was subtracted.

## Interpretation and limits

These are warm, isolated **direct-call handler times**. They include initiating
real socket writes and multicast sends, not just matching or order-book updates.
They exclude input reception, pending-request wait time, asynchronous completion
and client receipt. Direct calls are made outside `io.run()`; executor-local
allocation behavior can differ from handlers executing in the live server loop.
This baseline is useful for controlled comparisons using this same harness; it
is not a production end-to-end latency claim.

Each sample starts with empty outgoing queues. During a match, the handler starts
only the first write for each nonempty output queue and appends later messages.
The remaining writes finish outside the timer. Consequently a 50-order sweep is
not being charged for waiting for all 50 sets of messages to reach recipients.
The matching/account/queueing loop over all 50 fills is included.

Most non-matching operations are around 10 µs median, a one-order match around
32 µs, and a 50-order sweep around 36 µs on this setup. The larger matching figure
includes both participants' private replies and the multicast announcement;
this run does not isolate how much time each component costs.

Variation matters: `buy_rest_empty` per-run medians were 9.000, 10.083 and
10.125 µs, while `buy_match_1` medians were 28.666, 31.875 and 31.625 µs.
`sell_rest_1000_orders` also had one run's p99 rise to 29.333 µs, versus 12.834
and 12.583 µs in the others. Do not attribute small differences between cases,
or future changes of a few percent, to code without repeating comparisons.
No slow observations were removed. No core affinity, priority or frequency was forced.

The books are recently prepared and keys/slots are reused. Cancellation head,
middle and tail cases have three orders at one price; the populated placement
cases have 1,000 same-side orders at 100 levels. Registration uses two existing
accounts. These are specific regression workloads, not a comprehensive market
traffic model. See the [full methodology](../../README.md).

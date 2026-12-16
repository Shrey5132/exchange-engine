# Handler latency benchmarks

This harness compiles the real `server.cpp` with its `main()` renamed. It does not
modify the server or replace its matching, queues, TCP writes or multicast sends.
The inherited global acceptor binds port 9000, so stop any running server first.

Recorded run: [initial Apple M4 baseline, 15 December 2026](results/2026-12-15-apple-m4/README.md). That historical run uses the earlier server and reply protocol; its original harness is preserved alongside the results. The current harness validates the updated protocol, but no new timing baseline has been recorded.

After the usual `python project.py setup`, run:

```sh
python project.py benchmark --list
python project.py benchmark --verify
python project.py benchmark --verify --sanitize
python project.py benchmark
```

The default measurement uses 1,000 untimed warmup operations followed by 10,000
timed operations per case, repeated three times. Use one case or a smaller smoke run:

```sh
python project.py benchmark --case buy_match_10
python project.py benchmark --samples 200 --warmup 20 --repetitions 1
```

Results go to a new timestamped directory under `build/benchmark-results/`:

- `samples-summary.csv`: sample count, minimum, mean, p50, p95, p99 and maximum
  for each case and repetition. Values use nanoseconds and nearest-rank percentiles.
  The `clock_pair` row measures back-to-back timestamps and is not a handler case.
- `metadata.json`: source hashes, Git revision/dirty state, build settings, compiler,
  machine details, and power/thermal snapshots where available.
- `results.md`: median of the per-run p50s and p99s, with the range of per-run p50s.
  These are **not** percentiles computed by pooling all runs.

`--output-dir PATH` selects a new output directory. `--settle-seconds 30` gives the
machine additional time after compilation; the default is five seconds. Source
hashes are checked again when the run finishes. Generated results under `build/`
are ignored by Git; selected baseline reports can be copied here deliberately.

## What is timed

Each sample has exactly this boundary:

```cpp
auto start = std::chrono::steady_clock::now();
handle_msg(0, message);
auto end = std::chrono::steady_clock::now();
```

It includes dispatch, decoding/validation, matching, account/book changes,
allocations performed by the handler, reply queueing and initiating real TCP/UDP
writes. Those first writes may make kernel calls. This is **not pure order-book
time** and is not client-observed request/response latency. No new request is read
from TCP, and waiting for asynchronous completions is excluded. These are direct
calls outside `io.run()`; executor-local allocation behavior can differ from the
live server's read callbacks. Compare this harness with itself when evaluating changes.

Before each sample, the book and input message are prepared outside the timer.
After it, the harness receives the actual private replies and multicast trades,
validates their fields and account settlement, drains all completion callbacks,
and cancels/restores orders outside the timer. It checks queue counts, free slots
and book indexes to avoid timing a silently rejected order or disconnected client.
No event-loop thread runs concurrently with the timed call.

## Workloads

There are 31 cases:

- Buy/sell that rests in an otherwise empty book, or alongside 1,000 same-side
  orders across 100 price levels. Those background orders persist through the case.
- Buy/sell matching one order, leaving an incoming remainder, or partially filling
  a resting order. Ten- and fifty-order sweeps consume FIFO orders at one price.
- Buy/sell cancellation of the only node, head, middle or tail. The latter three
  start with three orders at one price.
- Buy/sell rejection for a duplicate active ID or insufficient cash/shares.
- Registration, login, logout, cash deposits and share deposits. These use two
  existing accounts; registration creates/removes a third account each iteration.

Both trading participants are connected. TCP socket options retain the server's
defaults. The UDP socket uses the real multicast group, loopback interface and
TTL 1, with one local subscriber. There is no networking stub or suppressed reply.
Per-sample queues start empty; sweeps stay below their actual capacities.

State is warm and intentionally repetitive: keys, prices and recently seeded nodes
are reused, balances are restored, and no sustained request load is applied. Maps
start fresh for each case/repetition; warmup retains normal allocations and bucket
growth within that case. Cases rotate by seven positions between repetitions to
reduce fixed-order bias. This is a controlled regression baseline, not a model of
all trading traffic, cold caches, deep queues or maximum throughput.

## Interpreting results

Use Release builds without sanitizers for timing. Debug/sanitizer binaries permit
`--verify` but refuse to publish timings. CTest runs the untimed verification in
both modes; no latency threshold is enforced in CI. The workload verification
repeats each case five times to exercise restoration and slot reuse.

Back-to-back timestamp readings are measured and reported without subtraction.
A zero clock-pair median can reflect clock granularity; it does not mean reading
the clock is free. Clock ticks, timer calls, scheduling and interruptions remain
part of observed elapsed time. A p99 from 10,000 samples describes that run, not a
precise universal tail-latency guarantee.

Keep the laptop plugged in, Low Power Mode off, and background activity similar
between comparisons. Wait after builds/heavy work and repeat runs. The harness
does not pin cores, change priorities, disable power management or discard slow
samples. On a machine with different core types, default scheduling may affect
comparisons. Compare the same workload, compiler, flags and machine, and retain
per-run variability rather than attributing every small difference to code.

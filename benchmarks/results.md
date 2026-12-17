# Benchmark results

Apple M4; 16 GiB RAM; macOS-15.7.3-arm64-arm-64bit; Release build. All latencies are **µs**.

Values are medians of per-run p50s, except columns labelled p99. [CSV](results.csv) retains all workloads, per-run statistics and ranges; [metadata](metadata.json) records exact sources, build flags and conditions.

| Boundary | Timed interval |
| --- | --- |
| Handler | Message processing, output queueing and initial send initiation; completions excluded |
| Server | Read callback entry → completion of writes containing the first/last relevant response |
| Roundtrip | Client submission → receipt of the first/last relevant response |

Server measurements use a generated server copy with timing hooks and a dedicated event-loop thread. Requests sharing a read callback share its start time; replies sharing a write share its completion time. Local send completion does not imply subscriber delivery.

## Runs

| Mode | Started (UTC) | Samples | Warmups | Repetitions | AC before/after |
| --- | --- | ---: | ---: | ---: | --- |
| handler | 2026-12-17T21:39:07 | 100 | 10 | 3 | yes |
| server | 2026-12-17T21:40:01 | 100 | 10 | 3 | yes |
| roundtrip | 2026-12-17T21:40:41 | 100 | 10 | 3 | yes |
| load | 2026-12-17T21:40:55 | 2,000 | 200 | 3 | yes |

Samples/warmups are per case, or per client for load. At 100 samples, isolated p99 estimates are coarse.

## TCP response latency

Server and roundtrip columns concern the incoming client's private replies. The standalone roundtrip harness uses a separate unmodified server process. These are separate experiments; subtracting columns does not isolate network cost.

| Operation | Handler | Server first | Server last | Roundtrip first | Roundtrip last |
| --- | ---: | ---: | ---: | ---: | ---: |
| buy_rest | 9.58 | 24.67 | 24.67 | 68.08 | 68.08 |
| cancel_buy | 9.08 | 24.62 | 24.62 | 53.00 | 53.00 |
| buy_match_1 | 29.92 | 47.92 | 47.92 | 59.96 | 59.96 |
| buy_match_100 | 33.54 | 54.54 | 101.88 | 70.62 | 133.75 |
| buy_match_1000 | 62.92 | 81.88 | 130.33 | 71.46 | 363.75 |
| sell_rest | 9.25 | 24.75 | 24.75 | 66.12 | 66.12 |
| cancel_sell | 9.33 | 24.46 | 24.46 | 55.25 | 55.25 |
| sell_match_1 | 29.33 | 48.29 | 48.29 | 59.88 | 59.88 |
| sell_match_100 | 32.67 | 54.38 | 101.62 | 73.00 | 135.08 |
| sell_match_1000 | 62.12 | 80.58 | 128.75 | 72.62 | 363.12 |

Additional handler workloads (partial fills, account operations and validation) remain in the CSV.

## UDP announcement latency

Server and subscriber timings below come from the same instrumented run. Every expected trade and both private fill streams are validated; a missing/duplicate/reordered announcement, send error or timeout fails the run.

| Operation | Server first | Server last | Roundtrip first | Roundtrip last |
| --- | ---: | ---: | ---: | ---: |
| buy_match_1 | 48.04 | 48.04 | 80.83 | 80.83 |
| buy_match_100 | 78.17 | 2,465.46 | 81.67 | 2,494.38 |
| buy_match_1000 | 104.71 | 24,602.17 | 79.54 | 24,625.25 |
| sell_match_1 | 48.42 | 48.42 | 81.92 | 81.92 |
| sell_match_100 | 77.79 | 2,505.54 | 81.29 | 2,529.33 |
| sell_match_1000 | 102.75 | 24,621.00 | 78.62 | 24,642.25 |

Validated 660,600 measured announcements; missing 0, duplicates 0, reordered 0, send errors 0. Default receive buffer: 786,896 bytes. No UDP batching or sender-thread offload.

## Multi-client load

Actual client.hpp processes place/cancel buys with a rolling window of outstanding requests. This closed-loop workload generates no trades/UDP and shares the host with the server. One placement and one cancellation count as two requests. Percentiles pool clients within each run; throughput is aggregate.

| Clients | Window/client | Requests/s | p50 | p99 |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | 17,236 | 58.54 | 66.58 |
| 1 | 16 | 98,416 | 171.25 | 182.29 |
| 1 | 64 | 385,874 | 167.58 | 183.92 |
| 8 | 1 | 48,006 | 166.17 | 183.21 |
| 8 | 16 | 231,063 | 550.54 | 703.92 |
| 8 | 64 | 880,560 | 555.88 | 799.21 |
| 32 | 1 | 46,927 | 681.21 | 699.62 |
| 32 | 16 | 237,004 | 1,974.62 | 3,072.08 |
| 32 | 64 | 913,234 | 1,981.12 | 3,146.08 |
| 64 | 1 | 48,128 | 1,321.67 | 1,406.54 |
| 64 | 16 | 240,917 | 3,609.46 | 5,897.71 |
| 64 | 64 | 938,937 | 3,927.75 | 6,043.96 |

## Reproduce

```sh
python3 project.py bench handler
python3 project.py bench server
python3 project.py bench roundtrip
python3 project.py bench load --samples 2000 --warmup 200
```

Use `--verify` for untimed checks or `--list` for workloads. Stop the server first. Timing waits five seconds after building; run on AC without competing builds/tests. Each successful run replaces that mode's recorded dataset. A single-case run therefore replaces its full suite. Local individual samples are under build/benchmarks/server/ and build/benchmarks/load/requests/. Full source/condition snapshots stay in metadata rather than this report.

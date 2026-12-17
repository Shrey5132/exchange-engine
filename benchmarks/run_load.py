"""Closed-loop multi-process load using client.hpp, one connection per process."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import math
from pathlib import Path
import statistics
import subprocess
from run_roundtrip import running_server


def numbers(value):
    result = sorted(set(map(int, value.split(','))))
    if not result or min(result) <= 0:
        raise argparse.ArgumentTypeError('Expected comma-separated positive integers')
    return result


def workload(args, clients, window, directory):
    workers = []
    readers = ThreadPoolExecutor(max_workers=clients)
    directory.mkdir(parents=True, exist_ok=True)
    try:
        with running_server(args.server):
            for index in range(clients):
                workers.append(subprocess.Popen([
                    str(args.client), str(99000000 + index), str(window),
                    str(args.samples), str(args.warmup), str(directory / f'client-{index}.csv')
                ], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    text=True, bufsize=1))

            def lines():
                futures = [readers.submit(worker.stdout.readline) for worker in workers]
                result = [future.result(timeout=45).strip() for future in futures]
                if any(not line for line in result):
                    failures = [worker.stderr.read() for worker, line in zip(workers, result) if not line]
                    raise RuntimeError(f'Worker exited: {failures}')
                return result

            if any(line != 'READY' for line in lines()):
                raise RuntimeError('Missing ready barrier')
            # No connection/authentication/warmup occurs in the timed phase.
            for worker in workers:
                worker.stdin.write('GO\n')
                worker.stdin.flush()
            done = [line.split() for line in lines()]
            if any(len(line) != 3 or line[0] != 'DONE' for line in done):
                raise RuntimeError('Worker did not complete its timed phase')
            starts = [int(line[1]) for line in done]
            ends = [int(line[2]) for line in done]
            # Defer sample-file writes until all clients have finished timing.
            for worker in workers:
                worker.stdin.write('SAVE\n')
                worker.stdin.flush()
            for worker in workers:
                if worker.wait(timeout=15):
                    raise RuntimeError(worker.stderr.read())
    finally:
        for worker in workers:
            if worker.poll() is None:
                worker.terminate()
        for worker in workers:
            try:
                worker.wait(timeout=5)
            except subprocess.TimeoutExpired:
                worker.kill()
                worker.wait()
            for stream in (worker.stdin, worker.stdout, worker.stderr):
                stream.close()
        readers.shutdown(wait=True, cancel_futures=True)
    values = []
    client_p99s = []
    for index in range(clients):
        with (directory / f'client-{index}.csv').open(newline='') as file:
            rows = list(csv.DictReader(file))
        if len(rows) != args.samples or any(int(row['request']) != i for i, row in enumerate(rows)):
            raise RuntimeError('Missing/duplicate request samples')
        samples = sorted(int(row['latency_ns']) for row in rows)
        if samples[0] < 0:
            raise RuntimeError('Invalid latency')
        values.extend(samples)
        client_p99s.append(samples[math.ceil(.99 * len(samples)) - 1])
    values.sort()
    percentile = lambda fraction: values[math.ceil(fraction * len(values)) - 1]
    return dict(samples=len(values), min_ns=values[0], p50_ns=percentile(.5),
                p95_ns=percentile(.95), p99_ns=percentile(.99), max_ns=values[-1],
                mean_ns=statistics.mean(values), clients=clients, window=window,
                requests_per_second=len(values) * 1e9 / (max(ends) - min(starts)),
                start_skew_ns=max(starts) - min(starts), worst_client_p99_ns=max(client_p99s))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--server', required=True, type=Path)
    parser.add_argument('--client', required=True, type=Path)
    parser.add_argument('--clients', type=numbers, default=numbers('1,8,32,64'))
    parser.add_argument('--window', type=numbers, default=numbers('1,16,64'))
    parser.add_argument('--samples', type=int, default=100)
    parser.add_argument('--warmup', type=int, default=10)
    parser.add_argument('--repetitions', type=int, default=3)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--case')
    parser.add_argument('--list', action='store_true')
    parser.add_argument('--verify', action='store_true')
    args = parser.parse_args()
    if max(args.clients) > 128 or max(args.window) > 1000:
        parser.error('This process-per-client harness supports up to 128 clients and window 1000')
    if args.samples <= 0 or args.samples % 2 or args.warmup < 0 or args.warmup % 2 or args.repetitions <= 0:
        parser.error('samples must be positive/even, warmup nonnegative/even, repetitions positive')
    cases = [(f'clients_{c}_window_{w}', c, w) for c in args.clients for w in args.window]
    if args.case:
        cases = [case for case in cases if case[0] == args.case]
        if not cases:
            parser.error('Unknown workload; use --list with the same client/window settings')
    if args.list:
        print('\n'.join(case[0] for case in cases))
        return
    if args.verify:
        import tempfile
        with tempfile.TemporaryDirectory() as temporary:
            args.samples, args.warmup = 20, 4
            for window in (1, 8):
                workload(args, 2, window, Path(temporary) / str(window))
        print('Load verification passed: both windows, every private reply validated')
        return
    if not args.output:
        parser.error('--output is required for timing')
    raw = args.output.parent / 'requests'
    fields = ['case', 'repetition', 'samples', 'min_ns', 'p50_ns', 'p95_ns', 'p99_ns',
              'max_ns', 'mean_ns', 'clients', 'window', 'requests_per_second',
              'start_skew_ns', 'worst_client_p99_ns']
    with args.output.open('w', newline='') as file:
        writer = csv.DictWriter(file, fieldnames=fields)
        writer.writeheader()
        for repetition in range(1, args.repetitions + 1):
            for name, clients, window in (cases if repetition % 2 else reversed(cases)):
                row = workload(args, clients, window, raw / f'{name}-run-{repetition}')
                writer.writerow(dict(case=name, repetition=repetition, **row))
                file.flush()
                print(f'{name} run {repetition}: p50={row["p50_ns"] / 1000:.1f} us '
                      f'p99={row["p99_ns"] / 1000:.1f} us '
                      f'{row["requests_per_second"]:.0f} requests/s '
                      f'start skew={row["start_skew_ns"] / 1000:.1f} us', flush=True)


if __name__ == '__main__':
    main()

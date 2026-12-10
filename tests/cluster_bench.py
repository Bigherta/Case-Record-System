"""Compare the web API on identical SQLite seeds and inspect one write on the wire."""
import argparse
import contextlib
import math
import os
from pathlib import Path
import sqlite3
import statistics
import subprocess
import tempfile
import time

from cluster import cluster_fixture, delta, observe_storage, password


def measure(c, seed, samples):
    local = c.folder / "web3/data"
    local.mkdir(parents=True)
    with contextlib.closing(sqlite3.connect(seed)) as src, contextlib.closing(sqlite3.connect(local / "archive.db")) as dest:
        src.backup(dest)
    for i in range(3):
        c.start_node(i)
    c.leader()
    c.start_web(3)
    c.login(3)
    case = c.cases(3, "B0000")[0]
    path = "case?uid=" + case["uid"]
    reads, writes = [], []
    for i in range(samples + 3):
        start = time.perf_counter_ns()
        assert c.api(3, "GET", path) == case
        read_time = time.perf_counter_ns() - start
        update = {"uid": case["uid"], "version": case["version"], "timenode": f"P{i}"}
        start = time.perf_counter_ns()
        case = c.api(3, "PUT", "case", update, rid=f"bench-{i}")
        write_time = time.perf_counter_ns() - start
        assert case["timenode"] == update["timenode"]
        if i >= 3:
            reads.append(read_time / 1e6)
            writes.append(write_time / 1e6)

    # The recorder only handles this extra sample, outside all latency timings.
    with observe_storage(c) as (url, observed):
        c.start_web(4, [url])
        assert c.api(4, "GET", path) == case
        status, before, _ = c.kv("GET", "archive")
        assert status == 200
        observed.clear()
        for _ in range(3):
            assert c.api(4, "GET", path) == case
        update = {"uid": case["uid"], "version": case["version"], "timenode": "Final"}
        saved = c.api(4, "PUT", "case", update, rid="bench-wire")
        c.stop(4)
        uploads = [r for r in observed if r.method != "GET"]
        assert len(uploads) == 1 and c.api(3, "GET", path) == saved
        status, after, h = c.kv("GET", "archive")
        upload = uploads[0]
        assert status == 200 and h["ETag"] == upload.result_etag
        changes = [(i // 4096, after[i:i+4096]) for i in range(0, len(after), 4096)
                   if after[i:i+4096] != before[i:i+4096]]
        if upload.method == "PATCH":
            assert upload.body == delta(len(after), changes)
        else:
            assert upload.method == "PUT" and upload.body == after
        connections = len({r.connection for r in observed})
        trace = (f"{upload.method} {len(upload.body):,} B; {len(changes)}/{(len(after)+4095)//4096} blocks changed; "
                 f"{connections} TLS connections for {len(observed)} storage requests")

    def summary(values):
        p95 = sorted(values)[math.ceil(.95 * len(values)) - 1]
        return f"{statistics.median(values):.2f}/{p95:.2f} ms"
    return f"GET {summary(reads)}, save {summary(writes)}; {trace}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="current Release build with server and archive-node")
    parser.add_argument("--baseline", type=Path, help="pre-optimization build; also tests new frontend with old voters")
    parser.add_argument("--samples", type=int, default=32)
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("--samples must be positive")
    build = args.build.resolve()
    suffix = ".exe" if os.name == "nt" else ""
    server, voter = "server" + suffix, "archive-node" + suffix
    variants = []
    if args.baseline:
        old = args.baseline.resolve()
        variants.extend([("before", old / voter, old / server), ("new frontend, old voters", old / voter, build / server)])
    variants.append(("current", build / voter, build / server))
    with tempfile.TemporaryDirectory(prefix="archive-bench-", dir=build) as temp:
        env = {k: v for k, v in os.environ.items() if not k.startswith("ARCHIVEDB_")}
        env.update(ARCHIVEDB_DATA_DIR=temp, ARCHIVEDB_ADMIN_PASSWORD=password)
        commands = "".join(f'select B{i:04d}\nmodify -client="张三"\n' for i in range(1000))
        seed = subprocess.run([variants[0][2], "--cli"], input=f"su root {password}\n{commands}quit\n",
                              env=env, text=True, capture_output=True, check=True)
        assert not seed.stdout.strip(), seed.stdout[:200]
        print(f"1,000 cases; loopback, three TLS voters, one client; 3 warmups + {args.samples} samples; median/p95")
        for label, node_bin, server_bin in variants:
            with cluster_fixture(node_bin, server_bin, build) as c:
                print(f"{label}: {measure(c, Path(temp) / 'data/archive.db', args.samples)}", flush=True)


if __name__ == "__main__":
    main()

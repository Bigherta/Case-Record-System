"""Exercise real TLS voters, separate disks, two archive frontends, and quorum loss."""
from concurrent.futures import ThreadPoolExecutor
from collections import namedtuple
import contextlib
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import uuid


secret = "ArchiveClusterTest_" + uuid.uuid4().hex
auth = {"Authorization": "Bearer " + secret}
password = "ClusterArchive739"
delta_type = "application/vnd.archivedb.block-delta.v1"
delta_headers = {"Content-Type": delta_type}


def wait(check, timeout=15):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            result = check()
            if result:
                return result
        except (OSError, http.client.HTTPException):
            pass
        time.sleep(0.05)
    raise AssertionError(f"timeout: {check}")


def request(port, method, path, data=None, headers=None, tls=None):
    conn = (http.client.HTTPSConnection("127.0.0.1", port, timeout=12, context=tls) if tls
            else http.client.HTTPConnection("127.0.0.1", port, timeout=12))
    try:
        conn.request(method, path, data, headers or {})
        res = conn.getresponse()
        return res.status, res.read(), res.headers
    finally:
        conn.close()


def ports(n):
    with contextlib.ExitStack() as stack:
        socks = [stack.enter_context(socket.socket()) for _ in range(n)]
        for sock in socks:
            sock.bind(("127.0.0.1", 0))
        return [sock.getsockname()[1] for sock in socks]


class Cluster:
    def __init__(self, folder, node_bin, server_bin):
        self.folder = folder
        self.node_bin, self.server_bin = node_bin, server_bin
        self.ports = ports(5)
        self.urls = [f"https://127.0.0.1:{p}" for p in self.ports[:3]]
        self.peers = ",".join(f"n{i}={url}" for i, url in enumerate(self.urls))
        self.fingerprint = hashlib.sha256(("archivedb-cluster-v1\n" + self.peers.replace(",", "\n")).encode()).hexdigest()
        self.cert, self.key = folder / "cert.pem", folder / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1",
                        "-keyout", self.key, "-out", self.cert], check=True, capture_output=True)
        self.tls = ssl.create_default_context(cafile=str(self.cert))
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("ARCHIVEDB_")}
        self.env.update(ARCHIVEDB_CLUSTER_TOKEN=secret, SSL_CERT_FILE=str(self.cert),
                        ARCHIVEDB_ADMIN_PASSWORD=password)
        self.procs = {}
        self.logs = []
        self.cookie = ""

    def launch(self, i, args, env):
        log = open(self.folder / f"process-{i}.log", "ab", buffering=0)
        self.logs.append(log)
        self.procs[i] = subprocess.Popen(args, env=env, stdout=log, stderr=log)

    def start_node(self, i):
        self.launch(i, [self.node_bin, "-id", f"n{i}", "-peers", self.peers, "-dir", self.folder / f"n{i}",
                        "-cert", self.cert, "-key", self.key], self.env)

    def stop(self, i):
        p = self.procs.pop(i)
        p.kill()
        p.wait(timeout=5)

    def status(self, i):
        code, data, _ = request(self.ports[i], "GET", "/v1/status", headers=auth, tls=self.tls)
        assert code == 200
        return json.loads(data)

    def leader(self):
        def find():
            for i in range(3):
                if i in self.procs and self.status(i)["role"] == "Leader":
                    return (i,)
        return wait(find)[0]

    def kv(self, method, key, data=None, *, node=None, expected=None, rid=None, extra=None):
        headers = dict(auth, **(extra or {}))
        if expected is not None:
            headers["If-Match"] = expected
            headers["Idempotency-Key"] = rid or uuid.uuid4().hex
        i = self.leader() if node is None else node
        return request(self.ports[i], method, "/v1/kv/" + key, data, headers, self.tls)

    def block(self, i, h):
        return request(self.ports[i], "GET", "/internal/block/" + h,
                       headers=dict(auth, **{"X-Archive-Cluster": self.fingerprint}), tls=self.tls)

    def start_web(self, i, urls=None):
        env = dict(self.env, ARCHIVEDB_CLUSTER_URLS=",".join(urls or self.urls), ARCHIVEDB_CLUSTER_CA=str(self.cert),
                   ARCHIVEDB_DATA_DIR=str(self.folder / f"web{i}"), ARCHIVEDB_BIND="127.0.0.1",
                   ARCHIVEDB_PORT=str(self.ports[i]))
        self.launch(i, [self.server_bin], env)
        wait(lambda: request(self.ports[i], "GET", "/health")[0] == 200)

    def api(self, i, method, path, data=None, *, rid=None, code=200):
        headers = {"Cookie": self.cookie, "Content-Type": "application/json"}
        if rid:
            headers["Idempotency-Key"] = rid
        status, body, response_headers = request(self.ports[i], method, "/api/" + path,
                                                None if data is None else json.dumps(data), headers)
        if code is None:
            return status, json.loads(body)
        assert status == code, (method, path, status, body)
        if "Set-Cookie" in response_headers:
            self.cookie = response_headers["Set-Cookie"].split(";")[0]
        return json.loads(body)

    def login(self, i):
        self.api(i, "POST", "login", {"user": "root", "password": password})

    def cases(self, i, number):
        return self.api(i, "GET", "cases?case_id=" + number)["cases"]


def concurrent_history(c, checker):
    leader = c.leader()
    def worker(client):
        history = []
        for i in range(8):
            start = time.monotonic_ns()
            code, data, headers = c.kv("GET", "history", node=leader)
            end = time.monotonic_ns()
            assert code in (200, 404)
            tag = headers["ETag"]
            history.append(dict(Client=client, Method="GET", Code=code, Seen=int(tag[1:-1]),
                                Value=data.decode(), Start=start, End=end))
            value = f"{client}:{i}"
            start = time.monotonic_ns()
            code, _, h = c.kv("PUT", "history", value.encode(), node=leader, expected=tag)
            end = time.monotonic_ns()
            assert code in (200, 412)
            history.append(dict(Client=client, Method="PUT", Code=code, Expected=int(tag[1:-1]),
                                Seen=int(h["ETag"][1:-1]), Value=value, Start=start, End=end))
        return history
    with ThreadPoolExecutor(max_workers=4) as pool:
        history = [op for batch in pool.map(worker, range(4)) for op in batch]
    successes = [op for op in history if op["Method"] == "PUT" and op["Code"] == 200]
    latest = max(successes, key=lambda op: op["Seen"])
    assert c.kv("GET", "history")[1].decode() == latest["Value"]
    if checker:
        subprocess.run([checker], input=json.dumps(history), text=True, check=True)


def delta(size, blocks=()):
    return size.to_bytes(4, "big") + b"".join(i.to_bytes(4, "big") + data for i, data in blocks)


@contextlib.contextmanager
def observe_storage(c, drop_patch_reply=False):
    """Record actual frontend requests; the real TLS leader still commits each one."""
    leader = c.leader()
    seen = []
    entry = namedtuple("Request", "connection method body request_id base result_etag")

    class Relay(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        disable_nagle_algorithm = True

        def forward(self):
            nonlocal drop_patch_reply
            body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
            headers = {k: self.headers[k] for k in ("Authorization", "Content-Type", "If-None-Match",
                        "If-Match", "Idempotency-Key") if k in self.headers}
            code, reply, h = request(c.ports[leader], self.command, self.path, body or None, headers, c.tls)
            seen.append(entry(self.client_address, self.command, body, headers.get("Idempotency-Key"),
                              headers.get("If-Match"), h.get("ETag")))
            if drop_patch_reply and self.command == "PATCH" and code == 200:
                drop_patch_reply = False
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            self.send_response_only(code)
            for k in ("ETag", "Content-Type", "Accept-Patch"):
                if k in h:
                    self.send_header(k, h[k])
            if code != 304:
                self.send_header("Content-Length", str(len(reply)))
            self.end_headers()
            self.wfile.write(reply)

        do_GET = do_PUT = do_PATCH = forward

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(("127.0.0.1", 0), Relay) as relay:
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(c.cert, c.key)
        relay.socket = tls.wrap_socket(relay.socket, server_side=True)
        thread = threading.Thread(target=relay.serve_forever)
        thread.start()
        try:
            yield f"https://127.0.0.1:{relay.server_port}", seen
        finally:
            relay.shutdown()
            thread.join()


def check_deltas(c):
    a, b = b"A" * 4096, b"B" * 4096
    base = a + b + b"end"
    key = "delta"
    def patch(body, tag, rid=None):
        return c.kv("PATCH", key, body, expected=tag, rid=rid, extra=delta_headers)

    assert patch(delta(0), '"0"')[0] == 404
    assert c.kv("PATCH", key, delta(0), extra=delta_headers)[0] == 428
    assert c.kv("PATCH", key, delta(0), expected='"0"')[0] == 415
    status, _, h = c.kv("PUT", key, base, expected='"0"')
    assert status == 200
    first = h["ETag"]
    status, _, h = c.kv("GET", key, extra={"If-None-Match": first})
    assert status == 304 and h["Accept-Patch"] == delta_type
    for bad in (b"\0\0", delta(len(base)) + b"\0", delta(len(base), [(0, a[:-1])]),
                delta(len(base), [(1, b), (0, a)]), delta(len(base), [(0, a), (0, a)]),
                delta(len(base), [(0xffffffff, b"")]), delta(len(base) + 1),
                delta(4 * 4096, [(2, a)])):
        assert patch(bad, first)[0] == 400
    assert patch(delta((32 << 20) + 1), first)[0] == 413
    code, read, h = c.kv("GET", key)
    assert (code, read, h["ETag"]) == (200, base, first)

    # Reuse an already published hash at another offset, then grow through
    # the old short tail, truncate at a block boundary, and finally to zero.
    change = delta(len(base), [(1, a)])
    code, _, h = patch(change, first, "replace")
    assert code == 200 and c.kv("GET", key)[1] == a + a + b"end"
    second = h["ETag"]
    for body, expected_value in [(delta(3*4096 + 1, [(2, b), (3, b"!")]), a + a + b + b"!"),
                                  (delta(4096), a), (delta(2, [(0, b"ab")]), b"ab"), (delta(0), b"")]:
        code, _, h = patch(body, h["ETag"])
        assert code == 200 and c.kv("GET", key)[:2] == (200, expected_value)
    assert patch(change, first)[0] == 412
    code, _, replay = patch(change, first, "replace")
    assert (code, replay["ETag"]) == (200, second)
    assert patch(delta(len(base)), first, "replace")[0] == 409
    assert c.kv("DELETE", key, expected=h["ETag"])[0] == 200
    assert patch(change, first)[0] == 412
    print("Delta: sparse replace, shared hashes, growth, short tails, truncation, tombstones and stale/replayed CAS verified; "
          "malformed or oversized patches left the original revision intact.")


def interrupted_upload(c, method):
    old = c.leader()
    key = "interrupted" + method
    prefix = b"P" * 4096
    status, _, headers = c.kv("PUT", key, prefix, expected='"0"')
    assert status == 200
    base = headers["ETag"]
    published = prefix + b"published"
    small = delta(len(published), [(1, b"published")]) if method == "PATCH" else published
    extra = delta_headers if method == "PATCH" else {}
    code, _, h = c.kv(method, key, small, expected=base, rid="confirmed", extra=extra)
    assert code == 200
    tag = h["ETag"]
    blocks = [hashlib.sha256(f"staging-{i}".encode()).digest() * 128 for i in range(512)]
    payload = delta(len(prefix) + 4096 * len(blocks), enumerate(blocks, 1)) if method == "PATCH" else prefix + b"".join(blocks)
    first = hashlib.sha256(blocks[0]).hexdigest()
    others = [i for i in range(3) if i != old]
    with ThreadPoolExecutor(max_workers=1) as pool:
        upload = pool.submit(c.kv, method, key, payload, expected=tag, node=old, extra=extra)
        wait(lambda: any(c.block(i, first)[0] == 200 for i in others))
        c.stop(old)
        try:
            assert upload.result()[0] != 200
        except (OSError, http.client.HTTPException):
            pass
    assert c.kv("GET", key)[:2] == (200, published)
    code, _, h = c.kv(method, key, small, expected=base, rid="confirmed", extra=extra)
    assert (code, h["ETag"]) == (200, tag)
    wait(lambda: all(c.block(i, first)[0] == 404 for i in others))
    c.start_node(old)
    wait(lambda: c.status(old)["applied"] >= c.status(c.leader())["applied"] - 2)
    wait(lambda: c.block(old, first)[0] == 404)
    assert c.kv("PUT", key, b"next", expected=tag)[0] == 200
    print(f"Interrupted {method}: killed leader after a remote block was durable but before publication; "
          "old value and receipt survived, unused block reclaimed, CAS from the old revision succeeded.")


def exercise(c, checker):
    for i in range(3):
        c.start_node(i)
    leader = c.leader()
    assert request(c.ports[leader], "GET", "/v1/status", tls=c.tls)[0] == 401
    assert c.kv("PUT", "blob", b"blind")[0] == 428
    blocks = [hashlib.sha256(str(i).encode()).digest() * 128 for i in range(30)]
    value = b"".join(blocks)
    code, _, h = c.kv("PUT", "blob", value, expected='"0"', rid="first")
    assert code == 200
    first = h["ETag"]
    assert c.kv("GET", "blob")[:2] == (200, value)
    assert c.kv("PUT", "blob", value, expected='"0"', rid="first")[2]["ETag"] == first
    assert c.kv("PUT", "blob", b"different", expected='"0"', rid="first")[0] == 409
    assert c.kv("PUT", "blob", b"stale", expected='"0"')[0] == 412
    distribution = [c.status(i)["local_blocks"] for i in range(3)]
    assert sum(distribution) == 2 * len(blocks) and all(0 < n < len(blocks) for n in distribution), distribution
    ring = sorted((hashlib.sha256(f"n{i}:{v}".encode()).hexdigest(), i) for i in range(3) for v in range(32))
    for block in blocks:
        h = hashlib.sha256(block).hexdigest()
        walk = [i for pos, i in ring if pos >= h] + [i for pos, i in ring if pos < h]
        owners = list(dict.fromkeys(walk))[:2]
        for i in range(3):
            code, body, _ = c.block(i, h)
            assert (code, body) == ((200, block) if i in owners else (404, b""))
    print(f"DHT: 30 distinct 4 KiB blocks, copies by voter {distribution}; all 90 owner/nonowner reads verified.")
    assert c.kv("PUT", "alias", value, expected='"0"')[0] == 200
    assert c.kv("DELETE", "blob", expected=first)[0] == 200
    assert c.kv("GET", "alias")[:2] == (200, value)
    alias = c.kv("GET", "alias")[2]["ETag"]
    assert c.kv("DELETE", "alias", expected=alias)[0] == 200
    wait(lambda: all(c.status(i)["local_blocks"] == 0 for i in range(3)))
    assert c.kv("PUT", "blob", b"ABA", expected='"0"')[0] == 412
    print("KV: CAS, durable duplicate receipts, tombstone ABA protection and last-reference block GC passed.")
    check_deltas(c)
    concurrent_history(c, checker)
    interrupted_upload(c, "PUT")
    interrupted_upload(c, "PATCH")

    # Seed a real standalone database, including a committed frame that is
    # still in the live source WAL. A second frontend has no local database.
    seed = c.folder / "web3"
    subprocess.run([c.server_bin, "--cli"], env=dict(c.env, ARCHIVEDB_DATA_DIR=str(seed)), check=True,
                   text=True, input=f"su root {password}\nselect Seed\nsnapshot create Before\nquit\n",
                   capture_output=True)
    with contextlib.closing(sqlite3.connect(seed / "data/archive.db")) as source:
        source.execute("PRAGMA wal_autocheckpoint=0")
        source.execute("INSERT INTO audit(actor,action) VALUES('root','seed-from-wal')")
        source.commit()
        c.start_web(3)
    c.start_web(4)
    c.login(3)
    assert c.api(4, "GET", "session")["user"] == "root"
    case = c.cases(4, "Seed")[0]
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(lambda i: c.api(i, "PUT", "case", dict(case, timenode=f"S{i}"),
                                                 code=None), (3, 4)))
    assert sorted(r[0] for r in results) == [200, 409], results
    case = c.cases(3, "Seed")[0]
    change = {"uid": case["uid"], "version": case["version"], "case_id": "Renamed"}
    # Send a real request but deliberately do not consume its reply. An
    # independent session view witnesses commit before the leader is killed.
    conn = http.client.HTTPConnection("127.0.0.1", c.ports[3], timeout=10)
    try:
        conn.request("PUT", "/api/case", json.dumps(change),
                     {"Cookie": c.cookie, "Content-Type": "application/json", "Idempotency-Key": "rename"})
        renamed = wait(lambda: c.cases(4, "Renamed"))[0]
        old = c.leader()
        offline_index = c.status(old)["applied"]
        c.stop(old)
    finally:
        conn.close()
    new = c.leader()
    assert new != old
    assert c.api(4, "PUT", "case", change, rid="rename") == renamed
    assert not c.cases(3, "Seed") and c.cases(3, "Renamed") == [renamed]
    c.api(4, "PUT", "case", dict(change, case_id="Another"), rid="rename", code=409)
    print(f"Archive: separate frontends returned 200/409; leader n{old} killed after an unread rename reply; "
          f"n{new} served the identical UID/version and the existing login.")
    assert c.kv("PUT", "duringFailure", value, expected='"0"')[0] == 200
    # Force compaction far past the disconnected voter's last index.
    for _ in range(175):
        assert c.kv("GET", "missing", node=new)[0] == 404
    def checkpointed(i):
        return any(json.loads(p.read_bytes())["Index"] > offline_index + 32
                   for p in (c.folder / f"n{i}" / "snapshots").glob("*/meta.json") if ".tmp" not in p.parent.name)
    wait(lambda: checkpointed(new))
    c.start_node(old)
    wait(lambda: c.status(old)["applied"] >= c.status(new)["applied"] - 2)
    wait(lambda: checkpointed(old))
    for block in blocks:
        h = hashlib.sha256(block).hexdigest()
        walk = [i for pos, i in ring if pos >= h] + [i for pos, i in ring if pos < h]
        if old in list(dict.fromkeys(walk))[:2]:
            wait(lambda: c.block(old, h)[:2] == (200, block))
    assert c.kv("GET", "duringFailure")[:2] == (200, value)
    print("Catch-up: rejoined voter crossed a compacted Raft log; writes made with one voter down are readable.")

    # Kill both followers, leaving the previous leader process alive.
    remaining = c.leader()
    other = [i for i in range(3) if i != remaining]
    for i in other:
        c.stop(i)
    assert c.kv("PUT", "minority", b"alone", expected='"0"', node=remaining)[0] == 503
    assert c.kv("PATCH", "archive", delta(0), expected='"0"', extra=delta_headers, node=remaining)[0] == 503
    assert c.kv("GET", "archive", node=remaining)[0] == 503
    c.api(4, "GET", "session", code=503)
    print("Quorum loss: the surviving former leader rejected PUT, PATCH and GET; cached archive read also returned 503.")
    # Full cold restart; the interrupted request must not be visible.
    for i in list(c.procs):
        c.stop(i)
    for i in range(3):
        c.start_node(i)
    c.leader()
    c.start_web(4)
    assert c.cases(4, "Renamed") == [renamed]
    assert c.kv("GET", "minority")[0] == 404
    code, image, _ = c.kv("GET", "archive")
    assert code == 200
    verify_db = c.folder / "verify.db"
    verify_db.write_bytes(image)
    with contextlib.closing(sqlite3.connect(verify_db)) as db:
        assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
        for action, count in [("update", 2), ("seed-from-wal", 1)]:
            assert db.execute("SELECT count(*) FROM audit WHERE action=?", (action,)).fetchone() == (count,)
    c.api(4, "POST", "snapshot", {"action": "restore", "id": "Before"})
    c.api(4, "GET", "session", code=401)
    c.login(4)
    assert not c.cases(4, "Renamed") and c.cases(4, "Seed")[0]["uid"] == renamed["uid"]
    print("Cold restart: integrity_check=ok, WAL seed retained, exactly one rename audit, snapshot restore revoked login.")

    with observe_storage(c, drop_patch_reply=True) as (url, requests):
        c.start_web(3, [url])
        case = c.cases(3, "Seed")[0]
        requests.clear()
        for _ in range(3):
            assert c.api(3, "GET", "case?uid=" + case["uid"]) == case
        assert len(requests) >= 3 and len({r.connection for r in requests}) == 1
        saved = c.api(3, "PUT", "case", dict(case, timenode="Retry"), rid="reconnect")
        c.stop(3)
        writes = [r for r in requests if r.method != "GET"]
        assert len(writes) == 2 and writes[0].method == "PATCH"
        assert writes[0].connection != writes[1].connection and writes[0][1:] == writes[1][1:]
        assert saved["version"] != case["version"] and c.cases(4, "Seed") == [saved]
        print("Frontend: warm queries reused one TLS socket; dropped a committed PATCH reply, "
              "reconnected with identical bytes, ID and If-Match and received the original ETag.")


@contextlib.contextmanager
def cluster_fixture(node_bin, server_bin, build_dir):
    with tempfile.TemporaryDirectory(prefix="raft-dht-", dir=build_dir) as folder:
        cluster = Cluster(Path(folder), node_bin, server_bin)
        try:
            yield cluster
        except BaseException:
            for path in sorted(Path(folder).glob("process-*.log")):
                print(path.name, path.read_text(errors="replace")[-2200:], file=sys.stderr)
            raise
        finally:
            for process in list(cluster.procs):
                cluster.stop(process)
            for log in cluster.logs:
                log.close()
        # A surviving quorum can mask a voter's race-detector exit.
        if "GORACE" in os.environ:
            for path in Path(folder).glob("process-*.log"):
                log = path.read_text(errors="replace")
                if "WARNING: DATA RACE" in log:
                    raise AssertionError(f"{path.name}:\n{log}")


if __name__ == "__main__":
    with cluster_fixture(*(Path(p).resolve() for p in sys.argv[1:4])) as cluster:
        exercise(cluster, sys.argv[4] if len(sys.argv) > 4 else None)

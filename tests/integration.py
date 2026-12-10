"""Exercise real CLI, HTTPS handlers and process death against an isolated archive."""
import concurrent.futures
import contextlib
from datetime import date, timedelta
import hashlib
import http.client
import json
import os
from pathlib import Path
import socket
import sqlite3
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlencode

server = Path(sys.argv[1]).resolve()
build = Path(sys.argv[2]).resolve()
probe = server.with_name("storage_test" + server.suffix)
password = "TestArchive739"


class Client:
    def __init__(self, port, tls):
        self.port, self.tls, self.cookie = port, tls, ""

    def request(self, method, path, args=None, status=200):
        conn = http.client.HTTPSConnection("127.0.0.1", self.port, context=self.tls, timeout=20)
        try:
            body = None
            if args is not None:
                if method == "GET":
                    path += "?" + urlencode(args)
                else:
                    body = json.dumps(args)
            conn.request(method, "/api/" + path, body, {"Cookie": self.cookie, "Content-Type": "application/json"})
            response = conn.getresponse()
            data = json.loads(response.read())
            if status is not None:
                assert response.status == status, (method, path, response.status, data)
            if response.getheader("Set-Cookie"):
                value = response.getheader("Set-Cookie")
                assert all(attr in value for attr in ("HttpOnly", "Secure", "SameSite=Strict"))
                self.cookie = value.split(";")[0]
            return data if status is not None else response.status
        finally:
            conn.close()

    def login(self, user="root", pw=password):
        self.request("POST", "login", {"user": user, "password": pw})
        return self

    def snap(self, action, name, status=200):
        self.request("POST", "snapshot", {"action": action, "id": name}, status)

    def case(self, name):
        records = self.request("GET", "cases", {"case_id": name})["cases"]
        return records[0] if records else None

    def add(self, name, **fields):
        return self.request("POST", "cases", {"case_id": name, **fields}, 201)

    def edit(self, old, **fields):
        return self.request("PUT", "case", {"uid": old["uid"], "version": old["version"], **fields})


def run_cli(env, script):
    result = subprocess.run([server, "--cli"], input=script, text=True, capture_output=True, env=env, check=True)
    return result.stdout


def legacy_fixture(folder, env):
    folder.mkdir(parents=True)
    fields = ("Old", "委托人", "对方", "第三方", "一审")
    data = struct.pack("=241s241s241s241s53sB2x6i", *(x.encode() for x in fields),
                       0, 2020, 1, 2, 1900, 1, 1)
    assert len(data) == 1044
    (folder / "id_case").write_bytes(bytes(8) + struct.pack("=ii", -1, 1) + data + bytes(255 * 1044))
    (folder / "id_index").write_bytes(bytes(8) + struct.pack("=241s3xi", b"case_id", 8))
    digest = 5381
    for byte in b"sjtu_case_salt\0original":
        digest = (digest * 33 + byte) % 2**64
    (folder / "userData").write_bytes(bytes(8) + struct.pack("=121s3xi", str(digest).encode(), 7))
    before = {p: p.read_bytes() for p in folder.iterdir()}
    output = run_cli(dict(env, ARCHIVEDB_DATA_DIR=str(folder.parent)),
                     'su root original\nshow -name="委托人"\nselect Old\nmodify -case_id=Renamed -third_party=null\n'
                     'snapshot create First\nsu root original\nsnapshot restore First\nshow\nlogout\n'
                     'su root original\nshow -case_id=Renamed\nexit\n')
    assert output.splitlines() == ["Old\t委托人\t对方\t第三方\t2020-1-2\t1900-1-1\t一审\t未结案",
                                   "Invalid", "Invalid", "Renamed\t委托人\t对方\t\t2020-1-2\t1900-1-1\t一审\t未结案"], output
    assert all(p.read_bytes() == content for p, content in before.items())
    print("Legacy case and password migrated without modifying original files; CLI restore cleared nested logins.")


def mixed_account_merge(folder, env):
    env = dict(env, ARCHIVEDB_DATA_DIR=str(folder))
    path = folder / "data" / "archive.db"
    admin = f"su root {password}\n"

    def cli(commands, expected=""):
        output = run_cli(env, commands + "quit\n")
        assert output == expected, (commands, output)

    def seed(**accounts):
        subprocess.run([probe, "--account-fixture", path], env=env,
                       input=json.dumps(accounts), text=True, check=True)

    def proof_rows(user):
        with contextlib.closing(sqlite3.connect(path)) as db:
            return {(s, h): group for s, h, group in db.execute(
                "SELECT salt,digest,class_id FROM credential_equivalence WHERE user_id=?", (user,))}

    def only_old_pair(user):
        rows = proof_rows(user)
        assert set(rows) == {(r["salt"], r["hash"]) for r in (base, old)}
        assert len(set(rows.values())) == 1

    def old_password_p():
        salt = os.urandom(24).hex()
        digest = hashlib.pbkdf2_hmac("sha256", b"PassP", salt.encode(), 210000)
        return {"salt": salt, "hash": digest.hex(), "level": 1, "version": os.urandom(24).hex()}

    cli("")
    base, old = old_password_p(), old_password_p()
    # Deliberately share fixture verifiers across UserIDs: evidence for 'other' must stay private to it.
    seed(mixed=base, other=base, chain=base)
    cli(admin + "snapshot create Base\n")
    seed(mixed=old, other=old, chain=old)
    cli(admin + "snapshot create OldRebuild\nsnapshot restore Base\n")
    cli(admin + "passwd other PassP\nsnapshot create OtherProof\nsnapshot restore Base\n")
    cli(admin + "passwd mixed PassQ\nsnapshot create Changed\n")
    cli(admin + "snapshot merge OldRebuild\n", "Invalid\n")
    # A process dies after writing proof rows and account pages but before committing.
    crash = subprocess.run([probe, "--crash", path.parent, "80", "adminpasswd", "mixed", "PassP"], env=env)
    assert crash.returncode == 80 and not proof_rows("mixed")
    cli(admin + "snapshot merge OldRebuild\n", "Invalid\n")

    cli(admin + "snapshot restore Base\n")
    cli(admin + "userdel mixed\nuseradd mixed PassP 1\n")
    assert len(proof_rows("mixed")) == 3  # the committed account already proved equality, before snapshot creation
    cli(admin + "snapshot create Rebuilt\nsnapshot restore Changed\n")

    # A v1 archive has exactly these pages and roots, but no cross-snapshot proof table.
    legacy = folder / "v1" / "data" / "archive.db"
    legacy.parent.mkdir(parents=True)
    with contextlib.closing(sqlite3.connect(path)) as db, contextlib.closing(sqlite3.connect(legacy)) as copy:
        db.backup(copy)
        copy.executescript("BEGIN; DROP TABLE credential_equivalence; PRAGMA user_version=1; COMMIT;")
    legacy_env = dict(env, ARCHIVEDB_DATA_DIR=str(legacy.parent.parent))
    assert run_cli(legacy_env, admin + "snapshot delete Rebuilt\nsnapshot merge OldRebuild\nquit\n") == ""

    # Remove the sole witness, then reopen the database. 'mixed' has never logged in.
    cli(admin + "snapshot delete Rebuilt\n")
    only_old_pair("mixed")
    cli(admin + "snapshot merge OldRebuild\n")
    cli("su mixed PassQ\n")
    cli("su mixed PassP\n", "Invalid\n")
    cli(admin + "snapshot restore OldRebuild\n")
    cli("su mixed PassQ\n", "Invalid\n")
    cli("su mixed PassP\n")
    print("After deleting Rebuilt and reopening, Changed -> merge OldRebuild: Q only; source restore: P only.")

    # A different UserID has no prior proof. Establish its link using two separate witnesses.
    cli(admin + "snapshot restore Changed\n")
    cli(admin + "passwd chain PassQ\nsnapshot create ChainChanged\n")
    cli(admin + "snapshot merge OldRebuild\n", "Invalid\n")
    middle = old_password_p()
    seed(chain={**middle, "merge_checks": {base["salt"]: base["hash"]}})
    cli(admin + "snapshot create LinkA\n")
    seed(chain={**middle, "merge_checks": {old["salt"]: old["hash"]}})
    cli(admin + "snapshot create LinkB\nsnapshot restore ChainChanged\n")
    cli(admin + "snapshot delete LinkA\nsnapshot delete LinkB\nsnapshot delete OtherProof\nsnapshot delete Base\n")
    only_old_pair("chain")  # includes Base, now an unnamed LCA
    cli(admin + "snapshot merge OldRebuild\n")
    cli("su chain PassQ\n")
    cli("su chain PassP\n", "Invalid\n")
    cli(admin + "snapshot delete OldRebuild\n")
    assert not proof_rows("chain") and not proof_rows("mixed")
    print("Proofs: uncommitted password change rolled back; v1 backfill preceded deletion. Two deleted witnesses "
          "left only the two reachable endpoints; losing the second endpoint reclaimed the class.")


def concurrent_clients(port, tls):
    count, iterations = 16, 16
    start_together = threading.Barrier(count)
    clients = [Client(port, tls).login("lawyer", "lawpass") for _ in range(count)]
    records = [client.add(f"Concurrent{i}") for i, client in enumerate(clients)]

    def exercise(i):
        current = records[i]
        start_together.wait(timeout=15)
        for j in range(iterations):
            current = clients[i].edit(current, timenode=str(j))
            assert clients[i].case(current["case_id"]) == current
        return current

    start = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(count) as pool:
        records = list(pool.map(exercise, range(count)))
    elapsed = time.monotonic() - start
    completed = count * iterations * 2
    print(f"{count} concurrent HTTPS sessions: {completed} updates/exact lookups in {elapsed:.2f}s "
          f"({completed / elapsed:.0f} requests/s, new TLS connection per request).")
    for client, record in zip(clients, records):
        client.request("DELETE", "case", record)


def main(folder):
    key, cert = folder / "key.pem", folder / "cert.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1",
                    "-keyout", key, "-out", cert], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    tls = ssl.create_default_context(cafile=str(cert))
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, ARCHIVEDB_DATA_DIR=str(folder), ARCHIVEDB_TLS_KEY=str(key), ARCHIVEDB_TLS_CERT=str(cert),
               ARCHIVEDB_BIND="0.0.0.0", ARCHIVEDB_PORT=str(port), ARCHIVEDB_ADMIN_PASSWORD=password)
    legacy_fixture(folder / "legacy" / "data", env)
    mixed_account_merge(folder / "mixed", env)
    clean = dict(env, ARCHIVEDB_DATA_DIR=str(folder / "cli"))
    del clean["ARCHIVEDB_ADMIN_PASSWORD"]
    assert run_cli(clean, 'su root 88888888\nselect X\nmodify -client="张三"\nshow -name="张"\n'
                   'show 01\nshow\t0\npasswd root bad!\ncase delete\nshow\n') == "\nInvalid\nInvalid\nInvalid\n\n"
    damaged = folder / "broken" / "data"
    damaged.mkdir(parents=True)
    (damaged / "id_index").write_bytes(b"missing data file")
    rejected = subprocess.run([server, "--cli"], env=dict(env, ARCHIVEDB_DATA_DIR=str(damaged.parent)),
                              input="exit\n", text=True, capture_output=True)
    assert rejected.returncode != 0 and "未导入" in rejected.stderr
    process = subprocess.Popen([server], env=env, stdout=subprocess.PIPE, text=True)
    try:
        assert "https://0.0.0.0:" in process.stdout.readline()
        root = Client(port, tls).login()
        guest = Client(port, tls)
        guest.request("GET", "cases", status=401)
        root.request("POST", "users", {"user": "lawyer", "password": "lawpass", "level": 1})
        guest.login("lawyer", "lawpass")
        guest.snap("create", "Denied", 403)
        case = root.add("FileA", client="甲律师", third_party="第三方", assign_date="2020-1-2", judge_date="2020-1-3")
        request = {"uid": case["uid"], "version": case["version"], "timenode": "一审"}
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            statuses = sorted(pool.map(lambda c: c.request("PUT", "case", request, None), [root, guest]))
        assert statuses == [200, 409], statuses
        root.add("Taken")
        c = root.case("FileA")
        root.request("PUT", "case", dict(request, version=c["version"], case_id="Taken"), 409)
        c = guest.edit(c, case_id="Renamed", third_party=None, assign_date=None, judge_date=None)
        assert not root.case("FileA") and c["uid"] == case["uid"] and root.case("Renamed") == c
        assert c["third_party"] is None and c["judge_date"] is None and c["assign_date"] is None
        assert root.request("GET", "cases", {"name": "律师"})["cases"] == [c]
        assert root.request("GET", "cases", {"name": "三方"})["cases"] == []
        assert root.request("GET", "cases", {"case_id": "Renamed", "dis_time": "365"})["cases"] == []
        page = root.request("GET", "cases", {"limit": "1"})
        next_page = root.request("GET", "cases", {"limit": "1", "cursor": page["next"]})
        assert len(next_page["cases"]) == 1 and next_page["cases"] != page["cases"]
        selected = guest.request("POST", "select", {"case_id": "Taken"})
        assert selected["selected"] == "Taken"
        guest.edit(selected, timenode="执行")
        guest.request("PUT", "case", {"case_id": "Taken", "timenode": "二审"}, 428)
        recent = [
            root.add("FilterZ", client="赵顾问", judge_date=str(date.today() - timedelta(days=5)), is_closed=True),
            root.add("FilterA", counterpart="钱顾问", judge_date=str(date.today()), is_closed=True),
            root.add("FilterM", third_party="孙顾问", judge_date=str(date.today() - timedelta(days=2)), is_closed=True),
        ]
        for filters in ({"name": "顾问"}, {"dis_time": "6"}, {"name": "顾问", "dis_time": "6", "closed": "1"}):
            query = dict(filters, limit="1")
            names = []
            while True:
                page = root.request("GET", "cases", query)
                names.extend(c["case_id"] for c in page["cases"])
                if not page["next"]:
                    break
                query["cursor"] = page["next"]
            assert names == ["FilterA", "FilterM", "FilterZ"], (query, names)
        for item in recent:
            root.request("DELETE", "case", item)
        guest.request("POST", "logout")
        assert root.case("Renamed") and root.request("GET", "session")["level"] == 7
        print("HTTPS LAN clients: isolated logins, privilege checks, 200/409 concurrent save, rename, nullable dates and pagination.")
        concurrent_clients(port, tls)

        root.add("WillDelete")
        original_x = root.add("X", client="重建当事人")
        before_rename = root.add("OldNumber", client="原当事人")
        root.snap("create", "Base")
        root.request("DELETE", "case", original_x)
        rebuilt_x = root.add("X", client="重建当事人")
        assert rebuilt_x["uid"] != original_x["uid"]
        moved = root.edit(before_rename, case_id="NewNumber")
        reused_number = root.add("OldNumber", client="另一份卷宗")
        root.edit(root.case("Renamed"), client="左支")
        root.edit(root.case("WillDelete"), client="修改")
        root.add("OnlyLeft")
        root.request("POST", "users", {"user": "leftuser", "password": "leftpass", "level": 1})
        root.snap("create", "Left")
        root.snap("restore", "Base")
        root.request("GET", "cases", status=401)
        root.login()
        root.request("DELETE", "case", before_rename)
        root.snap("create", "DropOriginal")
        root.snap("restore", "Base")
        root.login()
        root.snap("delete", "Base")
        root.edit(root.case("Taken"), client="右支")
        root.request("DELETE", "case", original_x)
        root.request("DELETE", "case", before_rename)
        current_rebuild = root.add("OldNumber", client="原当事人")
        root.request("DELETE", "case", root.case("WillDelete"))
        root.add("OnlyRight")
        root.snap("create", "Right")
        other = Client(port, tls).login()
        root.snap("merge", "Left")
        for client in [root, other]:
            client.request("GET", "session", status=401)
        root.login()
        assert root.case("X") is None, "merge resurrected X from the rebuilt source record"
        assert root.request("GET", "cases", {"name": "重建当事人"})["cases"] == []
        assert root.case("NewNumber")["uid"] == moved["uid"]
        root.request("GET", "case", {"uid": current_rebuild["uid"]}, 404)
        assert root.case("OldNumber")["uid"] == reused_number["uid"]
        assert root.case("Renamed")["client"] == "左支" and root.case("Taken")["client"] == "右支"
        assert not root.case("WillDelete") and root.case("OnlyRight") and root.case("OnlyLeft")
        guest.login("leftuser", "leftpass")
        root.snap("create", "Merged")
        root.snap("merge", "DropOriginal")
        root.login()
        assert root.case("NewNumber") is None and root.case("OldNumber")["uid"] == reused_number["uid"]
        root.snap("restore", "Left")
        root.login()
        assert root.case("X") == rebuilt_x, "restoring the source must recover its original UID and version"
        assert root.case("NewNumber") == moved and moved["uid"] == before_rename["uid"]
        assert root.case("WillDelete") and not root.case("OnlyRight") and root.case("Taken")["client"] == ""
        root.snap("merge", "Right")
        root.login()
        assert root.case("X") is None
        root.request("GET", "case", {"uid": rebuilt_x["uid"]}, 404)
        assert root.case("NewNumber") == moved and root.case("OldNumber") == reused_number
        print("Rebuilt X: absent after merge in both directions; source restore recovered its UID and version. "
              "Rename and independent reuse of the old number both survived.")
        root.snap("restore", "Merged")
        root.login()
        print("Deleted LCA retained; three-way merge preserved disjoint edits, deletions, accounts and source snapshot.")

        root.edit(root.case("Taken"), counterpart="左")
        root.add("Unmerged")
        root.snap("create", "Conflict")
        root.snap("restore", "Merged")
        root.login()
        root.edit(root.case("Taken"), counterpart="右")
        root.snap("merge", "Conflict", 409)
        assert not root.case("Unmerged") and root.case("Taken")["counterpart"] == "右"
        root.snap("restore", "Merged")
        root.login()
        root.add("Unmerged")
        root.snap("merge", "Conflict", 409)
        assert root.case("Taken")["counterpart"] == ""
        assert run_cli(env, f"su root {password}\nsnapshot merge Conflict\nexit\n") == "Invalid\n"
        print("Dual edit and duplicate case number rejected atomically; unsuccessful CLI merge printed Invalid.")

        root.snap("create", "AccountBase")
        def add_account(pw):
            root.request("POST", "users", {"user": "duplicate", "password": pw, "level": 1})
        def change_account(pw):
            user = Client(port, tls).login("leftuser", "leftpass")
            other = Client(port, tls).login("leftuser", "leftpass")
            user.request("POST", "passwd", {"old_password": "leftpass", "new_password": pw})
            assert user.request("GET", "session")["user"] == "leftuser"
            other.request("GET", "session", status=401)
        def check_password(accepted, rejected, level=1):
            client = Client(port, tls).login("leftuser", accepted)
            assert client.request("GET", "session")["level"] == level
            client.request("POST", "login", {"user": "leftuser", "password": rejected}, 401)

        root.request("DELETE", "users", {"user": "leftuser"})
        root.request("POST", "users", {"user": "leftuser", "password": "leftpass", "level": 1})
        root.snap("create", "RebuiltP")
        root.snap("restore", "AccountBase")
        root.login()
        change_account("ChangedQ")
        root.snap("create", "ChangedQ")
        root.snap("merge", "RebuiltP")
        root.login()
        check_password("ChangedQ", "leftpass")
        root.snap("restore", "RebuiltP")
        root.login()
        check_password("leftpass", "ChangedQ")
        assert run_cli(env, f"su root {password}\nsnapshot merge ChangedQ\nquit\n") == ""
        check_password("ChangedQ", "leftpass")
        root.login()
        root.snap("restore", "AccountBase")
        root.login()
        print("Rebuilt account: either merge direction accepts only Q; restoring the rebuilt source accepts only P.")

        root.request("DELETE", "users", {"user": "leftuser"})
        root.request("POST", "users", {"user": "leftuser", "password": "leftpass", "level": 7})
        root.snap("merge", "ChangedQ", 409)
        check_password("leftpass", "ChangedQ", level=7)
        root.snap("restore", "AccountBase")
        root.login()
        # Both branches really changed P, even if the new passwords happen to agree.
        assert run_cli(env, f"su root {password}\npasswd leftuser ChangedQ\nsnapshot merge ChangedQ\nquit\n") == "Invalid\n"
        check_password("ChangedQ", "leftpass")
        root.snap("restore", "AccountBase")
        root.login()

        add_account("LeftPass")
        change_account("LeftChange")
        root.snap("create", "AccountLeft")
        root.snap("restore", "AccountBase")
        root.login()
        add_account("RightPass")
        root.snap("merge", "AccountLeft", 409)
        Client(port, tls).login("duplicate", "RightPass")
        root.snap("restore", "AccountBase")
        root.login()
        change_account("RightChange")
        root.snap("merge", "AccountLeft", 409)
        check_password("RightChange", "LeftChange")
        root.request("POST", "login", {"user": "duplicate", "password": "LeftPass"}, 401)
        root.request("DELETE", "users", {"user": "leftuser"})
        root.snap("merge", "AccountLeft")
        root.login()
        Client(port, tls).login("duplicate", "LeftPass")
        root.request("POST", "login", {"user": "leftuser", "password": "LeftChange"}, 401)
        print("Account merge: privilege/password conflict and dual edits (same or different new passwords) "
              "rejected atomically; deletion still won.")

        before = root.add("CrashA", client="before")
        root.snap("create", "Safe")
        path = folder / "data" / "archive.db"
        def log():
            with contextlib.closing(sqlite3.connect(path)) as con:
                assert con.execute("pragma integrity_check").fetchone() == ("ok",)
                return con.execute("select id,actor,action from audit order by id").fetchall()
        initial = log()
        for exit_code in (80, 81, 82):
            with contextlib.closing(sqlite3.connect(path)) as con:
                assert con.execute("pragma wal_checkpoint(TRUNCATE)").fetchone()[0] == 0
            result = subprocess.run([probe, "--crash", path.parent, str(exit_code)], env=env)
            assert result.returncode == exit_code, result.returncode
            if exit_code == 80:
                wal = Path(str(path) + "-wal").read_bytes()
                frame_size = 24 + int.from_bytes(wal[8:12], "big")
                assert len(wal) >= 32 + frame_size and (len(wal) - 32) % frame_size == 0
                assert wal[-frame_size + 4:-frame_size + 8] == bytes(4), "last WAL frame was committed"
            if exit_code != 82:
                assert root.case("CrashA") == before and not root.case("CrashB") and log() == initial
            else:
                assert not root.case("CrashA") and root.case("CrashB")["client"] == "changed"
                assert log()[:-1] == initial
            names = run_cli(env, f'su root {password}\nshow -name="before"\nshow -name="changed"\nquit\n')
            lines = names.splitlines()
            assert len(lines) == 2
            if exit_code == 82:
                assert lines[0] == "" and lines[1].startswith("CrashB\tchanged\t"), names
            else:
                assert lines[0].startswith("CrashA\tbefore\t") and lines[1] == "", names
        process.kill()
        process.wait(timeout=10)
        # Open the actual journal with a fresh process, not an existing buffer pool.
        output = run_cli(env, f'su root {password}\nshow -case_id=CrashB\nsnapshot restore Safe\n'
                         f'su root {password}\nshow -case_id=CrashA\nexit\n')
        assert "CrashB\tchanged" in output and "CrashA\tbefore" in output and "Invalid" not in output
        assert log()[:len(initial)] == initial
        for code in (81, 82):
            result = subprocess.run([probe, "--crash", path.parent, str(code), "restore", "Left"], env=env)
            assert result.returncode == code
            script = f"su root {password}\nshow -case_id=WillDelete\nexit\n"
            current = run_cli(env, script)
            assert ("WillDelete\t修改" in current) == (code == 82), current
        assert run_cli(env, f"su root {password}\nsnapshot restore Right\nquit\n") == ""
        before_merge = log()
        for code in (80, 82):
            result = subprocess.run([probe, "--crash", path.parent, str(code), "merge", "Left"], env=env)
            assert result.returncode == code
            current = run_cli(env, f"su root {password}\nshow -case_id=OnlyLeft\nshow -case_id=Renamed\n"
                                   "su leftuser leftpass\nquit\n")
            applied = code == 82
            assert ("OnlyLeft\t" in current) == applied and ("Renamed\t左支" in current) == applied
            assert ("Invalid\n" in current) != applied, current
            history = log()
            if applied:
                assert history[:-1] == before_merge and history[-1][1:] == ("root", "snapshot merge Left")
            else:
                assert history == before_merge
        print("Process death with uncommitted WAL frames and before commit: old state; after durable commit: new state. "
              "Fresh restart, primary/secondary indexes, restore, merge and audit verified.")
    finally:
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=10)


with tempfile.TemporaryDirectory(dir=build, prefix="archive-integration-") as tmp:
    main(Path(tmp))

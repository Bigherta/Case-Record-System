"""Exercise both setup paths on a disposable Windows runner with no existing installation."""
import argparse
from contextlib import contextmanager
import hashlib
from http.cookiejar import CookieJar
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
from urllib.error import URLError
from urllib.request import build_opener, HTTPCookieProcessor, ProxyHandler, Request, urlopen
import winreg
import zipfile


OLD_ZIP = "https://github.com/Bigherta/Case-Record-System/releases/download/v1.0.0/App.zip"
OLD_SHA256 = "51fa4fdc7be896f1d96a883ce3a1e65c3abb10768f4def1f717acf7b64c27a23"
PRODUCT = "卷宗数据库管理系统"
UNINSTALL = rf"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{PRODUCT}_is1"
BASE = "http://127.0.0.1:8081"


def installed():
    entries = []
    for hive in (winreg.HKEY_LOCAL_MACHINE, winreg.HKEY_CURRENT_USER):
        for view in (winreg.KEY_WOW64_32KEY, winreg.KEY_WOW64_64KEY):
            try:
                with winreg.OpenKey(hive, UNINSTALL, 0, winreg.KEY_READ | view) as entry:
                    location = winreg.QueryValueEx(entry, "InstallLocation")[0]
                    version = winreg.QueryValueEx(entry, "DisplayVersion")[0]
                    entries.append((hive, view, Path(location), version))
            except FileNotFoundError:
                pass
    return entries


def setup(exe, *args):
    subprocess.run([exe, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/SP-", *args],
                   check=True, timeout=120)


def uninstall():
    # Use the same command as Windows Apps & features; Inno may change the
    # uninstaller's filename on upgrade, even when the install path is reused.
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, UNINSTALL, 0,
                        winreg.KEY_READ | winreg.KEY_WOW64_32KEY) as entry:
        command = winreg.QueryValueEx(entry, "UninstallString")[0]
    subprocess.run(command + " /VERYSILENT /SUPPRESSMSGBOXES /NORESTART", check=True, timeout=120)


def unpack(archive, dest):
    with zipfile.ZipFile(archive) as z:
        assert {i.filename for i in z.infolist() if not i.is_dir()} == {
            "App/CaseDataSystemSetup.exe", "App/用户须知.md"}
        exe = dest / "CaseDataSystemSetup.exe"
        dest.mkdir()
        exe.write_bytes(z.read("App/CaseDataSystemSetup.exe"))
        assert z.read("App/用户须知.md")
        return exe


@contextmanager
def running(directory, env):
    opener = build_opener(ProxyHandler({}), HTTPCookieProcessor(CookieJar()))
    proc = subprocess.Popen([directory / "server.exe"], cwd=directory, env=env)
    try:
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"installed server exited: {proc.returncode:#x}")
            try:
                with opener.open(BASE + "/health", timeout=1) as r:
                    if json.load(r)["ok"]:
                        break
            except (OSError, URLError):
                time.sleep(.2)
        else:
            raise RuntimeError("installed server did not become healthy")
        with opener.open(BASE + "/", timeout=5) as r:
            assert b"<html" in r.read().lower()

        def api(method, path, data=None):
            req = Request(BASE + "/api/" + path, method=method, headers={"Content-Type": "application/json"},
                          data=None if data is None else json.dumps(data, ensure_ascii=False).encode("utf-8"))
            with opener.open(req, timeout=10) as r:
                return json.load(r)
        yield api
    finally:
        proc.terminate()
        proc.wait(timeout=10)


def exercise(archive, version, temp):
    data = Path(os.environ["LOCALAPPDATA"]) / "CaseDataSystem"
    if installed() or data.exists():
        raise RuntimeError("use a disposable Windows runner without a previous install or user data")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ARCHIVEDB_")}
    # No compiler, OpenSSL or vcpkg directories in PATH: only shipped DLLs may satisfy non-system imports.
    windows = Path(os.environ["SystemRoot"])
    env["PATH"] = os.pathsep.join(map(str, [windows / "System32", windows]))
    current = unpack(archive, temp / "new")
    with urlopen(OLD_ZIP, timeout=60) as res:
        old_bytes = res.read()
    assert hashlib.sha256(old_bytes).hexdigest() == OLD_SHA256
    old_zip = temp / "v1.zip"
    old_zip.write_bytes(old_bytes)
    previous = unpack(old_zip, temp / "old")
    directory = temp / "Case Data System"
    identity = (winreg.HKEY_LOCAL_MACHINE, winreg.KEY_WOW64_32KEY, directory)

    setup(current, f"/DIR={directory}")
    assert installed() == [(*identity, version)], installed()
    with running(directory, dict(env, ARCHIVEDB_DATA_DIR=str(temp / "fresh"), ARCHIVEDB_ADMIN_PASSWORD="Fresh7421")) as api:
        assert api("POST", "login", {"user": "root", "password": "Fresh7421"})["ok"]
        assert not api("GET", "cases")["cases"]
    subprocess.run([directory / "archive-node.exe", "-h"], env=env, check=True, timeout=10)
    uninstall()
    assert not installed()
    print("Clean install: shipped server, web UI, voter and login work without the build toolchain.", flush=True)

    setup(previous, f"/DIR={directory}")
    assert installed() == [(*identity, "1.0.0")], installed()
    login = {"user": "root", "password": "Upgrade7421"}
    case_id = "ReleaseUpgrade"
    with running(directory, env) as api:
        assert api("POST", "login", dict(login, password="88888888"))["ok"]
        assert api("POST", "passwd", {"old_password": "88888888", "new_password": login["password"]})["ok"]
        assert api("POST", "login", login)["ok"]
        assert api("POST", "select", {"case_id": case_id})["ok"]
        assert api("PUT", "case", {"client": "张三"})["client"] == "张三"
        assert api("GET", "cases?case_id=" + case_id)["cases"][0]["client"] == "张三"
    folder = data / "Data"
    legacy = {name: (folder / name).read_bytes() for name in ("userData", "id_index", "id_case")}
    assert not (folder / "archive.db").exists()
    # No /DIR on upgrade: setup must discover v1's actual custom installation directory.
    setup(current)
    assert installed() == [(*identity, version)], installed()
    with running(directory, env) as api:
        assert api("POST", "login", login)["ok"]
        cases = api("GET", "cases?case_id=" + case_id)["cases"]
        assert len(cases) == 1 and cases[0]["client"] == "张三" and cases[0]["uid"]
    uninstall()
    assert not installed() and (folder / "archive.db").is_file()
    assert all((folder / name).read_bytes() == content for name, content in legacy.items())
    print("v1.0.0 upgrade: reused installation and uninstall identity; changed password and case survived; "
          "uninstall retained both the old files and the migrated database.", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app_zip", type=Path)
    parser.add_argument("version")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        exercise(args.app_zip, args.version, Path(temp))

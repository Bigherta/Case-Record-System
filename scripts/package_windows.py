"""Build the historical App.zip layout from a native MSYS2 UCRT64 Release build."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import zipfile


def copy_runtime_dlls(stage, objdump):
    """Follow PE imports from the same toolchain; leave Windows system DLLs to the OS."""
    pending = list(stage.glob("*.exe"))
    while pending:
        info = subprocess.check_output([objdump, "-p", pending.pop()])
        for raw in re.findall(rb"^\s*DLL Name: ([^\r\n]+)", info, re.MULTILINE):
            name = raw.strip().decode("ascii")
            dll = objdump.parent / name
            dest = stage / name
            if dll.is_file() and not dest.exists():
                shutil.copy2(dll, dest)
                pending.append(dest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    build = args.build.resolve()
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    version = re.search(r"^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)$", cache, re.MULTILINE)[1]
    if os.environ.get("GITHUB_REF", "").startswith("refs/tags/v") and os.environ["GITHUB_REF_NAME"] != "v" + version:
        parser.error(f"release tag must match the CMake version: v{version}")
    compiler = re.search(r"^CMAKE_CXX_COMPILER:FILEPATH=(.+)$", cache, re.MULTILINE)[1]
    objdump = Path(compiler).with_name("objdump.exe")
    iscc = shutil.which("ISCC.exe") or Path(os.environ["ProgramFiles(x86)"]) / "Inno Setup 6/ISCC.exe"
    installer = Path(__file__).resolve().parents[1] / "installer/installer.iss"
    with tempfile.TemporaryDirectory(dir=build, prefix="installer-") as temp:
        temp = Path(temp)
        stage = temp / "runtime"
        subprocess.run(["cmake", "--install", build, "--config", "Release", "--prefix", stage], check=True)
        if not (stage / "archive-node.exe").is_file():
            parser.error("configure with -DARCHIVEDB_BUILD_CLUSTER=ON to package the voter")
        copy_runtime_dlls(stage, objdump)
        subprocess.run([iscc, "/Qp", f"/DAppVersion={version}", f"/DPayload={stage}",
                        f"/O{temp}", installer], check=True)
        with zipfile.ZipFile(temp / "App.zip", "w", zipfile.ZIP_DEFLATED) as z:
            z.write(temp / "CaseDataSystemSetup.exe", "App/CaseDataSystemSetup.exe")
            z.write(stage / "doc/用户须知.md", "App/用户须知.md")
        args.output.mkdir(parents=True, exist_ok=True)
        shutil.move(str(temp / "App.zip"), str(args.output / "App.zip"))
        print(f"Packaged v{version}: {args.output / 'App.zip'}")


if __name__ == "__main__":
    main()

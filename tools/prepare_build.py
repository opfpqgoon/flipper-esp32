"""Verify and install the repository's locked Flipper build archives."""

import hashlib
import os
import platform
import shutil
import subprocess
import tempfile
import tomllib
from pathlib import Path
from urllib.parse import urlsplit
from urllib.request import urlopen


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verified_archive(entry, downloads):
    url = entry["url"]
    name = Path(urlsplit(url).path).name
    archive = downloads / name
    if archive.exists():
        if digest(archive) != entry["sha256"]:
            raise SystemExit(f"Checksum mismatch for {archive}. Remove it and rerun the build.")
        return archive

    downloads.mkdir(parents=True, exist_ok=True)
    print(f"Downloading {name}", flush=True)
    with tempfile.TemporaryDirectory(dir=downloads) as scratch:
        pending = Path(scratch) / name
        with urlopen(url, timeout=60) as response, pending.open("wb") as output:
            shutil.copyfileobj(response, output)
        if digest(pending) != entry["sha256"]:
            raise SystemExit(f"Checksum mismatch for download from {url}")
        pending.replace(archive)
    return archive


def prepare_sdk(home, archive, checksum):
    stamp = home / "current" / ".archive-sha256"
    if stamp.is_file() and stamp.read_text().strip() == checksum:
        return

    subprocess.run(
        ["ufbt-bootstrap", "--force", "update", "--hw-target", "f7", "--local", str(archive)],
        check=True,
    )
    stamp.write_text(checksum + "\n")


def prepare_toolchain(home, archive, host, version, checksum):
    directory = home / "toolchain" / host
    stamp = directory / ".archive-sha256"
    if stamp.is_file() and stamp.read_text().strip() == checksum:
        compiler = directory / "bin" / "arm-none-eabi-gcc"
        if compiler.is_file() and (directory / "VERSION").read_text().strip() == version:
            return

    directory.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory.parent) as scratch:
        # GNU tar preserves executable bits, symlinks and hard links in the verified archive.
        subprocess.run(
            ["tar", "-xzf", str(archive), "--strip-components=1", "-C", scratch],
            check=True,
        )
        extracted = Path(scratch)
        if (extracted / "VERSION").read_text().strip() != version:
            raise SystemExit("Compiler archive has an unexpected toolchain version")
        (extracted / ".archive-sha256").write_text(checksum + "\n")
        if directory.exists():
            shutil.rmtree(directory)
        extracted.rename(directory)


def main():
    lock_path = Path(__file__).with_name("flipper-build.lock")
    lock = tomllib.loads(lock_path.read_text())
    host = f"{platform.machine()}-{platform.system().lower()}"
    compiler = lock["toolchain"].get(host)
    if compiler is None:
        raise SystemExit("The locked toolchain supports x86_64 and aarch64 Linux, including WSL2.")

    home = Path(os.environ["UFBT_HOME"])
    downloads = home.parent / "downloads"
    sdk = lock["sdk"]
    sdk_path = verified_archive(sdk, downloads)
    compiler_path = verified_archive(compiler, downloads)
    prepare_sdk(home, sdk_path, sdk["sha256"])
    prepare_toolchain(home, compiler_path, host, lock["toolchain"]["version"], compiler["sha256"])
    # Run uFBT only after its SDK and compiler are present, using the locked compiler version.
    os.environ["FBT_TOOLCHAIN_VERSION"] = lock["toolchain"]["version"]
    subprocess.run(["ufbt"], check=True)


if __name__ == "__main__":
    main()

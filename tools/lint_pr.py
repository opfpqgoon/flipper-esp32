"""Lint changed blobs without checking out or executing pull request code."""

import ast
import os
from pathlib import PurePosixPath
import subprocess
import sys
import tomllib


def git(*args):
    return subprocess.check_output(["git", *args])


def main(base, head):
    changed = git(
        "diff", "--no-ext-diff", "--no-textconv", "--name-only", "-z",
        "--diff-filter=ACMRT", base, head,
    )
    failures = False
    for raw_path in filter(None, changed.split(b"\0")):
        path = os.fsdecode(raw_path)
        extension = PurePosixPath(path).suffix
        if extension not in {".py", ".fam", ".toml", ".lock"}:
            continue
        source = git("cat-file", "blob", f"{head}:{path}")
        try:
            if extension in {".py", ".fam"}:
                ast.parse(source, filename=path)
            else:
                tomllib.loads(source.decode("utf-8"))
        except (SyntaxError, ValueError) as error:
            print(f"{path!r}: {error.msg if isinstance(error, SyntaxError) else str(error)!r}")
            failures = True
    return int(failures)


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))

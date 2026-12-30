#!/usr/bin/env python3
"""Prints the license texts of the Rust crates in the Linux app."""
import json
import pathlib
import subprocess
import sys

metadata = json.loads(
    subprocess.check_output(
        ["cargo", "metadata", "--locked", "--format-version", "1"]
        + ["--filter-platform", "x86_64-unknown-linux-gnu", "--manifest-path", sys.argv[1]]
    )
)
for package in sorted(metadata["packages"], key=lambda package: package["name"]):
    if package["source"] is None:
        continue
    print(f"==== {package['name']} {package['version']}: {package['license']}\n")
    folder = pathlib.Path(package["manifest_path"]).parent
    names = ("LICENSE", "LICENCE", "COPYING", "NOTICE")
    texts = [path for path in sorted(folder.iterdir()) if path.is_file() and path.name.upper().startswith(names)]
    texts += sorted(folder.glob("fonts/*.txt"))  # The licenses of egui's fonts.
    for path in texts:
        print(path.read_text(errors="replace"))
    if not texts:
        assert "Apache-2.0" in package["license"], f"{package['name']} has no license text"
        print("Used under Apache-2.0, whose text is in this file under other crates.\n")

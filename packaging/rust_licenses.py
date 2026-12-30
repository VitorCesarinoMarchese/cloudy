#!/usr/bin/env python3
"""Prints the license texts of the Rust crates in the app for one target."""
import json
import pathlib
import subprocess
import sys

sys.stdout.reconfigure(encoding="utf-8")

metadata = json.loads(
    subprocess.check_output(
        ["cargo", "metadata", "--locked", "--format-version", "1"]
        + ["--filter-platform", sys.argv[2], "--manifest-path", sys.argv[1]]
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
        print(path.read_text(encoding="utf-8", errors="replace"))
    if not texts and "Apache-2.0" in package["license"]:
        print("Used under Apache-2.0, whose text is in this file under other crates.\n")
    elif not texts:
        # The Boost license asks for its text only next to source code.
        assert package["license"] == "BSL-1.0", f"{package['name']} has no license text"

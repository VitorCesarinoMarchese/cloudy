#!/usr/bin/env python3
"""Prints the license texts of Go and the Go modules in cloudy-link.
Usage: go_licenses.py MOD_FILE TAGS, in the folder link"""
import pathlib
import subprocess
import sys

sys.stdout.reconfigure(encoding="utf-8")

template = "{{with .Module}}{{if not .Main}}{{.Path}}\t{{.Version}}\t{{.Dir}}{{end}}{{end}}"
output = subprocess.check_output(
    ["go", "list", "-deps", "-modfile", sys.argv[1], "-tags", sys.argv[2], "-f", template, "."], text=True
)
root = subprocess.check_output(["go", "env", "GOROOT"], text=True).strip()
modules = sorted({tuple(line.split("\t")) for line in output.splitlines() if line})
for name, version, folder in [("Go", "", root), *modules]:
    print(f"==== {name} {version}\n")
    names = ("LICENSE", "LICENCE", "COPYING", "NOTICE", "PATENTS")
    paths = [path for path in sorted(pathlib.Path(folder).iterdir()) if path.is_file()]
    texts = [path for path in paths if path.name.upper().startswith(names)]
    assert texts, f"{name} has no license text"
    for path in texts:
        print(path.read_text(encoding="utf-8", errors="replace"))

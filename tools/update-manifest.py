#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Generate the release asset `latest.json` for the single-file updater.

Usage:
  python tools/update-manifest.py --dist dist --repo WooMonlee/SeedRecover \
      --version 1.0.1.74 --notes-url https://github.com/.../releases/tag/v1.0.1.74

Upload the resulting dist/latest.json together with:
  dist/SeedRecover-Portable.exe
  dist/SeedRecover-Portable-CLI.exe
  dist/SHA256SUMS.txt

The updater fetches:
  https://github.com/<repo>/releases/latest/download/latest.json
so the file must be an asset of every release.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def asset(dist: Path, name: str, repo: str, version: str) -> dict:
    path = dist / name
    if not path.is_file():
        raise SystemExit("missing asset: %s" % path)
    return {
        "name": name,
        "url": "https://github.com/%s/releases/download/v%s/%s"
               % (repo, version, name),
        "size": path.stat().st_size,
        "sha256": digest(path),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dist", default="dist")
    ap.add_argument("--repo", required=True,
                    help="owner/repository, e.g. WooMonlee/SeedRecover")
    ap.add_argument("--version", required=True,
                    help="internal four-part version, e.g. 1.0.1.74")
    ap.add_argument("--min-version", default="1.0.1.0")
    ap.add_argument("--notes-url", default="")
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    dist = Path(a.dist)
    out = Path(a.out) if a.out else dist / "latest.json"
    data = {
        "schema": 1,
        "version": a.version,
        "min_version": a.min_version,
        "channel": "stable",
        "notes_url": a.notes_url,
        "assets": {
            "portable_gui": asset(dist, "SeedRecover-Portable.exe",
                                  a.repo, a.version),
            "portable_cli": asset(dist, "SeedRecover-Portable-CLI.exe",
                                  a.repo, a.version),
        },
    }
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n",
                   encoding="utf-8", newline="\n")
    print("latest.json -> %s" % out)
    print("  version=%s gui=%d cli=%d" %
          (a.version, data["assets"]["portable_gui"]["size"],
           data["assets"]["portable_cli"]["size"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())

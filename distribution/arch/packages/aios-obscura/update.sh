#!/usr/bin/env bash
# Writes crates.list from the Cargo.lock of an Obscura source directory: update.sh DIRECTORY.
# To be run when the commit in PKGBUILD changes, which is a decision and never happens by itself.
set -euo pipefail
python3 -I - "${1:?directory of the source}/Cargo.lock" >"$(dirname "$0")/crates.list" <<'P'
import sys, tomllib
for p in tomllib.load(open(sys.argv[1], 'rb'))['package']:
    if p.get('source', '').startswith('registry+'):
        print(p['name'], p['version'], p['checksum'])
P

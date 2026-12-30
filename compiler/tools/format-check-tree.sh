#!/bin/bash
# format-check-tree.sh (#919) — `rae format --check` over the whole active tree
# before the compiler suite: lib/ and examples/ (legacy excluded; `.rae` AND
# `.raepack`, since the build preflight formats a project's pack too and 35
# packs had silently drifted while only `.rae` was checked), docs/, stress/ and
# tests/cases,
# minus the inputs that are deliberately non-canonical — the format fixtures
# (200-208, 568, 786, 810-813, 829, 830, 1055, 1091, 1267), the lexer fixtures whose token
# columns are the test (006, 015, 019) and the CRLF / missing-final-newline
# fixtures (345, 346, 348), and 1171, the error case for the removed `=>`
# alias binder. Fixtures that expect a parse error, OR are
# themselves over the 1,000-line cap (390, 850 — the cap's own regression
# tests, #982), do not parse/format and are skipped by the check itself (a
# parse error or an over-cap refusal under tests/cases is that fixture's own
# business); either one under lib/, examples/ or docs/ fails — a REAL source
# crossing the cap must fail this gate, not just the format preflight. Exits
# non-zero with the list of unformatted files and the repair command.
set -u
cd "$(dirname "$0")/.." || exit 1
BIN="${RAE_BIN:-bin/rae}"
# RAE_FORMAT_TREE_ROOT checks another tree (its lib, packages, examples, docs and stress only):
# compiler/tools/module-folder-tools-check.sh uses it on a small fixture
ROOT="${RAE_FORMAT_TREE_ROOT:-..}"
FILES=$({
  find "$ROOT/lib" "$ROOT/packages" "$ROOT/examples" \( -name '*.rae' -o -name '*.raepack' \) -type f \
    -not -path "$ROOT/examples/legacy/*" -not -path '*/.rae/*' \
    -not -path "$ROOT/examples/24_code_hybrid_hot_reload/scripts/*" 2>/dev/null
  [ -n "${RAE_FORMAT_TREE_ROOT:-}" ] || find tests/cases tests/checkTargets -name '*.rae' -type f -not -path '*/.rae/*'
  find "$ROOT/docs" "$ROOT/stress" \( -name '*.rae' -o -name '*.raepack' \) -type f 2>/dev/null
} | grep -vE 'tests/cases/(006_|015_|019_|20[0-8]_|345_|346_|348_|568_|786_|81[0-3]_|829_|830_|1055_|1091_|1171_|1267_)' | sort)
# a few hundred files at a time: a command line has a limit (32 KB on Windows)
JSON=$(mktemp)
trap 'rm -f "$JSON"' EXIT
printf '%s\n' "$FILES" | xargs -n 200 "$BIN" format --json --check > "$JSON" 2>/dev/null
python3 - "$JSON" <<'PY'
import json, sys
text = open(sys.argv[1], encoding="utf-8").read().strip()
r = []
while text:
    part, end = json.JSONDecoder().raw_decode(text)
    r += part
    text = text[end:].lstrip()
if not r:
    print("FAIL: format-check-tree: rae format answered nothing")
    sys.exit(1)
bad = []
for x in r:
    p = x["path"]
    if x["changed"]: bad.append((p, "not canonically formatted"))
    elif not x["ok"] and not p.startswith("tests/cases/"): bad.append((p, x.get("message", "error")))
if bad:
    print("FAIL: format-check-tree — %d file(s):" % len(bad))
    for p, m in bad: print("    %s: %s" % (p, m))
    print("    run: rae format .")
    sys.exit(1)
print("PASS: format-check-tree (%d files canonical)" % len(r))
PY

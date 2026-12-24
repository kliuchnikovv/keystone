#!/usr/bin/env bash
# Print the real test counts of the project.
#
# The numbers in the docs used to drift (the roadmap said "322 vitest / 349 host
# tests" when it was 578 / 500). This script is the answer to that: it runs
# the same commands CI runs and prints what came out, so a claim in a doc can
# always be checked against reality with one command.
#
#   scripts/test-counts.sh              # counts only (fast: uses the last run
#                                      # of vitest if there is one, otherwise
#                                      # runs it)
#   scripts/test-counts.sh --check      # run everything, then compare with the
#                                      # numbers recorded in docs/overview.md
#                                      # and fail if they disagree
#   scripts/test-counts.sh --write      # write the numbers into
#                                      # docs/overview.md (§ "Тесты")
#
# The counts live in one place (docs/overview.md, the "Тесты" section) and
# everything else links there. Nothing else in the docs quotes a number as
# "current" — the per-entry numbers in CLAUDE.md are historical records of what
# was true when that change landed, and they stay.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-}"

HOST_BUILD="$ROOT/build"
HOST_COUNT=0
APP_COUNT=0
RELAY_COUNT=0

# Where the verdict goes: the checker's own words, and the summary with the
# numbers. CI publishes the summary as an artifact, so that a failure on a
# runner that is not this machine says WHICH number was wrong instead of
# being a guess.
VERDICT_FILE="$ROOT/build/test-counts-verdict.txt"
VERDICT_OUT="$ROOT/build/test-counts.txt"

say() { printf '%s\n' "$*"; }

# ---------------------------------------------------------------- host tests
run_host() {
  if [ ! -d "$HOST_BUILD" ]; then
    say "host: configuring $HOST_BUILD"
    local cfg
    if ! cfg="$(cmake -S "$ROOT" -B "$HOST_BUILD" 2>&1)"; then
      printf '%s\n' "$cfg" | tail -20
      say "host: the configure failed"
      while IFS= read -r line; do
        [ -n "$line" ] && echo "::error title=the host configure failed::${line}"
      done < <(printf '%s\n' "$cfg" | tail -8)
      return 1
    fi
  fi
  say "host: building"
  local bld
  if ! bld="$(cmake --build "$HOST_BUILD" -j"$(nproc 2>/dev/null || echo 2)" 2>&1)"; then
    printf '%s\n' "$bld" | tail -20
    say "host: the build failed"
    while IFS= read -r line; do
      [ -n "$line" ] && echo "::error title=the host build failed::${line}"
    done < <(printf '%s\n' "$bld" | tail -8)
    return 1
  fi
  local out
  out="$(ctest --test-dir "$HOST_BUILD" --output-on-failure 2>&1)" || {
    # The last lines of ctest's output — the reason it failed. It goes into
    # an annotation, because the log of a private repo cannot be read without
    # admin rights and an artifact cannot be downloaded either.
    printf '%s\n' "$out" | tail -20
    say "host: the tests failed"
    while IFS= read -r line; do
      [ -n "$line" ] && echo "::error title=the host tests failed::${line}"
    done < <(printf '%s\n' "$out" | tail -8)
    return 1
  }
  # ctest's summary comes in two wordings: "100% tests passed, 0 tests failed out
  # of 500" when something failed at least once, and plain "100% tests passed out
  # of 500" when nothing did. Matching only the first one read 0 out of a green
  # run — which then looked like "the suite was not built" and failed this check
  # on every branch, this repository's main included. Take the number after the
  # last "out of", whichever wording it came in.
  # One expression for both, and no \? — BSD sed (macOS) does not take it.
  HOST_COUNT="$(printf '%s\n' "$out" | sed -n 's/.*tests passed.*out of \([0-9][0-9]*\).*/\1/p' | tail -1)"
  HOST_COUNT="${HOST_COUNT:-0}"
  # ctest EXITS 0 when it finds no tests at all ("No tests were found!!!") —
  # and then there is no "out of N" line, so the count is 0. That is not a
  # suite with no tests, it is a suite that was never built (the doctest
  # fetch failed, the build did not produce the test binary), and it has to
  # say so rather than look like "the project has no tests".
  if [ "$HOST_COUNT" = "0" ]; then
    say "host: ctest found no tests — the suite was not built"
    printf '%s\n' "$out" | tail -10
    echo "::error title=the host suite was not built::ctest found no tests (the build did not produce the test binary)"
    return 1
  fi
  say "host: $HOST_COUNT tests"
}

# ---------------------------------------------------------------- app tests
run_app() {
  say "app: installing"
  # `npm ci` wipes node_modules and reinstalls from the lockfile; `npm install`
  # is the fallback for a lockfile that is out of sync. A failure here is NOT
  # swallowed: the count would then be taken from a broken install and the
  # comparison would fail with a number that means nothing.
  if ! (cd "$ROOT/app" && npm ci --silent >/dev/null 2>&1); then
    say "app: npm ci failed, trying npm install"
    if ! (cd "$ROOT/app" && npm install --silent >/dev/null 2>&1); then
      say "app: the dependencies could not be installed"
      return 1
    fi
  fi
  local out
  out="$(cd "$ROOT/app" && npm test 2>&1)" || {
    printf '%s\n' "$out" | tail -40
    return 1
  }
  # vitest prints "Tests  607 passed | 15 skipped (622)" — the number in
  # brackets is the total, which is what "how many tests are there" means.
  # The skipped ones are still tests (they are skipped on this platform, not
  # missing), so they are counted.
  APP_COUNT="$(printf '%s\n' "$out" | sed -n 's/.*Tests .*(\([0-9][0-9]*\)).*/\1/p' | tail -1)"
  if [ -z "$APP_COUNT" ] || [ "$APP_COUNT" = "0" ]; then
    # Older vitest output: "Tests  578 passed (578)".
    APP_COUNT="$(printf '%s\n' "$out" | sed -n 's/.*Tests *\([0-9][0-9]*\) passed.*/\1/p' | tail -1)"
  fi
  APP_COUNT="${APP_COUNT:-0}"
  say "app: $APP_COUNT tests"
}

# ---------------------------------------------------------------- relay tests
run_relay() {
  if ! command -v go >/dev/null 2>&1; then
    # Go is not installed on this machine, so the suite cannot be run and the
    # exact number cannot be known — a static count would be a guess (the
    # tests are table-driven, so the number of cases is not the number of
    # functions). Better to say so than to print a number that is wrong.
    RELAY_COUNT="unknown"
    say "relay: go is not installed — the number of cases cannot be counted here"
    return 0
  fi
  local out
  # `go test` without -v prints only "ok <pkg> 0.01s" — no count. The count
  # lives in the verbose output: one "--- PASS" line per test case, including
  # the subtests of the table-driven ones.
  #
  # How many of those lines there are depends on the toolchain, not only on the
  # suite: CI pins Go 1.24 and counts 32 where Go 1.27 counts 30 over the same
  # 17 functions and 13 subtests. The table holds what CI prints, so a run on a
  # newer Go reports this row as stale. Do not chase it in the tests.
  out="$(cd "$ROOT/relay" && go test -count=1 ./... -v 2>&1)" || {
    printf '%s\n' "$out" | tail -40
    return 1
  }
  RELAY_COUNT="$(printf '%s\n' "$out" | grep -cE '^\s*--- PASS' || true)"
  RELAY_COUNT="${RELAY_COUNT:-0}"
  say "relay: $RELAY_COUNT tests"
}

run_all() {
  # Every suite is run even if an earlier one failed: the point of this
  # script is to say what the numbers ARE, and a suite that did not run is
  # part of the answer. `set -e` must not cut the run short — otherwise the
  # verdict (the file CI publishes) is never written.
  local rc=0
  run_host || { rc=1; echo "::error title=the host tests did not pass::the ctest suite failed (see the log)"; }
  run_app || { rc=1; echo "::error title=the app tests did not pass::the vitest suite failed (see the log)"; }
  run_relay || { rc=1; echo "::error title=the relay tests did not pass::the go test suite failed (see the log)"; }
  return "$rc"
}

say ""
say "host=$HOST_COUNT app=$APP_COUNT relay=$RELAY_COUNT"

# ------------------------------------------------------------- doc comparison
MARKER="<!-- test-counts: generated by scripts/test-counts.sh -->"
OVERVIEW="$ROOT/docs/overview.md"

write_counts() {
  python3 - "$OVERVIEW" "$HOST_COUNT" "$APP_COUNT" "$RELAY_COUNT" <<'PY'
import re
import sys

path, host, app, relay = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
with open(path, encoding="utf-8") as fh:
    text = fh.read()

block = (
    "<!-- test-counts: generated by scripts/test-counts.sh -->\n"
    "| Что | Сколько |\n"
    "|---|---|\n"
    f"| Host-тесты (`ctest`, `libhubproto` + `core`) | {host} |\n"
    f"| Тесты приложения (`vitest`) | {app} |\n"
    f"| Тесты релея (`go test`) | {relay} |\n"
)

# Replace the marked block, or insert it before the "## 4." section.
if "<!-- test-counts:" in text:
    text = re.sub(
        r"<!-- test-counts:.*?(?=\n\n|\Z)", block.rstrip(), text, flags=re.S
    )
else:
    anchor = "\n## 4. Что проверять перед релизом"
    if anchor not in text:
        sys.exit("could not find the anchor section in docs/overview.md")
    text = text.replace(anchor, "\n" + block + anchor, 1)

with open(path, "w", encoding="utf-8") as fh:
    fh.write(text)
print("wrote the counts into docs/overview.md")
PY
}

check_counts() {
  python3 - "$OVERVIEW" "$HOST_COUNT" "$APP_COUNT" "$RELAY_COUNT" "$VERDICT_FILE" <<'PY'
import re
import sys

path, host, app, relay = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
verdict_path = sys.argv[5]
with open(path, encoding="utf-8") as fh:
    text = fh.read()

if "<!-- test-counts:" not in text:
    with open(verdict_path, "w", encoding="utf-8") as fh:
        fh.write("docs/overview.md has no test-counts block — run scripts/test-counts.sh --write\n")
    sys.exit("docs/overview.md has no test-counts block — run scripts/test-counts.sh --write")

block = re.search(r"<!-- test-counts:.*?(?=\n\n|\Z)", text, flags=re.S).group(0)
# The rows are labelled in Russian; match on the tool each suite is run with
# instead (ctest / vitest / go test), which is what actually identifies them.
want = {"ctest": host, "vitest": app, "go test": relay}
bad = []
for tool, value in want.items():
    m = re.search(rf"\|\s*[^|]*{re.escape(tool)}[^|]*\|\s*([^|\s]+)\s*\|", block)
    if not m:
        bad.append(f"{tool}: the row is not in the block")
        continue
    if value == "unknown":
        # The tool that counts this suite is not installed here, so the number
        # cannot be checked — do not fail on it.
        continue
    if value == "0":
        # A zero means the suite did not run (a broken install, a missing
        # tool) — not that the project has no tests. Say so, because
        # "the doc says 520, the tests say 0" sends the reader looking in the
        # wrong place.
        bad.append(f"{tool}: the suite did not run — the count is 0")
        print(f"::error title=the suite did not run::{tool} — the count is 0 "
              "(a broken install, or the tool is missing)")
        continue
    if m.group(1) != value:
        bad.append(f"{tool}: the doc says {m.group(1)}, the tests say {value}")

if bad:
    print("the numbers in docs/overview.md are stale:", file=sys.stderr)
    for line in bad:
        print("  " + line, file=sys.stderr)
    print("run: scripts/test-counts.sh --write", file=sys.stderr)
    # The verdict, for the file that CI publishes: the reason, not only the
    # comparison.
    with open(verdict_path, "w", encoding="utf-8") as fh:
        fh.write("STALE\n")
        for line in bad:
            fh.write("  " + line + "\n")
        fh.write("run: scripts/test-counts.sh --write\n")
    # GitHub renders a workflow command as an annotation on the run page — and
    # an annotation is readable without admin rights, while the log of a
    # private repo is not. So the reason goes there too.
    for line in bad:
        print(f"::error title=stale test count::{line}")
    # The exit code is the shell's business (the shell also writes the
    # summary), so that the summary is never left saying "the check did not
    # finish" when the check did finish and said "stale".
    sys.exit(1)
print("the numbers in docs/overview.md match the tests")
with open(verdict_path, "w", encoding="utf-8") as fh:
    fh.write("the numbers in docs/overview.md match the tests\n")
PY
}

# The verdict, in a file, so that CI can publish it as an artifact: a failure
# on a runner that is not this machine is otherwise a guess ("the doc says X,
# the tests say Y" — but which Y, and why).
#
# Two files: the checker's own words (written by the Python), and the summary
# with the numbers (written here). The summary is written BEFORE the check, so
# it is there even when the check exits the script.
write_verdict() {
  local out="$VERDICT_OUT"
  mkdir -p "$(dirname "$out")" 2>/dev/null || true
  {
    echo "counted: host=$HOST_COUNT app=$APP_COUNT relay=$RELAY_COUNT"
    if [ -f "$ROOT/docs/overview.md" ]; then
      echo "--- docs/overview.md says:"
      sed -n '/<!-- test-counts:/,/^```/p' "$ROOT/docs/overview.md"
    fi
    echo "--- the check says:"
    if [ -s "$VERDICT_FILE" ]; then
      cat "$VERDICT_FILE"
    else
      echo "(the check did not finish — the suite probably did not run)"
    fi
  } >"$out" 2>&1 || true
}

# ---------------------------------------------------------------- the dispatch
#
# Everything is defined by now: the functions above are called from here, and
# `set -u` catches a function that does not exist (which is how the verdict
# went missing once: it was defined *after* the dispatch).
case "$MODE" in
  --check|--write)
    # `set -e` must not cut this short: a suite that failed is exactly when
    # the verdict is worth reading, and the verdict is written below.
    rc=0
    run_all || rc=$?
    rm -f "$VERDICT_FILE"
    if [ "$MODE" = "--check" ]; then
      # The summary first (so it exists even if the check dies hard), then the
      # check, then the summary again (so it carries the checker's verdict).
      write_verdict
      rc=0
      check_counts || rc=$?
      write_verdict
    else
      write_counts
      write_verdict
    fi
    exit "$rc"
    ;;
  "")
    # Counts only. The app tests are the slow part; if vitest has a cached
    # result we take it, else we run the suite.
    run_host
    if [ -f "$ROOT/app/node_modules/.vitest-result.json" ]; then
      APP_COUNT="$(sed -n 's/.*"numPassedTests":\([0-9]*\).*/\1/p' "$ROOT/app/node_modules/.vitest-result.json" | tail -1)"
      APP_COUNT="${APP_COUNT:-0}"
      say "app: $APP_COUNT tests (cached)"
    else
      run_app
    fi
    run_relay
    ;;
  *)
    say "usage: $0 [--check|--write]" >&2
    exit 2
    ;;
esac

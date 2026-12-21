#!/usr/bin/env bash
# GammaFold 5 — cross-language verification suite.
# Checks x86-64 asm / C / Common Lisp agreement and Lean 4 compilation
# (Lean is checked by `make test` before this script runs).
set -euo pipefail

cd "$(dirname "$0")/.."

BIN="$PWD/build/gammafold5"
LISP=(sbcl --script "$PWD/lisp/orchestrator.lisp")
TMPDIR_GF5="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_GF5"' EXIT

PASS=0
FAIL=0
pass() { PASS=$((PASS + 1)); printf '  PASS  %s\n' "$*"; }
fail() { FAIL=$((FAIL + 1)); printf '  FAIL  %s\n' "$*" >&2; }

expect_eq() {
    local name="$1" expected="$2" actual="$3"
    if [ "$expected" = "$actual" ]; then
        pass "$name"
    else
        fail "$name"
        printf '    expected: %s\n    actual:   %s\n' "$expected" "$actual" >&2
    fi
}

expect_contains() {
    local name="$1" haystack="$2" needle="$3"
    if grep -Fq -- "$needle" <<<"$haystack"; then
        pass "$name"
    else
        fail "$name (missing: $needle)"
    fi
}

expect_diff() {
    local name="$1"; shift
    local a="$1" b="$2"
    if diff -u "$a" "$b" >"$TMPDIR_GF5/diff.txt"; then
        pass "$name"
    else
        fail "$name"
        cat "$TMPDIR_GF5/diff.txt" >&2
    fi
}

expect_rc() {
    local name="$1" expected="$2"; shift 2
    local rc=0
    "$@" >"$TMPDIR_GF5/last.out" 2>"$TMPDIR_GF5/last.err" || rc=$?
    if [ "$rc" -eq "$expected" ]; then
        pass "$name"
    else
        fail "$name (exit $rc, expected $expected)"
        sed -n '1,5p' "$TMPDIR_GF5/last.err" >&2
    fi
}

expect_last_stderr() {
    local name="$1" needle="$2"
    expect_contains "$name" "$(cat "$TMPDIR_GF5/last.err")" "$needle"
}

expect_last_stdout_tail() {
    local name="$1" expected="$2"
    expect_eq "$name" "$expected" "$(tail -n 1 "$TMPDIR_GF5/last.out")"
}

expect_check_run() {
    local name="$1"; shift
    if python3 tests/check_run.py "$@" >"$TMPDIR_GF5/check_run.out" 2>&1; then
        pass "$name ($(grep -o '[0-9]* checks passed' "$TMPDIR_GF5/check_run.out" | tail -n 1))"
    else
        fail "$name"
        cat "$TMPDIR_GF5/check_run.out" >&2
    fi
}

echo "== C / x86-64 assembly =="

if "$BIN" selftest | grep -q "selftest: all checks passed"; then
    pass "C selftest"
else
    fail "C selftest"
fi

expect_eq "4 agents" "4" "$("$BIN" list | wc -l | tr -d ' ')"
expect_contains "agent architect" "$("$BIN" list)" "architect Architect | Structure & Scale | text-gammaBlue"
expect_contains "agent designer" "$("$BIN" list)" "designer Gamma Artist | Visuals & Motion | text-gammaRed"
expect_contains "agent engineer" "$("$BIN" list)" "engineer Engineer | Logic & Speed | text-gammaGreen"
expect_contains "agent minimalist" "$("$BIN" list)" "minimalist Zen Master | Clean & Simple | text-gammaYellow"
expect_eq "5 stages" "5" "$("$BIN" stages | wc -l | tr -d ' ')"
expect_contains "stage QA Specialist" "$("$BIN" stages)" "5 QA Specialist"

# Known hash vectors (FNV-1a 64 + SplitMix64 finalizer).
expect_eq "hash empty" \
    "fnv1a64=0xcbf29ce484222325 mix64=0xf52a15e9a9b5e89b route_index=3 route_id=minimalist" \
    "$("$BIN" hash "")"
expect_eq "hash hello" \
    "fnv1a64=0xa430d84680aabd0b mix64=0x16fe05a1c75bcd0f route_index=3 route_id=minimalist" \
    "$("$BIN" hash hello)"
expect_eq "hash GammaFold 5" \
    "fnv1a64=0x41e20173c2e2af8a mix64=0xd8a5a0fd38af2d1e route_index=2 route_id=engineer" \
    "$("$BIN" hash GammaFold 5)"
expect_eq "hash quick brown fox" \
    "fnv1a64=0xf3f9b7f5e7e47110 mix64=0x1e8e6a079b167ea7 route_index=3 route_id=minimalist" \
    "$("$BIN" hash "The quick brown fox jumps over the lazy dog")"

expect_eq "route hello" \
    "route_index=3 route_id=minimalist hash=0x16fe05a1c75bcd0f prompt=hello" \
    "$("$BIN" route hello)"

"$BIN" prompt --team architect >"$TMPDIR_GF5/team.txt"
expect_contains "team prompt name" "$(cat "$TMPDIR_GF5/team.txt")" 'GammaFold 5'
expect_contains "team prompt Product Owner" "$(cat "$TMPDIR_GF5/team.txt")" '[PRODUCT OWNER]'
expect_contains "team prompt Architect" "$(cat "$TMPDIR_GF5/team.txt")" '[ARCHITECT]'
expect_contains "team prompt Designer" "$(cat "$TMPDIR_GF5/team.txt")" '[DESIGNER]'
expect_contains "team prompt Developer" "$(cat "$TMPDIR_GF5/team.txt")" '[DEVELOPER]'
expect_contains "team prompt QA" "$(cat "$TMPDIR_GF5/team.txt")" '[QA SPECIALIST]'
if grep -Fq "detailed explanation" "$TMPDIR_GF5/team.txt"; then
    fail "team prompt non-verbose"
else
    pass "team prompt non-verbose"
fi
"$BIN" prompt --team --verbose architect >"$TMPDIR_GF5/team_verbose.txt"
expect_contains "team prompt verbose" "$(cat "$TMPDIR_GF5/team_verbose.txt")" "5. Provide a detailed explanation of architectural choices."

"$BIN" prompt designer >"$TMPDIR_GF5/designer.txt"
expect_contains "single prompt persona" "$(cat "$TMPDIR_GF5/designer.txt")" "Persona: Gamma Artist (Visuals & Motion)"
expect_contains "single prompt instruction" "$(cat "$TMPDIR_GF5/designer.txt")" "glassmorphism"
if grep -Fq "GammaFold 5" "$TMPDIR_GF5/designer.txt"; then
    fail "single prompt is not team prompt"
else
    pass "single prompt is not team prompt"
fi

# JSON request escaping + schema validation with Python.
"$BIN" request --team architect ollama llama3 'build a "clock"' >"$TMPDIR_GF5/request.json"
if python3 - "$TMPDIR_GF5/request.json" <<'PY'
import json, sys
req = json.load(open(sys.argv[1], encoding="utf-8"))
assert req["provider"] == "ollama"
assert req["model"] == "llama3"
assert req["agent_id"] == "architect"
assert req["team_mode"] is True
assert req["user_prompt"] == 'build a "clock"'
assert "GammaFold 5" in req["system_instruction"]
assert "User Request: build a \"clock\"" in req["full_prompt"]
PY
then
    pass "request JSON valid + escaped"
else
    fail "request JSON valid + escaped"
fi

cat >"$TMPDIR_GF5/pipeline_expected.txt" <<'EOF'
route: minimalist (Zen Master)
[1/5] Product Owner -> Architect [architect]
[2/5] Architect -> Architect [architect]
[3/5] Designer -> Gamma Artist [designer]
[4/5] Developer -> Engineer [engineer]
[5/5] QA Specialist -> Zen Master [minimalist]
EOF
"$BIN" pipeline hello >"$TMPDIR_GF5/pipeline_actual.txt"
expect_diff "C pipeline output" "$TMPDIR_GF5/pipeline_expected.txt" "$TMPDIR_GF5/pipeline_actual.txt"

echo "== Staged run: success, resume, journal =="

RUNROOT="$TMPDIR_GF5/runs"
RUN_REQ="build a tiny page"
expect_rc "run succeeds" 0 "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id ok1 "$RUN_REQ"
expect_last_stdout_tail "run final status" "run_status=pass qa_checks=7/7"
expect_eq "run report has 6 lines" "6" "$(wc -l <"$TMPDIR_GF5/last.out" | tr -d ' ')"
expect_contains "run stage 1 line" "$(cat "$TMPDIR_GF5/last.out")" "1/5 product_owner owner=architect status=ok input_digest=0x"
expect_contains "run stage 5 line" "$(cat "$TMPDIR_GF5/last.out")" "5/5 qa_specialist owner=minimalist status=pass input_digest=0x"
expect_check_run "run artifacts reference-valid" --dir "$RUNROOT" --run-id ok1 --request "$RUN_REQ" --expect-status pass --expect-qa 7/7
cp "$TMPDIR_GF5/last.out" "$TMPDIR_GF5/run_ok_report.txt"

expect_rc "fresh run refuses existing journal" 1 "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id ok1 "$RUN_REQ"
expect_last_stderr "existing journal error" "already exists"

expect_rc "complete resume succeeds" 0 "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id ok1 --resume "$RUN_REQ"
expect_diff "resume replays identical report" "$TMPDIR_GF5/run_ok_report.txt" "$TMPDIR_GF5/last.out"
expect_check_run "resumed artifacts reference-valid" --dir "$RUNROOT" --run-id ok1 --request "$RUN_REQ" --expect-status pass --expect-qa 7/7
expect_contains "journal records run_resumed" "$(cat "$RUNROOT/ok1/journal.jsonl")" '"event":"run_resumed"'

echo "== Staged run: deterministic QA verdicts =="

qa_case() {
    local name="$1" reject="$2" want_status="$3" want_checks="$4"
    expect_rc "qa $name reaches a verdict" 0 env GF5_MOCK_QA_REJECT="$reject" \
        "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id "qa_$name" "$RUN_REQ"
    expect_last_stdout_tail "qa $name report" "run_status=$want_status qa_checks=$want_checks"
    expect_check_run "qa $name reference-valid" --dir "$RUNROOT" --run-id "qa_$name" \
        --request "$RUN_REQ" --expect-status "$want_status"
}
qa_case missing_index missing_index needs_revision 6/7
qa_case empty_files empty_files needs_revision 1/7
qa_case unsafe_path unsafe_path fail 6/7
qa_case empty_content empty_content needs_revision 2/7
qa_case oversize oversize fail 6/7

echo "== Staged run: provider failures, retries, recovery =="

expect_rc "provider failure with retries" 1 env GF5_MOCK_FAIL_STAGE=designer \
    "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id fail_r2 --retries 2 "$RUN_REQ"
expect_last_stderr "retry attempt count" "provider failed after 3 attempt(s)"
expect_contains "failed stage 3 not reached" "$(cat "$TMPDIR_GF5/last.out")" "2/5 architect owner=architect status=ok"
expect_check_run "failed run journal consistent" --dir "$RUNROOT" --run-id fail_r2 \
    --request "$RUN_REQ" --expect-completed 2 --expect-status failed

expect_rc "provider failure without retries" 1 env GF5_MOCK_FAIL_STAGE=designer \
    "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id fail_r0 --retries 0 "$RUN_REQ"
expect_last_stderr "single attempt error" "mock provider timeout at stage designer"
if grep -q "attempt(s)" "$TMPDIR_GF5/last.err"; then
    fail "no attempt suffix for single attempt"
else
    pass "no attempt suffix for single attempt"
fi

expect_rc "resume recovers failed run" 0 "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id fail_r2 --resume "$RUN_REQ"
expect_last_stdout_tail "recovered run final status" "run_status=pass qa_checks=7/7"
expect_check_run "recovered run reference-valid" --dir "$RUNROOT" --run-id fail_r2 \
    --request "$RUN_REQ" --expect-status pass --expect-qa 7/7
expect_contains "recovered journal records failure" "$(cat "$RUNROOT/fail_r2/journal.jsonl")" '"event":"run_failed"'
expect_contains "recovered journal records resume" "$(cat "$RUNROOT/fail_r2/journal.jsonl")" '"event":"run_resumed"'

echo "== Staged run: invalid candidate artifacts =="

expect_rc "invalid candidate JSON" 1 env GF5_MOCK_INVALID_STAGE=architect \
    "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id invalid_json "$RUN_REQ"
expect_last_stderr "invalid candidate JSON error" "invalid artifact JSON"
expect_check_run "invalid JSON run journal consistent" --dir "$RUNROOT" --run-id invalid_json \
    --request "$RUN_REQ" --expect-completed 1 --expect-status failed

expect_rc "candidate missing payload" 1 env GF5_MOCK_MISSING_PAYLOAD_STAGE=architect \
    "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id missing_payload "$RUN_REQ"
expect_last_stderr "missing payload error" "artifact payload must be an object"

expect_rc "candidate oversized" 1 env GF5_MOCK_OVERSIZE_STAGE=architect \
    "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id oversize_stage "$RUN_REQ"
expect_last_stderr "oversized candidate error" "exceeds"

echo "== Staged run: tamper fail-closed =="

TAMPER="$TMPDIR_GF5/tamper"
for t in summary digest request provider malformed qa_status; do
    mkdir -p "$TAMPER/$t"
    cp -r "$RUNROOT/ok1" "$TAMPER/$t/"
done
python3 - "$TAMPER" <<'PY'
import json
import pathlib
import sys

base = pathlib.Path(sys.argv[1])


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


path = base / "summary/ok1/stage-02-architect.json"
data = load(path)
data["summary"] = "tampered summary"
save(path, data)

path = base / "digest/ok1/stage-02-architect.json"
text = path.read_text(encoding="utf-8")
path.write_text(text.replace('"output_digest": "0x', '"output_digest": "0x0', 1), encoding="utf-8")

path = base / "request/ok1/manifest.json"
data = load(path)
data["request"] = "tampered request"
save(path, data)

path = base / "provider/ok1/manifest.json"
data = load(path)
data["provider"] = "llama"
save(path, data)

(base / "malformed/ok1/manifest.json").write_text('{"schema_version": 1,', encoding="utf-8")

path = base / "qa_status/ok1/stage-05-qa_specialist.json"
data = load(path)
data["status"] = "fail" if data["status"] == "pass" else "pass"
save(path, data)
PY

expect_rc "tampered stage summary rejected" 1 "$BIN" run --provider mock --run-dir "$TAMPER/summary" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "tampered summary error" "artifact output_digest mismatch"
expect_rc "tampered stage digest rejected" 1 "$BIN" run --provider mock --run-dir "$TAMPER/digest" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "tampered digest error" "artifact output_digest is malformed"
expect_rc "tampered manifest request rejected" 1 "$BIN" run --provider mock --run-dir "$TAMPER/request" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "tampered request error" "manifest request_digest mismatch"
expect_rc "tampered manifest provider rejected" 1 "$BIN" run --provider mock --run-dir "$TAMPER/provider" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "tampered provider error" "resume provider mock does not match manifest llama"
expect_rc "malformed manifest rejected" 1 "$BIN" run --provider mock --run-dir "$TAMPER/malformed" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "malformed manifest error" "manifest is not valid JSON"
expect_rc "tampered QA status rejected" 1 "$BIN" run --provider mock --run-dir "$TAMPER/qa_status" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "tampered QA status error" "artifact output_digest mismatch"
expect_rc "resume with different request rejected" 1 "$BIN" run --provider mock --run-dir "$RUNROOT" --run-id ok1 --resume "different request"
expect_last_stderr "different request error" "resume request does not match persisted manifest request"
expect_rc "resume with different provider rejected" 1 "$BIN" run --provider llama --run-dir "$RUNROOT" --run-id ok1 --resume "$RUN_REQ"
expect_last_stderr "different provider error" "resume provider llama does not match manifest mock"

# Journal tampering must be rejected by the C resume path before it appends.
JOURNAL_TAMPER="$TMPDIR_GF5/journal_tamper"
for t in bad_json wrong_digest wrong_runid missing_start truncated; do
    mkdir -p "$JOURNAL_TAMPER/$t"
    cp -r "$RUNROOT/ok1" "$JOURNAL_TAMPER/$t/"
done
python3 - "$JOURNAL_TAMPER" <<'PY'
import json
import pathlib
import sys
base = pathlib.Path(sys.argv[1])
p = base / "bad_json/ok1/journal.jsonl"
p.write_text(p.read_text() + '{"event":\n', encoding="utf-8")
p = base / "wrong_digest/ok1/journal.jsonl"
rows = [json.loads(x) for x in p.read_text().splitlines()]
next(x for x in rows if x["event"] == "stage_validated")["output_digest"] = "0x0000000000000000"
p.write_text("".join(json.dumps(x, separators=(",", ":")) + "\n" for x in rows), encoding="utf-8")
p = base / "wrong_runid/ok1/journal.jsonl"
rows = [json.loads(x) for x in p.read_text().splitlines()]
rows[1]["run_id"] = "other-run"
p.write_text("".join(json.dumps(x, separators=(",", ":")) + "\n" for x in rows), encoding="utf-8")
p = base / "missing_start/ok1/journal.jsonl"
rows = [json.loads(x) for x in p.read_text().splitlines()]
p.write_text("".join(json.dumps(x, separators=(",", ":")) + "\n" for x in rows[1:]), encoding="utf-8")
p = base / "truncated/ok1/journal.jsonl"
p.write_text(p.read_text().rstrip("\n"), encoding="utf-8")
PY
for t in bad_json wrong_digest wrong_runid missing_start truncated; do
    expect_rc "tampered journal $t rejected" 1 "$BIN" run --provider mock --run-dir "$JOURNAL_TAMPER/$t" --run-id ok1 --resume "$RUN_REQ"
    expect_last_stderr "tampered journal $t error" "resume journal validation failed"
done


echo "== Common Lisp (SBCL + SB-ALIEN) =="

if "${LISP[@]}" selftest | grep -q "selftest(lisp): all checks passed"; then
    pass "Lisp selftest"
else
    fail "Lisp selftest"
fi

"$BIN" list >"$TMPDIR_GF5/c_list.txt"
"${LISP[@]}" list >"$TMPDIR_GF5/l_list.txt"
expect_diff "C vs Lisp list" "$TMPDIR_GF5/c_list.txt" "$TMPDIR_GF5/l_list.txt"

"$BIN" stages >"$TMPDIR_GF5/c_stages.txt"
"${LISP[@]}" stages >"$TMPDIR_GF5/l_stages.txt"
expect_diff "C vs Lisp stages" "$TMPDIR_GF5/c_stages.txt" "$TMPDIR_GF5/l_stages.txt"

"$BIN" version >"$TMPDIR_GF5/c_version.txt"
"${LISP[@]}" version >"$TMPDIR_GF5/l_version.txt"
expect_diff "C vs Lisp version" "$TMPDIR_GF5/c_version.txt" "$TMPDIR_GF5/l_version.txt"

for prompt in "" "hello" "GammaFold 5" "The quick brown fox jumps over the lazy dog"; do
    slug="$(printf '%s' "$prompt" | tr -c 'A-Za-z0-9' _)"
    [ -n "$slug" ] || slug="empty"
    "$BIN" hash "$prompt" >"$TMPDIR_GF5/c_hash_$slug.txt"
    "${LISP[@]}" hash "$prompt" >"$TMPDIR_GF5/l_hash_$slug.txt"
    expect_diff "C vs Lisp hash [$prompt]" "$TMPDIR_GF5/c_hash_$slug.txt" "$TMPDIR_GF5/l_hash_$slug.txt"
    "$BIN" route "$prompt" >"$TMPDIR_GF5/c_route_$slug.txt"
    "${LISP[@]}" route "$prompt" >"$TMPDIR_GF5/l_route_$slug.txt"
    expect_diff "C vs Lisp route [$prompt]" "$TMPDIR_GF5/c_route_$slug.txt" "$TMPDIR_GF5/l_route_$slug.txt"
done

for agent in architect designer engineer minimalist; do
    "$BIN" prompt "$agent" >"$TMPDIR_GF5/c_prompt_$agent.txt"
    "${LISP[@]}" prompt "$agent" >"$TMPDIR_GF5/l_prompt_$agent.txt"
    expect_diff "C vs Lisp prompt [$agent]" "$TMPDIR_GF5/c_prompt_$agent.txt" "$TMPDIR_GF5/l_prompt_$agent.txt"
done

"$BIN" prompt --team architect >"$TMPDIR_GF5/c_team.txt"
"${LISP[@]}" team >"$TMPDIR_GF5/l_team.txt"
expect_diff "C vs Lisp team prompt" "$TMPDIR_GF5/c_team.txt" "$TMPDIR_GF5/l_team.txt"

"$BIN" prompt --team --verbose architect >"$TMPDIR_GF5/c_team_v.txt"
"${LISP[@]}" team --verbose >"$TMPDIR_GF5/l_team_v.txt"
expect_diff "C vs Lisp verbose team prompt" "$TMPDIR_GF5/c_team_v.txt" "$TMPDIR_GF5/l_team_v.txt"

for prompt in "hello" "GammaFold 5"; do
    slug="$(printf '%s' "$prompt" | tr -c 'A-Za-z0-9' _)"
    "$BIN" pipeline "$prompt" >"$TMPDIR_GF5/c_pipe_$slug.txt"
    "${LISP[@]}" pipeline "$prompt" >"$TMPDIR_GF5/l_pipe_$slug.txt"
    expect_diff "C vs Lisp pipeline [$prompt]" "$TMPDIR_GF5/c_pipe_$slug.txt" "$TMPDIR_GF5/l_pipe_$slug.txt"
done

# C vs Lisp staged run differential: same FFI entry point, same artifacts.
DIFFROOT="$TMPDIR_GF5/run_diff"
"$BIN" run --provider mock --run-dir "$DIFFROOT/c" --run-id diff1 "$RUN_REQ" >"$TMPDIR_GF5/c_run.txt"
"${LISP[@]}" run --provider mock --run-dir "$DIFFROOT/l" --run-id diff1 "$RUN_REQ" >"$TMPDIR_GF5/l_run.txt"
expect_diff "C vs Lisp run report" "$TMPDIR_GF5/c_run.txt" "$TMPDIR_GF5/l_run.txt"
for f in "$DIFFROOT/c/diff1"/*; do
    name="$(basename "$f")"
    sed -E 's/"updated_at": [0-9]+/"updated_at": 0/' "$f" >"$TMPDIR_GF5/c_norm_$name"
    sed -E 's/"updated_at": [0-9]+/"updated_at": 0/' "$DIFFROOT/l/diff1/$name" >"$TMPDIR_GF5/l_norm_$name"
    expect_diff "C vs Lisp run file $name" "$TMPDIR_GF5/c_norm_$name" "$TMPDIR_GF5/l_norm_$name"
done

echo "== HTTP client (nonblocking connect, timeouts, limits) =="
if python3 tests/http_tests.py >"$TMPDIR_GF5/http.txt" 2>&1; then
    pass "http client tests ($(grep -o '[0-9]* checks passed' "$TMPDIR_GF5/http.txt" | tail -n 1))"
else
    fail "http client tests"
    cat "$TMPDIR_GF5/http.txt" >&2
fi

echo "== JSON parser fuzz =="
if [ -x "$PWD/build/fuzz_json" ]; then
    if "$PWD/build/fuzz_json" >"$TMPDIR_GF5/fuzz.txt" 2>&1; then
        pass "JSON fuzz ($(tail -n 1 "$TMPDIR_GF5/fuzz.txt"))"
    else
        fail "JSON fuzz"
        cat "$TMPDIR_GF5/fuzz.txt" >&2
    fi
else
    fail "JSON fuzz binary missing (run make fuzz)"
fi

echo "== Lean 4 =="
if [ -f lean/TeamAI.lean ]; then
    pass "Lean core present (checked by make lean)"
else
    fail "Lean core missing"
fi

echo
if [ "$FAIL" -ne 0 ]; then
    echo "RESULT: $FAIL failure(s), $PASS pass(es)"
    exit 1
fi
echo "RESULT: all $PASS checks passed"

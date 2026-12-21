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

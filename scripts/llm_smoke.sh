#!/usr/bin/env bash
# Live smoke test against llama.cpp on http://127.0.0.1:8080 (override with env).
set -euo pipefail

cd "$(dirname "$0")/.."

URL="${GF5_LLM_URL:-http://127.0.0.1:8080}"
MODEL="${GF5_LLM_MODEL:-gemma4-beast}"
MAX_TOKENS="${GF5_LLM_MAX_TOKENS:-256}"
BIN="build/gammafold5"

if ! curl -fsS --max-time 5 "$URL/health" >/dev/null 2>&1; then
    echo "FAIL: llama.cpp server not reachable at $URL/health" >&2
    exit 1
fi
echo "llama.cpp server healthy at $URL (model: $MODEL)"

OUT="$(mktemp)"
RAW="$(mktemp)"
trap 'rm -f "$OUT" "$RAW"' EXIT

"$BIN" ask --url "$URL" --model "$MODEL" --agent minimalist \
    --max-tokens "$MAX_TOKENS" --temperature 0 \
    "One short sentence: confirm the GammaFold 5 native core is online." >"$OUT"
if [ -z "$(tr -d '[:space:]' <"$OUT")" ]; then
    echo "FAIL: empty assistant content from C client" >&2
    exit 1
fi
echo "--- C ask (first 400 bytes) ---"
head -c 400 "$OUT"; echo

"$BIN" ask --raw --url "$URL" --model "$MODEL" --max-tokens 4 \
    --temperature 0 "ping" >"$RAW"
if ! grep -Fq '"choices"' "$RAW"; then
    echo "FAIL: C raw response is not llama.cpp chat completion JSON" >&2
    cat "$RAW" >&2
    exit 1
fi

LISP_RAW="$(sbcl --script lisp/orchestrator.lisp ask --raw \
    --url "$URL" --model "$MODEL" --max-tokens 4 --temperature 0 "ping")"
if ! grep -Fq '"choices"' <<<"$LISP_RAW"; then
    echo "FAIL: Lisp raw response is not llama.cpp chat completion JSON" >&2
    exit 1
fi

echo "llama.cpp smoke test passed (C + Common Lisp clients)"

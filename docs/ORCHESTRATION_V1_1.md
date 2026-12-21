# GAMMAFOLD-5 v1.1 — Orchestration Design

## Goal

Turn the current five-role prompt simulation into a real, observable staged workflow while preserving the native C/ASM core and the SBCL FFI boundary.

## Execution contract

A run is a sequence of explicit stage invocations, not a single prompt asking one model to role-play a team.

Each stage receives:
- immutable original user request;
- a typed, versioned artifact from the previous stage;
- run ID, stage ID and bounded context;
- explicit acceptance criteria.

Each stage emits a structured artifact:
- `schema_version`;
- `run_id`;
- `stage_id`;
- `status`;
- `summary`;
- `payload`;
- `warnings`;
- `input_digest`;
- `output_digest`.

The orchestration layer validates the envelope before forwarding it. Raw model text is never treated as a trusted artifact.

## Proposed stages

1. **Product Owner** — normalize requirements, constraints and acceptance criteria.
2. **Architect** — produce component boundaries, data flow and implementation plan.
3. **Designer** — define interaction and visual contracts only when relevant.
4. **Developer** — produce implementation artifacts against the approved plan.
5. **QA** — independently inspect artifacts, run deterministic validators and return PASS / FAIL / NEEDS_REVISION with evidence.

QA is a separate invocation and must not merely repeat the developer's self-assessment. Deterministic checks (JSON parse, path safety, file completeness, build/test commands) run outside the model.

## Runtime invariants

- A run has a unique ID and immutable initial request.
- Stage order and ownership are registry data, not duplicated magic numbers.
- Every stage has a timeout and bounded input/output byte budget.
- Retries are bounded and only occur for retryable failures.
- A failed stage cannot silently advance the pipeline.
- Cancellation is checked between stages and during provider I/O where possible.
- Persist stage inputs, outputs, model ID, timings, hashes and validation results.
- Resume only from a validated checkpoint whose input digest still matches.
- Model output is untrusted data; never execute generated code as part of orchestration.

## Provider abstraction

Define a narrow provider interface around request/response transport. Keep model-specific HTTP details outside stage logic. The first provider can remain llama.cpp's OpenAI-compatible endpoint. A mock provider must support deterministic tests without a live model.

## Acceptance tests

1. A successful run performs exactly five stage calls in order.
2. Each stage receives the prior validated artifact and original request.
3. Invalid JSON, missing fields, oversized artifacts and mismatched run IDs fail closed.
4. A provider timeout does not advance the run.
5. A QA rejection produces NEEDS_REVISION or FAIL, never PASS.
6. Resume does not rerun already validated stages.
7. A mock-provider end-to-end test is deterministic and requires no network.

## Rollout

- v1.1a: harden HTTP framing, URL parsing, resource bounds and CI.
- v1.1b: add typed artifact schemas and mock provider.
- v1.1c: implement sequential five-call runner and deterministic QA.
- v1.1d: add run journal, cancellation, retry budgets and resume.

## Implementation status (Phase 2)

Implemented in `c/gf5_orchestrator.c`, `c/gf5_json.c` and `lisp/orchestrator.lisp`:

- **Strict JSON.** Recursive-descent parser and canonical writer with depth,
  node and input limits; UTF-8 validation; surrogate pairing; duplicate-key
  rejection; number grammar. Fuzzed by `tests/fuzz_json.c` (2414 checks,
  ASAN/UBSAN clean).
- **Artifact envelope.** Exactly the nine contract keys. Candidate model output
  must not contain digests; stored artifacts must carry digests that validate.
  Payload must be an object, warnings an array of bounded strings.
- **Digest chain.** `input_digest` = H("gf5-input-v1", run_id, stage_id,
  request, prior digest or `root`); `output_digest` = H(canonical artifact
  fields including `input_digest`, excluding `output_digest`), with
  H = gf5_mix64(gf5_fnv1a64). `tests/check_run.py` re-implements the chain in
  Python and verifies every persisted artifact independently.
- **Deterministic QA.** Seven checks (`payload_object`, `files_present`,
  `file_entries_valid`, `paths_safe`, `duplicates_absent`,
  `index_html_present`, `size_within_limit`). Precedence: structural problems →
  `needs_revision`; unsafe path or oversize → `fail`; all seven → `pass`.
  The QA stage payload is recomputed from the stored developer artifact on
  resume and must match canonically.
- **Persistence and recovery.** `<run-dir>/<run-id>/manifest.json`,
  `journal.jsonl` and `stage-NN-<stage_id>.json`; atomic temp+rename writes;
  append-only journal (`run_started`, `stage_validated`, `run_failed`,
  `run_resumed`, `run_finished`). Resume re-validates the envelope, digest chain, QA recomputation and
  manifest request/provider/status, then validates the complete bounded JSONL
  journal before appending `run_resumed`. Exact event schemas, run identity,
  event order, stage indices/statuses and artifact digests must match. Malformed,
  truncated or inconsistent journal history fails closed. Regression tests
  cover malformed JSON, altered digest, wrong run ID, missing start event and
  a truncated final line. FNV-1a/SplitMix is a consistency checksum, not
  cryptographic authentication.
- **Providers.** `mock` is deterministic and offline; `llama` uses the native
  HTTP client with stage-specific prompts. Retries are bounded (0..8) and only
  apply to retryable provider errors.
- **Nonblocking HTTP.** `O_NONBLOCK` connect with `poll` and
  `GF5_LLM_CONNECT_TIMEOUT_MS` (default 10000, 100..600000), shared send/receive
  deadline `GF5_LLM_TIMEOUT`, bounded headers/body, terminating chunk required.

Acceptance tests 1–7 are covered by `tests/run_tests.sh` (119 shell checks,
including the Python reference checker, 17 HTTP checks and the JSON fuzz run);
Lean reference invariants live in `lean/TeamAI.lean`. GitHub-hosted CI cannot
start because the account is locked due to a billing issue; local runs are the
evidence.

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

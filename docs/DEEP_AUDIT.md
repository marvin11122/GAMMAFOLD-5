# GAMMAFOLD-5 — Deep Audit (2026-12-21)

## Scope and evidence

Audited commit: `31e7ec3c5580dab41c6b892487a4077ef50f75ff` (initial repository commit).
Inspected: README, Makefile, x86-64 NASM hash routines, C registry/prompt/JSON code, C HTTP client, Common Lisp SB-ALIEN orchestrator, Lean 4 model, and shell test suite.

This is a static source review. The audit did not execute the build, the 47-check suite, or a live llama.cpp request. The README's claims of 47 passing checks and a successful smoke test are therefore recorded as author-reported, not independently reproduced.

## Executive summary

GAMMAFOLD-5 is a credible native prototype with a compact four-language boundary:
- NASM implements FNV-1a 64 and the SplitMix64 finalizer.
- C owns the agent registry, prompt generation, JSON serialization, CLI and a raw POSIX-socket HTTP client.
- SBCL/SB-ALIEN loads the C shared library and mirrors prompt/pipeline formatting.
- Lean 4 models the registry, stage mapping, routing range and selected hash vectors.

It is not yet a production-ready agent orchestration engine. The advertised five-role team currently exists as a prompt and a printed stage map; the inspected CLI pipeline does not execute five independent model calls or validate intermediate artifacts.

## Findings

### P0 — Network boundary and resource controls

1. **Plain HTTP only.** The client accepts `http://` and sends prompts without transport encryption. This is acceptable only for a trusted local endpoint or a separately protected network. Do not send secrets to a remote endpoint over this transport.
2. **No explicit response-size ceiling.** The receive loop appends to a dynamically growing buffer until the response is considered complete or the peer closes. A malicious or broken endpoint can cause excessive memory use.
3. **Connect/DNS timeout gap.** Send/receive socket timeouts are applied after `connect()`; they do not bound DNS resolution or the blocking connect call.
4. **HTTP framing is intentionally minimal.** Header parsing uses permissive conversions, and completion detection is tailored to simple Content-Length/chunked responses. Malformed or ambiguous framing needs rejection rather than best-effort interpretation.

### P1 — URL and HTTP correctness

1. **URL path is discarded.** The parser extracts only host and port; the request always targets `/v1/chat/completions`. Deployments behind a reverse proxy path prefix cannot be addressed.
2. **Authority parsing is limited.** Userinfo, IPv6 bracket syntax, query/fragment edge cases and malformed ports are not robustly handled.
3. **Status parsing is permissive.** `atoi` can accept malformed status text as zero; Content-Length parsing does not fully validate numeric syntax or overflow.
4. **Response semantics are narrow.** The client expects status 200 and a string at the OpenAI-compatible message-content location. Provider variants and structured content need explicit support or a clear error.

### P1 — JSON response extraction

The response extractor searches for textual occurrences of `"message"` and `"content"` rather than parsing JSON structure. It can select an unrelated nested key or be confused by matching text in strings. The string decoder is also not a substitute for validating the complete JSON document. Replace it with a small, bounded token parser or a vetted JSON dependency, with tests for nested objects, escaped keys, Unicode, malformed input and content arrays.

### P2 — Orchestration semantics

1. The five stages are represented by fixed role ownership and prompt text. The CLI's `pipeline` command prints the map; it does not call the model five times.
2. Team mode instructs one model to simulate all roles. It is not multi-agent execution, independent review, or consensus.
3. There is no typed stage artifact contract, run identifier, trace, cancellation model, retry policy, timeout budget, or resumable execution state.
4. QA is a prompt instruction, not a separate validator. JSON validity and generated-file completeness are not enforced by an independent stage.

### P2 — Verification and release engineering

1. Lean proves properties of its own model and checks selected known vectors. It does not currently prove compiled NASM/C equivalence.
2. C/Lisp differential tests are valuable, but they do not establish correctness for all inputs.
3. The inspected commit has no push-triggered Actions run.
4. No license file is present; licensing intent must be chosen by the owner before distribution.

## Strengths worth preserving

- Small and understandable assembly surface with a clear System V ABI.
- C is the canonical owner of the registry and prompt formatting.
- Explicit caller-owned buffers at the FFI boundary.
- C/Lisp differential tests and Lean executable hash vectors.
- No unnecessary runtime or package-manager stack in the native core.
- Existing main-branch commit is retained unchanged; hardening work belongs on an isolated branch.

## Prioritized remediation

| Priority | Work | Acceptance evidence |
|---|---|---|
| P0 | Bound response/header/request sizes; strict HTTP framing; connect timeout | Unit tests for over-limit, truncated and malformed responses |
| P0 | Explicitly restrict plaintext HTTP to loopback by default or document opt-in remote use | Tests for loopback/default policy and clear CLI errors |
| P1 | Preserve URL base path; validate authority, port and path | URL parser test matrix including IPv4, hostname, IPv6 and invalid inputs |
| P1 | Replace substring JSON extraction with structural parsing | Adversarial JSON fixtures and fuzz target |
| P1 | Add CI for C/ASM, SBCL and Lean | Green GitHub Actions run on the hardening branch |
| P2 | Implement real staged orchestration with typed artifacts | Mock-provider integration test proves N stage calls and correct handoffs |
| P2 | Independent QA validation, run traces and resumability | Deterministic end-to-end fixture and fault-injection tests |
| P2 | Cross-language differential/property tests | Randomized C/ASM/Lisp vectors and Lean reference vectors |

## Non-goals for this branch

- No changes to the existing main branch.
- No claim that a prompt-simulated team is already a multi-agent runtime.
- No claim of formal equivalence between Lean and compiled machine code without a separate proof bridge.
- No silent addition of a license; the repository owner must choose one.

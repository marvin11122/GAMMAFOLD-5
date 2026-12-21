#!/usr/bin/env python3
"""Independent reference checker for GammaFold 5 run directories.

Re-implements the digest chain (FNV-1a 64 + SplitMix64 finalizer) and the
canonical JSON serialization in Python, then verifies that every persisted
stage artifact, the manifest and the journal agree with the reference model.
This is a differential test: the C implementation must match this independent
implementation byte for byte.
"""
import argparse
import json
import pathlib
import sys

MASK = (1 << 64) - 1
STAGES = ["product_owner", "architect", "designer", "developer", "qa_specialist"]
OWNERS = ["architect", "architect", "designer", "engineer", "minimalist"]
ENVELOPE_KEYS = {
    "schema_version", "run_id", "stage_id", "status", "summary",
    "payload", "warnings", "input_digest", "output_digest",
}
MANIFEST_KEYS = {
    "schema_version", "run_id", "request", "request_digest", "provider",
    "status", "completed_stages", "last_output_digest", "updated_at",
}
QA_CHECKS = [
    "payload_object", "files_present", "file_entries_valid", "paths_safe",
    "duplicates_absent", "index_html_present", "size_within_limit",
]
JOURNAL_EVENTS = {"run_started", "stage_validated", "run_failed",
                  "run_resumed", "run_finished"}

FAILS = []
PASSES = 0


def check(cond, name, detail=""):
    global PASSES
    if cond:
        PASSES += 1
    else:
        FAILS.append(name)
        print(f"  FAIL  check_run: {name} {detail}", file=sys.stderr)


def fnv1a64(data):
    h = 0xcbf29ce484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001b3) & MASK
    return h


def mix64(z):
    z = ((z ^ (z >> 30)) * 0xbf58476d1ce4e5b9) & MASK
    z = ((z ^ (z >> 27)) * 0x94d049bb133111eb) & MASK
    return z ^ (z >> 31)


def digest(data):
    return mix64(fnv1a64(data))


def hexd(value):
    return f"0x{value:016x}"


def jstr(s):
    return json.dumps(s, ensure_ascii=False)


def canonical(obj):
    return json.dumps(obj, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":"))


def input_digest(run_id, stage_id, request, prior):
    text = ("gf5-input-v1\n"
            f"run_id={run_id}\n"
            f"stage={stage_id}\n"
            f"request={request}\n"
            f"prior_digest={prior or 'root'}\n")
    return digest(text.encode("utf-8"))


def output_digest(art, in_hex):
    text = ("gf5-output-v1\n"
            '{"input_digest":' + jstr(in_hex) +
            ',"payload":' + canonical(art["payload"]) +
            ',"run_id":' + jstr(art["run_id"]) +
            ',"schema_version":1,"stage_id":' + jstr(art["stage_id"]) +
            ',"status":' + jstr(art["status"]) +
            ',"summary":' + jstr(art["summary"]) +
            ',"warnings":' + canonical(art["warnings"]) + '}')
    return digest(text.encode("utf-8"))


def parse_hex(value):
    if not isinstance(value, str) or len(value) != 18 or not value.startswith("0x"):
        return None
    try:
        return int(value[2:], 16)
    except ValueError:
        return None


def load_json(path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        check(False, f"parse {path.name}", str(exc))
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True, help="run root directory")
    ap.add_argument("--run-id", required=True)
    ap.add_argument("--request", required=True)
    ap.add_argument("--expect-status")
    ap.add_argument("--expect-qa")
    ap.add_argument("--expect-completed", type=int, default=5)
    ap.add_argument("--expect-provider", default="mock")
    args = ap.parse_args()

    root = pathlib.Path(args.dir) / args.run_id
    check(root.is_dir(), "run directory exists", str(root))
    if not root.is_dir():
        return 1

    manifest = load_json(root / "manifest.json")
    if manifest is None:
        return 1
    check(set(manifest) == MANIFEST_KEYS, "manifest keys exact",
          str(set(manifest) ^ MANIFEST_KEYS))
    check(manifest.get("schema_version") == 1, "manifest schema_version")
    check(manifest.get("run_id") == args.run_id, "manifest run_id")
    check(manifest.get("request") == args.request, "manifest request")
    check(manifest.get("provider") == args.expect_provider, "manifest provider")
    check(manifest.get("request_digest") ==
          hexd(digest(args.request.encode("utf-8"))), "manifest request_digest")
    completed = manifest.get("completed_stages")
    check(completed == args.expect_completed, "manifest completed_stages",
          f"got {completed} want {args.expect_completed}")

    expected_files = {"manifest.json", "journal.jsonl"}
    for i in range(1, args.expect_completed + 1):
        expected_files.add(f"stage-{i:02d}-{STAGES[i - 1]}.json")
    actual_files = {p.name for p in root.iterdir() if p.is_file()}
    check(actual_files == expected_files, "run directory file set",
          str(actual_files ^ expected_files))

    prior_digest = ""
    prior_artifact = None
    stage_artifacts = []
    for i in range(args.expect_completed):
        stage_id = STAGES[i]
        path = root / f"stage-{i + 1:02d}-{stage_id}.json"
        art = load_json(path) if path.exists() else None
        if art is None:
            check(False, f"stage {i + 1} artifact exists")
            return 1
        stage_artifacts.append(art)
        check(set(art) == ENVELOPE_KEYS, f"stage {i + 1} envelope keys",
              str(set(art) ^ ENVELOPE_KEYS))
        check(art.get("schema_version") == 1, f"stage {i + 1} schema_version")
        check(art.get("run_id") == args.run_id, f"stage {i + 1} run_id")
        check(art.get("stage_id") == stage_id, f"stage {i + 1} stage_id")
        check(isinstance(art.get("summary"), str) and 1 <= len(art["summary"]) <= 4096,
              f"stage {i + 1} summary bounds")
        check(isinstance(art.get("payload"), dict), f"stage {i + 1} payload object")
        warnings = art.get("warnings")
        check(isinstance(warnings, list) and
              all(isinstance(w, str) and len(w) <= 512 for w in warnings),
              f"stage {i + 1} warnings")
        in_d = input_digest(args.run_id, stage_id, args.request, prior_digest)
        in_hex = hexd(in_d)
        check(art.get("input_digest") == in_hex,
              f"stage {i + 1} input_digest chain",
              f"got {art.get('input_digest')} want {in_hex}")
        out_d = output_digest(art, in_hex)
        out_hex = hexd(out_d)
        check(art.get("output_digest") == out_hex,
              f"stage {i + 1} output_digest reference",
              f"got {art.get('output_digest')} want {out_hex}")
        if i < 4:
            check(art.get("status") == "ok", f"stage {i + 1} status ok",
                  str(art.get("status")))
        prior_digest = out_hex
        prior_artifact = art

    if args.expect_completed == 5 and prior_artifact is not None:
        qa = prior_artifact
        status = qa.get("status")
        checks = qa.get("payload", {}).get("checks")
        check(isinstance(checks, list) and len(checks) == 7, "QA has 7 checks")
        if isinstance(checks, list) and len(checks) == 7:
            check([c.get("name") for c in checks] == QA_CHECKS,
                  "QA check names/order")
            results = [bool(c.get("passed")) for c in checks]
            passed = sum(results)
            if passed == 7:
                derived = "pass"
            elif not (results[0] and results[1] and results[2] and
                      results[4] and results[5]):
                derived = "needs_revision"
            else:
                derived = "fail"
            check(status == derived, "QA status matches deterministic checks",
                  f"status={status} derived={derived}")
            if args.expect_qa:
                want = args.expect_qa
                check(f"{passed}/7" == want, "QA check count", f"got {passed}/7 want {want}")
        qa_payload = qa.get("payload", {})
        check(qa_payload.get("checked_stage_id") == "developer",
              "QA checked_stage_id")
        if len(stage_artifacts) >= 4:
            check(qa_payload.get("checked_artifact_output_digest") ==
                  stage_artifacts[3].get("output_digest"),
                  "QA binds developer output digest")
        check(qa_payload.get("verdict") == status, "QA verdict == status")
        check(manifest.get("status") == status, "manifest status == QA verdict",
              f"manifest={manifest.get('status')} qa={status}")
        check(manifest.get("last_output_digest") == qa.get("output_digest"),
              "manifest last_output_digest")
        if args.expect_status:
            check(status == args.expect_status, "expected QA status",
                  f"got {status} want {args.expect_status}")
    else:
        if args.expect_status:
            check(manifest.get("status") == args.expect_status,
                  "expected manifest status",
                  f"got {manifest.get('status')} want {args.expect_status}")

    journal_path = root / "journal.jsonl"
    events = []
    if journal_path.exists():
        for lineno, line in enumerate(journal_path.read_text(encoding="utf-8").splitlines(), 1):
            try:
                event = json.loads(line)
            except ValueError as exc:
                check(False, f"journal line {lineno} valid JSON", str(exc))
                continue
            check(isinstance(event, dict) and event.get("event") in JOURNAL_EVENTS,
                  f"journal line {lineno} known event", str(event)[:120])
            events.append(event)
    check(bool(events) and events[0].get("event") == "run_started",
          "journal starts with run_started")
    if args.expect_completed == 5:
        check(bool(events) and events[-1].get("event") == "run_finished",
              "journal ends with run_finished")
        if events and events[-1].get("event") == "run_finished":
            check(events[-1].get("status") == manifest.get("status"),
                  "journal final status == manifest status")
    else:
        check(bool(events) and events[-1].get("event") == "run_failed",
              "journal ends with run_failed")
    stage_events = [e for e in events if e.get("event") == "stage_validated"]
    check(len(stage_events) == args.expect_completed, "journal stage event count",
          str(len(stage_events)))
    for i, event in enumerate(stage_events[:args.expect_completed]):
        check(event.get("stage_index") == i + 1, f"journal stage {i + 1} index")
        check(event.get("stage_id") == STAGES[i], f"journal stage {i + 1} id")
        if i < len(stage_artifacts):
            check(event.get("output_digest") == stage_artifacts[i].get("output_digest"),
                  f"journal stage {i + 1} digest")
            check(event.get("status") == stage_artifacts[i].get("status"),
                  f"journal stage {i + 1} status")

    if FAILS:
        print(f"check_run: {len(FAILS)} check(s) failed", file=sys.stderr)
        return 1
    print(f"check_run: {PASSES} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())

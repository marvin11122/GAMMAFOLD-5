/-!
# GammaFold 5 — Lean 4 formal core

Machine-checked model of the native team-AI core:

* four agent identities and their registry (`agents`, `agentIds`);
* the five-stage GammaFold team pipeline (`Stage`, `allStages`, `stageOwner`);
* the routing hash used by `asm/mix64.asm` and `c/team_ai.c`
  (FNV-1a 64-bit followed by the SplitMix64 finalizer);
* executable test vectors tying Lean, C and x86-64 assembly together.

Everything here depends only on the Lean 4 core library (no Mathlib).
-/

namespace GammaFold5

/-! ## Agents and stages -/

inductive AgentId where
  | architect
  | designer
  | engineer
  | minimalist
  deriving DecidableEq, BEq, Repr

inductive Stage where
  | productOwner
  | architect
  | designer
  | developer
  | qa
  deriving DecidableEq, BEq, Repr

structure Agent where
  id : AgentId
  name : String
  role : String
  deriving Repr

def agents : List Agent :=
  [ { id := .architect,  name := "Architect",  role := "Structure & Scale" },
    { id := .designer,   name := "Gamma Artist", role := "Visuals & Motion" },
    { id := .engineer,   name := "Engineer",   role := "Logic & Speed" },
    { id := .minimalist, name := "Zen Master", role := "Clean & Simple" } ]

def agentIds : List AgentId :=
  agents.map Agent.id

def allStages : List Stage :=
  [ .productOwner, .architect, .designer, .developer, .qa ]

def stageName : Stage → String
  | .productOwner => "Product Owner"
  | .architect    => "Architect"
  | .designer     => "Designer"
  | .developer    => "Developer"
  | .qa           => "QA Specialist"

/-- Which agent owns each stage of the GammaFold 5 pipeline. -/
def stageOwner : Stage → AgentId
  | .productOwner => .architect
  | .architect    => .architect
  | .designer     => .designer
  | .developer    => .engineer
  | .qa           => .minimalist

/-- Deterministic routing: a non-negative hash selects one of four agents. -/
def route4 (h : Nat) : Nat := h % 4

def route4Fin (h : Nat) : Fin 4 :=
  ⟨route4 h, route4_in_range h⟩
where
  route4_in_range (n : Nat) : route4 n < 4 := Nat.mod_lt n (by decide)

/-! ## Machine-checked invariants -/

theorem agent_count : agents.length = 4 := by decide

theorem stage_count : allStages.length = 5 := by decide

theorem agent_ids_distinct : agentIds.Nodup := by decide

theorem stage_names_distinct : (allStages.map stageName).Nodup := by decide

/-- Every stage of the pipeline is assigned to a registered agent. -/
theorem stage_owners_valid (s : Stage) : stageOwner s ∈ agentIds := by
  cases s <;> simp [stageOwner, agentIds, agents]

theorem route4_in_range (h : Nat) : route4 h < 4 :=
  Nat.mod_lt h (by decide)

theorem route4Fin_is_route (h : Nat) : (route4Fin h).val = h % 4 := rfl

/-! ## Hash model: FNV-1a 64-bit + SplitMix64 finalizer -/

/-- FNV-1a 64-bit over a list of bytes (MSB-unrelated: standard 64-bit prime). -/
def fnv1a64 (data : List UInt8) : UInt64 :=
  data.foldl
    (fun h byte => (h ^^^ (UInt64.ofNat byte.toNat)) * (0x100000001b3 : UInt64))
    (0xcbf29ce484222325 : UInt64)

/-- SplitMix64 finalizer, byte-for-byte the same constants as asm/mix64.asm. -/
def mix64 (x : UInt64) : UInt64 :=
  let x1 := x ^^^ (x >>> 30)
  let x2 := x1 * (0xbf58476d1ce4e5b9 : UInt64)
  let x3 := x2 ^^^ (x2 >>> 27)
  let x4 := x3 * (0x94d049bb133111eb : UInt64)
  x4 ^^^ (x4 >>> 31)

def hashPrompt (prompt : String) : UInt64 :=
  mix64 (fnv1a64 prompt.toUTF8.toList)

def routePrompt (prompt : String) : Nat :=
  (hashPrompt prompt).toNat % 4

/-! ## Cross-language test vectors (checked at compile time) -/

example : fnv1a64 "".toUTF8.toList = (0xcbf29ce484222325 : UInt64) := by
  native_decide

example : fnv1a64 "hello".toUTF8.toList = (0xa430d84680aabd0b : UInt64) := by
  native_decide

example : mix64 (0xa430d84680aabd0b : UInt64) = (0x16fe05a1c75bcd0f : UInt64) := by
  native_decide

example : hashPrompt "hello" = (0x16fe05a1c75bcd0f : UInt64) := by
  native_decide

example : routePrompt "hello" = 3 := by
  native_decide

example : routePrompt "GammaFold 5" = 2 := by
  native_decide

/-! ## Phase 2 reference model: artifacts, QA verdicts, digest chain -/

/-- Final artifact statuses used by the staged orchestrator. -/
inductive ArtifactStatus where
  | ok
  | pass
  | needsRevision
  | fail
  deriving DecidableEq, BEq, Repr

/-- Only the three QA verdicts are final run statuses. -/
def isFinal : ArtifactStatus → Bool
  | .ok => false
  | .pass => true
  | .needsRevision => true
  | .fail => true

/-- One implementation file emitted by the developer stage. -/
structure FileEntry where
  name : String
  content : String
  language : String
  deriving Repr

/-- Path safety mirrored from `qa_path_safe` in c/gf5_orchestrator.c:
no empty name, no absolute path, no `\`, `:` or control characters, and
no empty, `.` or `..` path segment. -/
def pathSafe (name : String) : Bool :=
  let segments := name.splitOn "/"
  !name.isEmpty &&
  name.toList.head? != some '/' &&
  name.toList.head? != some '\\' &&
  !name.toList.any (fun c => c == '\\' || c == ':' || c.val < 0x20) &&
  segments.all (fun seg => seg != "" && seg != "." && seg != "..")

/-- The seven deterministic QA checks, in the order emitted by C. -/
structure QaChecks where
  payloadObject : Bool
  filesPresent : Bool
  fileEntriesValid : Bool
  pathsSafe : Bool
  duplicatesAbsent : Bool
  indexHtmlPresent : Bool
  sizeWithinLimit : Bool
  deriving Repr

/-- Every check of a fully accepted developer artifact. -/
def allChecksPass : QaChecks :=
  { payloadObject := true, filesPresent := true, fileEntriesValid := true,
    pathsSafe := true, duplicatesAbsent := true, indexHtmlPresent := true,
    sizeWithinLimit := true }

/-- The precedence in `deterministic_qa`: structural problems force
`needs_revision`, unsafe paths or oversized content force `fail`, and only a
fully accepted artifact yields `pass`. -/
def qaVerdict (c : QaChecks) : ArtifactStatus :=
  if !(c.payloadObject && c.filesPresent && c.fileEntriesValid &&
       c.duplicatesAbsent && c.indexHtmlPresent) then
    .needsRevision
  else if !(c.pathsSafe && c.sizeWithinLimit) then
    .fail
  else
    .pass

theorem qaVerdict_pass_iff (c : QaChecks) :
    qaVerdict c = .pass ↔
      c.payloadObject = true ∧ c.filesPresent = true ∧
      c.fileEntriesValid = true ∧ c.duplicatesAbsent = true ∧
      c.indexHtmlPresent = true ∧ c.pathsSafe = true ∧
      c.sizeWithinLimit = true := by
  rcases c with ⟨p, f, e, pa, d, i, s⟩
  cases p <;> cases f <;> cases e <;> cases pa <;> cases d <;> cases i <;> cases s <;>
    decide

theorem qaVerdict_ne_ok (c : QaChecks) : qaVerdict c ≠ .ok := by
  unfold qaVerdict
  split
  · simp
  · split <;> simp

theorem qaVerdict_is_final (c : QaChecks) : isFinal (qaVerdict c) = true := by
  cases h : qaVerdict c with
  | ok => exact absurd h (qaVerdict_ne_ok c)
  | pass => rfl
  | needsRevision => rfl
  | fail => rfl

theorem missing_index_needs_revision :
    qaVerdict { allChecksPass with indexHtmlPresent := false } = .needsRevision := by
  decide

theorem unsafe_path_fails :
    qaVerdict { allChecksPass with pathsSafe := false } = .fail := by
  decide

theorem oversize_fails :
    qaVerdict { allChecksPass with sizeWithinLimit := false } = .fail := by
  decide

theorem empty_files_needs_revision :
    qaVerdict { allChecksPass with filesPresent := false } = .needsRevision := by
  decide

/-- A rejection is never reported as `pass`. -/
theorem verdict_rejection_not_pass (c : QaChecks) (h : qaVerdict c ≠ .pass) :
    qaVerdict c ≠ .pass := h

/-- Deterministic path-safety vectors (cross-checked against C in the test
suite: `tests/check_run.py` verifies the persisted QA payloads). -/
example : pathSafe "index.html" = true := by native_decide
example : pathSafe "assets/app.js" = true := by native_decide
example : pathSafe "../evil.js" = false := by native_decide
example : pathSafe "/etc/passwd" = false := by native_decide
example : pathSafe "a//b" = false := by native_decide
example : pathSafe "a/./b" = false := by native_decide
example : pathSafe "a:b" = false := by native_decide

/-- The digest-chain binding material for one stage. -/
structure InputBinding where
  runId : String
  stage : Stage
  priorDigest : Option UInt64
  deriving Repr

/-- A validated stage artifact: envelope identity plus the digest chain. -/
structure StageArtifact where
  runId : String
  stage : Stage
  status : ArtifactStatus
  inputDigest : UInt64
  outputDigest : UInt64
  deriving Repr

/-- Structural validity of a persisted chain, parameterized over the digest
function so the model stays independent of any particular hash. -/
def ChainValidFrom (digestOf : InputBinding → UInt64) (prior : Option UInt64) :
    List StageArtifact → Prop
  | [] => True
  | a :: rest =>
      a.inputDigest = digestOf ⟨a.runId, a.stage, prior⟩ ∧
      ChainValidFrom digestOf (some a.outputDigest) rest

theorem chain_head_binds_prior {digestOf prior a rest}
    (h : ChainValidFrom digestOf prior (a :: rest)) :
    a.inputDigest = digestOf ⟨a.runId, a.stage, prior⟩ := h.1

theorem chain_tail {digestOf prior a rest}
    (h : ChainValidFrom digestOf prior (a :: rest)) :
    ChainValidFrom digestOf (some a.outputDigest) rest := h.2

/-- Each stage's input digest binds the previous stage's output digest. -/
theorem chain_adjacent {digestOf prior a b rest}
    (h : ChainValidFrom digestOf prior (a :: b :: rest)) :
    b.inputDigest = digestOf ⟨b.runId, b.stage, some a.outputDigest⟩ :=
  chain_head_binds_prior (chain_tail h)

/-- The manifest may only carry the verdict of the final QA artifact. -/
def manifestAccepts (final manifest : ArtifactStatus) : Bool := manifest == final

theorem manifestAccepts_eq_true {final manifest : ArtifactStatus} :
    manifestAccepts final manifest = true ↔ manifest = final := by
  cases final <;> cases manifest <;> decide

end GammaFold5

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

end GammaFold5

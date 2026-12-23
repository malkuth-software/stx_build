import Std

/-!
Case 274840. All site numbers are those of the public input, zero based.
Dates are *issue* ticks, not positions. The lower bounds quantify over
all date assignments, including solutions not reachable by the solver.
The proof does not enumerate schedules.
-/
set_option autoImplicit false
namespace Priroda.Miss

structure Dates where
  d0 : Nat
  m1 : Nat
  a2 : Nat
  d3 : Nat
  l4 : Nat
  l5 : Nat
  m6 : Nat
  m7 : Nat
  m8 : Nat
  a9 : Nat
  deriving Repr

def Dates.finish (t : Dates) := t.a9 + 1

def Dates.starts (t : Dates) :=
  [t.d0,t.m1,t.a2,t.d3,t.l4,t.l5,t.m6,t.m7,t.m8,t.a9]

def cap (width : Nat) (xs : List Nat) : Bool :=
  xs.all fun x => decide (xs.count x ≤ width)

-- The full test includes every data edge and every shared unit.
-- Each duration is the precise charge recorded in this one input.
def feasible (arm : Bool) (t : Dates) : Prop :=
  t.m1 + 3 ≤ t.a2 ∧
  t.d0 + 12 ≤ t.l4 ∧ t.d3 + 12 ≤ t.l4 ∧
  t.a2 + 1 ≤ t.l5 ∧ t.d3 + 12 ≤ t.l5 ∧
  t.d3 + 12 ≤ t.m6 ∧ t.l5 + 8 ≤ t.m6 ∧
  t.l4 + 8 ≤ t.m7 ∧ t.l5 + 8 ≤ t.m7 ∧
  t.m7 + 3 ≤ t.m8 ∧ t.m6 + 3 ≤ t.m8 ∧
  t.m6 + 3 ≤ t.a9 ∧ t.m8 + 3 ≤ t.a9 ∧
  t.d0 ≠ t.d3 ∧ t.m6 ≠ t.m7 ∧
  (arm = true → t.l4 ≠ t.l5) ∧
  [t.d0,t.m1,t.d3,t.m6,t.m7,t.m8].Nodup ∧
  cap (if arm then 2 else 4) t.starts = true

instance (arm : Bool) (t : Dates) : Decidable (feasible arm t) := by
  unfold feasible
  infer_instance

-- Both multiplies use the same load and must start on distinct ticks.
theorem fanout {arm : Bool} {t : Dates} (h : feasible arm t) :
    t.l5 + 16 ≤ t.finish ∧ t.d3 + 28 ≤ t.finish := by
  unfold Dates.finish
  unfold feasible at h
  omega

theorem lower {arm : Bool} {t : Dates} (h : feasible arm t) : 28 ≤ t.finish := by
  have hl := (fanout h).2
  omega

-- A shared heavy launch slot prevents simultaneous divides.
theorem wrong_divide {arm : Bool} {t : Dates} (h : feasible arm t)
    (first : t.d0 ≤ t.d3) : 29 ≤ t.finish := by
  have hl := (fanout h).2
  unfold feasible at h
  omega

-- On Arm the load port cannot take both reads in one tick.
theorem wrong_load {t : Dates} (h : feasible true t) (first : t.l4 ≤ t.l5) :
    30 ≤ t.finish := by
  have hl := (fanout h).1
  unfold feasible at h
  simp only [forall_const, true_implies] at h
  omega

theorem optimum_dates {arm : Bool} {t : Dates} (h : feasible arm t)
    (best : t.finish = 28) :
    t.d3 = 0 ∧ t.d0 = 1 ∧ t.l5 = 12 ∧ t.l4 = 13 ∧
    t.m6 = 20 ∧ t.m7 = 21 ∧ t.m8 = 24 ∧ t.a9 = 27 := by
  have hl := fanout h
  unfold feasible at h
  unfold Dates.finish at *
  omega

def ideal : Dates := ⟨1,2,5,0,13,12,20,21,24,27⟩
def partialRepair : Dates := ⟨0,2,5,1,14,13,21,22,25,28⟩
def stockArm : Dates := ⟨0,2,5,1,13,14,22,23,26,29⟩
def stockX86 : Dates := ⟨0,2,5,1,13,13,21,22,25,28⟩

theorem witnessed :
    feasible true ideal ∧ feasible false ideal ∧ ideal.finish = 28 ∧
    feasible true partialRepair ∧ partialRepair.d0 < partialRepair.d3 ∧ partialRepair.finish = 29 ∧
    feasible true stockArm ∧ stockArm.l4 < stockArm.l5 ∧ stockArm.finish = 30 ∧
    feasible false stockX86 ∧ stockX86.d0 < stockX86.d3 ∧ stockX86.finish = 29 := by
  decide +kernel

end Priroda.Miss

import Priroda.Semantics

set_option autoImplicit false
namespace Priroda

/- Pick one original operation by identity. Remove it only if every
operation it crosses commutes with it. No cost or policy participates.
This is also the executable certificate rule used below. -/
def extract (r : ReadOnly) (x : Op) : List Op → Option (List Op)
  | [] => none
  | y :: ys =>
    if x = y then some ys
    else if independent r y x then (extract r x ys).map (y :: ·)
    else none

def accepts (r : ReadOnly) : List Op → List Op → Bool
  | source, [] => source.isEmpty
  | source, x :: xs =>
    match extract r x source with
    | none => false
    | some rest => accepts r rest xs

variable {V W : Type} {r : ReadOnly} {m : Model V W}

theorem extract_ok (laws : Honest r m) {x : Op} {source rest : List Op}
    (h : extract r x source = some rest) :
    source.Perm (x :: rest) ∧ ∀ s, run m source s = run m (x :: rest) s := by
  induction source generalizing rest with
  | nil => simp [extract] at h
  | cons y ys ih =>
    rw [extract] at h
    split at h
    · subst y
      cases h
      exact ⟨List.Perm.refl _, fun _ => rfl⟩
    · split at h
      · rename_i free
        cases hstep : extract r x ys with
        | none => simp [hstep] at h
        | some zs =>
          simp only [hstep, Option.map_some, Option.some.injEq] at h
          subst rest
          obtain ⟨perm, same⟩ := ih hstep
          refine ⟨(List.Perm.cons y perm).trans (List.Perm.swap x y zs), ?_⟩
          intro s
          rw [run, same, run, run, run, independent_commutes laws y x s free]
      · contradiction

theorem accepted_equivalent (laws : Honest r m) {source proposed : List Op}
    (h : accepts r source proposed = true) :
    source.Perm proposed ∧ ∀ s, run m source s = run m proposed s := by
  induction proposed generalizing source with
  | nil =>
    cases source with
    | nil => exact ⟨List.Perm.nil, fun _ => rfl⟩
    | cons => contradiction
  | cons x xs ih =>
    rw [accepts] at h
    cases ex : extract r x source with
    | none => simp [ex] at h
    | some tail =>
      rw [ex] at h
      obtain ⟨perm, same⟩ := extract_ok laws ex
      obtain ⟨perm', same'⟩ := ih h
      refine ⟨perm.trans (List.Perm.cons x perm'), ?_⟩
      intro s
      rw [same, run, run, same']

def settle (r : ReadOnly) (source proposed : List Op) : List Op :=
  if accepts r source proposed then proposed else source

theorem settle_always_safe (laws : Honest r m) (source proposed : List Op) (s : State V W) :
    run m (settle r source proposed) s = run m source s := by
  unfold settle
  split
  · rename_i h
    exact ((accepted_equivalent laws h).2 s).symm
  · rfl

-- A separate scheduler theorem. The priority strategy is arbitrary,
-- including a strategy depending on the history or the selected CPU.
-- A strategy can stop or suggest a nonexistent or blocked operation.
abbrev Chooser := List Op → List Op → Option Op

def issue (r : ReadOnly) (choose : Chooser) :
    Nat → List Op → List Op → Option (List Op)
  | 0, _, remaining => if remaining.isEmpty then some [] else none
  | fuel + 1, history, remaining => do
    let x ← choose history remaining
    let rest ← extract r x remaining
    let result ← issue r choose fuel (x :: history) rest
    return x :: result

theorem issue_passes (choose : Chooser) (fuel : Nat) (history source output : List Op)
    (ok : issue r choose fuel history source = some output) :
    accepts r source output = true := by
  induction fuel generalizing history source output with
  | zero =>
    cases source <;> simp [issue] at ok
    subst output
    rfl
  | succ fuel ih =>
    cases pick : choose history source with
    | none => simp [issue, pick] at ok
    | some x =>
      cases rest : extract r x source with
      | none => simp [issue, pick, rest] at ok
      | some ys =>
        cases tail : issue r choose fuel (x :: history) ys with
        | none => simp [issue, pick, rest, tail] at ok
        | some zs =>
          simp [issue, pick, rest, tail] at ok
          subst output
          simpa [accepts, rest] using ih (x :: history) ys zs tail

theorem issue_sound (laws : Honest r m) (choose : Chooser)
    (source output : List Op) (ok : issue r choose source.length [] source = some output) :
    source.Perm output ∧ ∀ s, run m output s = run m source s := by
  obtain ⟨perm, h⟩ := accepted_equivalent laws (issue_passes choose _ _ _ _ ok)
  exact ⟨perm, fun s => (h s).symm⟩

end Priroda

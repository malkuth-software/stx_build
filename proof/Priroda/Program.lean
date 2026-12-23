import Priroda.Names

set_option autoImplicit false
namespace Priroda

/- A concrete interpretation supplies the *same* primitives for both
layouts. Literals are resolved by body, stable site and argument index.
A world can include all memory and a log of externally visible events. -/
structure Primitives (V W : Type) where
  blank : V
  immediate : Nat → Token → Nat → V
  calculate : Nat → Token → List V → V
  inspect : Nat → Token → List V → W → V
  interact : Nat → Token → List V → W → V × W

abbrev Library (V W : Type) := Nat → Procedure V W

variable {V W : Type}

def invoke (blank : V) (p : Procedure V W) (args : List V) (w : W) : V × W :=
  let out := p args w
  (out.1.headD blank, out.2)

def model (p : Primitives V W) (lib : Library V W) (body : Nat) : Model V W where
  literal := p.immediate body
  act := fun t args w =>
    if t.kind.localOnly then (p.calculate body t args, w) else
    match t.kind, t.child with
    | .call, some n | .ordered, some n | .fixed, some n =>
      invoke p.blank (lib n) args w
    | .load, _ | .call, none => (p.inspect body t args w, w)
    | _, _ => p.interact body t args w

def Consistent (r : ReadOnly) (lib : Library V W) : Prop :=
  ∀ i args w, r i = true → (lib i args w).2 = w

theorem model_honest (p : Primitives V W) (lib : Library V W)
    {r : ReadOnly} (inv : Consistent r lib) (body : Nat) :
    Honest r (model p lib body) := by
  constructor
  · rintro ⟨site, k, bank, charge, child⟩ a w h
    cases k <;> cases child <;>
      simp [model, Token.preserves, Kind.localOnly, Kind.arithmetic, invoke] at h ⊢
    exact inv _ _ _ h
  · intro t a w w' h
    simp [model, h]

theorem quiet_run {m : Model V W} {r : ReadOnly} (laws : Honest r m)
    (xs : List Op) (s : State V W)
    (h : xs.all (fun x => x.token.preserves r) = true) :
    (run m xs s).world = s.world := by
  induction xs generalizing s with
  | nil => rfl
  | cons x xs ih =>
    simp only [List.all_cons, Bool.and_eq_true] at h
    rw [run, ih _ h.2]
    exact laws.pass _ _ _ h.1

def extend (p : Primitives V W) (lib : Library V W) (n : Nat) (b : Body) : Library V W :=
  put lib n (execute (model p lib n) p.blank b)

theorem extend_ok (p : Primitives V W) {lib : Library V W} {r : ReadOnly}
    (inv : Consistent r lib) (n : Nat) (b : Body) :
    Consistent (put r n (b.quiet r)) (extend p lib n b) := by
  intro i args w hi
  by_cases eq : i = n
  · subst i
    simp only [put, if_true] at hi
    simp only [extend, put, if_true, execute, observe]
    exact quiet_run (model_honest p lib inv n) _ _ hi
  · simp only [extend, put, if_neg eq] at hi ⊢
    exact inv i args w hi

-- As in Program::add, the callee table contains only earlier definitions.
-- The C++ reader rejects missing targets. The total semantics assigns
-- an empty result to an undefined index, so no partial function is needed.
def install (p : Primitives V W) : Nat → Library V W → List Body → Library V W
  | _, lib, [] => lib
  | n, lib, b :: rest => install p (n+1) (extend p lib n b) rest

def compile (p : Primitives V W) (program : List Body) : Library V W :=
  install p 0 (fun _ _ w => ([], w)) program

def checkFrom : Nat → ReadOnly → List Body → List Body → List Layout → Bool
  | _, _, [], [], [] => true
  | n, r, a :: as, b :: bs, l :: ls =>
    bodyCheck r a b l && checkFrom (n+1) (put r n (a.quiet r)) as bs ls
  | _, _, _, _, _ => false

def check (source proposed : List Body) (layouts : List Layout) : Bool :=
  checkFrom 0 (fun _ => false) source proposed layouts

theorem install_sound (p : Primitives V W) {r : ReadOnly} {lib : Library V W}
    (inv : Consistent r lib) {n : Nat} (source proposed : List Body) (ls : List Layout)
    (h : checkFrom n r source proposed ls = true) :
    install p n lib proposed = install p n lib source := by
  induction source generalizing r lib n proposed ls with
  | nil =>
    cases proposed <;> cases ls <;> first | rfl | contradiction
  | cons a as ih =>
    cases proposed with
    | nil => cases ls <;> contradiction
    | cons b bs =>
      cases ls with
      | nil => contradiction
      | cons l ls =>
        simp only [checkFrom, Bool.and_eq_true] at h
        have same := (body_sound (model_honest p lib inv n) p.blank h.1).1
        have equation : extend p lib n b = extend p lib n a := by
          unfold extend
          rw [same]
        rw [install, install, equation]
        exact ih (extend_ok p inv n a) bs ls h.2

theorem checked_program (p : Primitives V W) (src dst : List Body) (ls : List Layout)
    (h : check src dst ls = true) : compile p dst = compile p src :=
  install_sound p (r := fun _ => false) (fun _ _ _ h => by contradiction)
    (n := 0) src dst ls h

-- A faulty, malicious or unfinished proposal is allowed here. If any
-- check fails, the only released program is the original, as a whole.
def certify (src dst : List Body) (ls : List Layout) : List Body :=
  if check src dst ls then dst else src

theorem always_equivalent (p : Primitives V W) (src dst : List Body) (ls : List Layout) :
    compile p (certify src dst ls) = compile p src := by
  unfold certify
  split
  · rename_i h
    exact checked_program p src dst ls h
  · rfl

theorem every_invocation (p : Primitives V W) (src dst : List Body) (ls : List Layout)
    (body : Nat) (inputs : List V) (w : W) :
    compile p (certify src dst ls) body inputs w = compile p src body inputs w := by
  rw [always_equivalent]

end Priroda

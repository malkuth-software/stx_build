import Std

/-!
Site identities describe operations. Their physical destination indices
can change. A slot contains an arbitrary value, including a vector or a
pointer. The world may be the entire store and an ordered event trace.
No theorem below depends on the price of an operation.
-/
set_option autoImplicit false

namespace Priroda

inductive Kind where
  | compute | mul | div | load | store | select | branch | marker
  | call | fixed | opaque | cut | ordered | external
  deriving DecidableEq, Repr

structure Token where
  site : Nat
  kind : Kind
  bank : Nat
  charge : Nat
  child : Option Nat
  deriving DecidableEq, Repr

structure Op where
  token : Token
  dst : Nat
  args : List (Option Nat)
  deriving DecidableEq, Repr

-- pure calculations are total and do not consult the shared world.
def Kind.arithmetic : Kind → Bool
  | .compute | .mul | .select => true
  | _ => false

def Kind.localOnly (k : Kind) : Bool := k.arithmetic || decide (k = .div)

def Kind.pinned : Kind → Bool
  | .branch | .marker | .fixed | .opaque | .cut => true
  | _ => false

def Kind.orderedCall : Kind → Bool
  | .ordered | .external => true
  | _ => false

-- A true entry certifies no mutation by this earlier definition.
abbrev ReadOnly := Nat → Bool

def Token.preserves (r : ReadOnly) (t : Token) : Bool :=
  t.kind.localOnly || match t.kind with
    | .load => true
    | .call => match t.child with
      | none => true
      | some n => r n
    | _ => false

def compatible (r : ReadOnly) (x y : Token) : Bool :=
  !x.kind.pinned && !y.kind.pinned &&
  (!x.kind.orderedCall || y.kind.arithmetic) &&
  (!y.kind.orderedCall || x.kind.arithmetic) &&
  (x.kind.localOnly || y.kind.localOnly || (x.preserves r && y.preserves r))

def independent (r : ReadOnly) (x y : Op) : Bool :=
  compatible r x.token y.token && decide (x.dst ≠ y.dst) &&
  decide (some x.dst ∉ y.args) && decide (some y.dst ∉ x.args)

structure State (V W : Type) where
  cells : Nat → V
  world : W

structure Model (V W : Type) where
  literal : Token → Nat → V
  act : Token → List V → W → V × W

variable {V W : Type}

-- The two obligations used for local commutation. The program theorem
-- derives both from the primitive constructors and the already checked
-- callees. No equality between whole programs is a premise.
structure Honest (r : ReadOnly) (m : Model V W) : Prop where
  pass : ∀ t a w, t.preserves r = true → (m.act t a w).2 = w
  localValue : ∀ t a w w', t.kind.localOnly = true →
    (m.act t a w).1 = (m.act t a w').1

def put (s : Nat → V) (i : Nat) (v : V) : Nat → V :=
  fun k => if k = i then v else s k

def read (f : Nat → V) (s : Nat → V) : List (Option Nat) → Nat → List V
  | [], _ => []
  | some i :: xs, k => s i :: read f s xs (k + 1)
  | none :: xs, k => f k :: read f s xs (k + 1)

def step (m : Model V W) (x : Op) (s : State V W) : State V W :=
  let a := read (m.literal x.token) s.cells x.args 0
  let p := m.act x.token a s.world
  ⟨put s.cells x.dst p.1, p.2⟩

def run (m : Model V W) : List Op → State V W → State V W
  | [], s => s
  | x :: xs, s => run m xs (step m x s)

theorem read_put (f s : Nat → V) (i : Nat) (v : V) (xs : List (Option Nat))
    (k : Nat) (h : some i ∉ xs) :
    read f (put s i v) xs k = read f s xs k := by
  induction xs generalizing k with
  | nil => rfl
  | cons a xs ih =>
    have h' : some i ∉ xs := fun e => h (List.mem_cons_of_mem _ e)
    cases a with
    | none => simp only [read, ih _ h']
    | some j =>
      have ne : j ≠ i := by
        intro eq
        subst j
        exact h List.mem_cons_self
      simp only [read, put, if_neg ne, ih _ h']

theorem put_commute (s : Nat → V) (i j : Nat) (a b : V) (h : i ≠ j) :
    put (put s i a) j b = put (put s j b) i a := by
  funext k
  by_cases eq : k = i
  · subst k
    simp [put, h]
  · simp [put, eq]

theorem pass_local {r : ReadOnly} {m : Model V W} (laws : Honest r m)
    (t : Token) (a : List V) (w : W) (h : t.kind.localOnly = true) :
    (m.act t a w).2 = w :=
  laws.pass t a w (by simp [Token.preserves, h])

theorem independent_commutes {r : ReadOnly} {m : Model V W}
    (laws : Honest r m) (x y : Op) (s : State V W)
    (h : independent r x y = true) :
    step m y (step m x s) = step m x (step m y s) := by
  simp only [independent, Bool.and_eq_true, decide_eq_true_eq] at h
  obtain ⟨⟨⟨hc, ne⟩, hx⟩, hy⟩ := h
  have modes := (Bool.and_eq_true _ _).mp hc |>.2
  simp only [Bool.or_eq_true, Bool.and_eq_true] at modes
  let a := read (m.literal x.token) s.cells x.args 0
  let b := read (m.literal y.token) s.cells y.args 0
  have rx := read_put (m.literal y.token) s.cells x.dst (m.act x.token a s.world).1 y.args 0 hx
  have ry := read_put (m.literal x.token) s.cells y.dst (m.act y.token b s.world).1 x.args 0 hy
  unfold step
  dsimp only
  rw [rx, ry]
  change State.mk (put (put s.cells x.dst (m.act x.token a s.world).1)
      y.dst (m.act y.token b (m.act x.token a s.world).2).1)
      (m.act y.token b (m.act x.token a s.world).2).2 =
    State.mk (put (put s.cells y.dst (m.act y.token b s.world).1)
      x.dst (m.act x.token a (m.act y.token b s.world).2).1)
      (m.act x.token a (m.act y.token b s.world).2).2
  rcases modes with (p | p) | ⟨p, q⟩
  · rw [pass_local laws _ _ _ p, pass_local laws _ _ _ p,
        laws.localValue x.token a (m.act y.token b s.world).2 s.world p, put_commute _ _ _ _ _ ne]
  · rw [pass_local laws _ _ _ p, pass_local laws _ _ _ p,
        laws.localValue y.token b _ s.world p, put_commute _ _ _ _ _ ne]
  · rw [laws.pass _ _ _ p, laws.pass _ _ _ q, laws.pass _ _ _ p, put_commute _ _ _ _ _ ne]

end Priroda

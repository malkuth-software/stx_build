import Priroda.Order

set_option autoImplicit false
namespace Priroda

-- The site token retains the original identity. A layout only changes
-- destination numbers and the references identifying the same values.
def Op.rename (ρ : Nat → Nat) (x : Op) : Op :=
  { x with dst := ρ x.dst, args := x.args.map (Option.map ρ) }

structure Layout where
  back : List Nat
  forward : List Nat
  deriving Repr

-- Each list covers the local name space including parameter slots.
-- Outside the finite range the interpretation is the identity.
def number (table : List Nat) (v : Nat) := table.getD v v

def Layout.ok (l : Layout) (p : Nat) : Bool :=
  decide (l.back.length = l.forward.length) &&
  (List.range l.back.length).all fun i =>
    decide (number l.back i < l.back.length) &&
    decide (number l.forward (number l.back i) = i) &&
    (decide (p ≤ i) || decide (number l.back i = i))

theorem number_outside {ns : List Nat} {i : Nat} (h : ns.length ≤ i) :
    number ns i = i := by
  simp [number, List.getD_eq_getElem?_getD, List.getElem?_eq_none h]

theorem layout_ok {l : Layout} {p : Nat} (h : l.ok p = true) :
    Function.Injective (number l.back) ∧
    (∀ i, i < p → number l.back i = i) ∧
    (∀ i, p ≤ i → p ≤ number l.back i) := by
  simp only [Layout.ok, Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true, List.mem_range,
             Bool.or_eq_true] at h
  have inj : Function.Injective (number l.back) := by
    apply Function.LeftInverse.injective (g := number l.forward)
    intro i
    by_cases e : i < l.back.length
    · exact (h.2 i e).1.2
    · have hb : l.back.length ≤ i := Nat.le_of_not_gt e
      rw [number_outside hb, number_outside (h.1 ▸ hb : l.forward.length ≤ i)]
  have fixed : ∀ i, i < p → number l.back i = i := by
    intro i hi
    by_cases e : i < l.back.length
    · exact (h.2 i e).2.resolve_left (Nat.not_le.mpr hi)
    · exact number_outside (Nat.le_of_not_gt e)
  refine ⟨inj, fixed, ?_⟩
  intro i hi
  apply Nat.le_of_not_gt
  intro bad
  have eq := inj (fixed (number l.back i) bad)
  omega

variable {V W : Type}

theorem read_rename (ρ : Nat → Nat) (f s : Nat → V) (args : List (Option Nat)) (k : Nat) :
    read f (s ∘ ρ) args k = read f s (args.map (Option.map ρ)) k := by
  induction args generalizing k with
  | nil => rfl
  | cons a xs ih =>
    cases a <;> simp only [read, List.map_cons, Option.map, Function.comp_apply, ih]

def view (ρ : Nat → Nat) (s : State V W) : State V W :=
  ⟨s.cells ∘ ρ, s.world⟩

theorem put_rename (ρ : Nat → Nat) (inj : Function.Injective ρ)
    (s : Nat → V) (i : Nat) (v : V) :
    put (s ∘ ρ) i v = put s (ρ i) v ∘ ρ := by
  funext j
  simp [put, inj.eq_iff]

theorem step_rename (m : Model V W) (ρ : Nat → Nat) (inj : Function.Injective ρ)
    (x : Op) (s : State V W) :
    step m x (view ρ s) = view ρ (step m (x.rename ρ) s) := by
  simp only [view, step, Op.rename, read_rename, put_rename ρ inj]

theorem run_rename (m : Model V W) (ρ : Nat → Nat) (inj : Function.Injective ρ)
    (xs : List Op) (s : State V W) :
    run m xs (view ρ s) = view ρ (run m (xs.map (Op.rename ρ)) s) := by
  induction xs generalizing s with
  | nil => rfl
  | cons x xs ih =>
    simp only [run, List.map_cons, step_rename m ρ inj, ih]

structure Body where
  contract : Nat
  independentCall : Bool
  resultBank : Nat
  parameters : List Nat
  code : List Op
  exports : List Nat
  deriving Repr

def Body.quiet (r : ReadOnly) (b : Body) : Bool :=
  b.code.all fun op => op.token.preserves r

def bodyCheck (r : ReadOnly) (before after : Body) (l : Layout) : Bool :=
  decide (before.contract = after.contract) &&
  decide (before.independentCall = after.independentCall) &&
  decide (before.resultBank = after.resultBank) &&
  decide (before.parameters = after.parameters) &&
  l.ok before.parameters.length &&
  decide (before.exports = after.exports.map (number l.back)) &&
  accepts r before.code (after.code.map (Op.rename (number l.back)))

-- Every parameter has a named slot, even when the value is unused.
-- Unwritten non-parameter cells have a single arbitrary initial value.
def initial (p : Nat) (values : List V) (blank : V) (w : W) : State V W :=
  ⟨fun i => if i < p then values.getD i blank else blank, w⟩

def observe (xs : List Nat) (s : State V W) : List V × W :=
  (xs.map s.cells, s.world)

abbrev Procedure (V W : Type) := List V → W → List V × W

def execute (m : Model V W) (blank : V) (b : Body) : Procedure V W :=
  fun vs w => observe b.exports (run m b.code (initial b.parameters.length vs blank w))

theorem input_rename {l : Layout} {p : Nat} (ok : l.ok p = true)
    (values : List V) (blank : V) (w : W) :
    initial p values blank w = view (number l.back) (initial p values blank w) := by
  obtain ⟨_, fixp, outside⟩ := layout_ok ok
  unfold initial view
  congr 1
  funext i
  by_cases e : i < p
  · simp [fixp i e]
  · simp [e, Nat.not_lt.mpr (outside i (Nat.le_of_not_gt e))]

theorem body_sound {r : ReadOnly} {m : Model V W} (laws : Honest r m)
    (blank : V) {before after : Body} {l : Layout}
    (h : bodyCheck r before after l = true) :
    execute m blank after = execute m blank before ∧ after.quiet r = before.quiet r := by
  simp only [bodyCheck, Bool.and_eq_true, decide_eq_true_eq] at h
  obtain ⟨⟨⟨⟨⟨⟨_, _⟩, _⟩, params⟩, layout⟩, exports⟩, order⟩ := h
  obtain ⟨perm, same⟩ := accepted_equivalent laws order
  constructor
  · funext vs w
    unfold execute
    rw [← params]
    let s := initial before.parameters.length vs blank w
    rw [show run m after.code s = view (number l.back)
        (run m (after.code.map (Op.rename (number l.back))) s) from
        (congrArg (run m after.code) (input_rename layout vs blank w)).trans
          (run_rename m _ (layout_ok layout).1 after.code s)]
    rw [← same, exports]
    simp only [observe, view, List.map_map, s]
  · apply Bool.eq_iff_iff.mpr
    simp only [Body.quiet, List.all_eq_true]
    constructor
    · intro ha x hx
      obtain ⟨v, hv, rfl⟩ := List.mem_map.mp (perm.mem_iff.mp hx)
      exact ha v hv
    · intro hb y hy
      exact hb (y.rename (number l.back)) (perm.mem_iff.mpr (List.mem_map_of_mem hy))

end Priroda

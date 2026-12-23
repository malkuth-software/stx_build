import Priroda.Order

/-!
The scheduling invariant behind Scene::issue. The choice of a frontier bit
is arbitrary. A storage veto, another tie-break, or a missed opportunity
can remove choices. None can invalidate a completed issue sequence.
-/
set_option autoImplicit false
namespace Priroda.Frontier

abbrev Mask := BitVec 32
abbrev Parents := Nat → Mask
def key (x : Op) := x.token.site
def bit (i : Nat) : Mask := 1#32 <<< i
abbrev has (m : Mask) (i : Nat) := m.getLsbD i = true

theorem bounded {m : Mask} {i : Nat} (h : has m i) : i < 32 := by
  apply Nat.lt_of_not_ge
  intro bad
  simp [has, BitVec.getLsbD_of_ge m i bad] at h

theorem bit_iff (i j : Nat) : has (bit i) j ↔ j = i ∧ j < 32 := by
  unfold has bit
  rw [BitVec.getLsbD_shiftLeft, BitVec.getLsbD_one]
  simp
  omega

theorem drop_iff {m : Mask} {i : Nat} (hit : has m i) (j : Nat) :
    has (m ^^^ bit i) j ↔ has m j ∧ j ≠ i := by
  by_cases e : j = i
  · subst j
    have t := (bit_iff i i).mpr ⟨rfl, bounded hit⟩
    unfold has at *
    simp [BitVec.getLsbD_xor, t, hit]
  · have off : (bit i).getLsbD j = false := by
      apply Bool.eq_false_iff.mpr
      exact fun on => e ((bit_iff i j).mp on).1
    simp [has, BitVec.getLsbD_xor, off, e]

theorem union_iff (x y : Mask) (j : Nat) :
    has (x ||| y) j ↔ has x j ∨ has y j := by
  simp [has, BitVec.getLsbD_or]

theorem ready_iff (g : Parents) (p : Mask) (i : Nat) :
    (g i &&& p) = 0 ↔ ∀ j, has p j → ¬has (g i) j := by
  constructor
  · intro h j live edge
    have q := congrArg (fun m : Mask => m.getLsbD j) h
    unfold has at live edge
    simp [BitVec.getLsbD_and, live, edge] at q
  · intro free
    apply BitVec.eq_of_getLsbD_eq
    intro j _
    cases e : p.getLsbD j with
    | false => simp [BitVec.getLsbD_and,e]
    | true =>
      have a := Bool.eq_false_iff.mpr (free j e)
      simp [BitVec.getLsbD_and, a]

inductive Path (g : Parents) : Nat → Nat → Prop where
  | direct {i j} : has (g j) i → Path g i j
  | more {i j k} : Path g i j → has (g k) j → Path g i k

-- Ordered pairs may be represented by chains, as with last-store edges.
def Covers (r : ReadOnly) (g : Parents) (xs : List Op) :=
  xs.Pairwise (fun x y => key x ≠ key y ∧ (independent r x y = true ∨ Path g (key x) (key y)))

structure Valid (r : ReadOnly) (g : Parents) (p f : Mask) (xs : List Op) : Prop where
  cover : Covers r g xs
  live : ∀ i, has p i ↔ i ∈ xs.map key
  closed : ∀ i j, has p i → has (g j) i → has p j
  enabled : ∀ i, has f i → has p i ∧ (g i &&& p) = 0

variable {r : ReadOnly} {g : Parents} {p f : Mask} {xs : List Op}

theorem predecessor_pending (h : Valid r g p f xs) {i j : Nat}
    (path : Path g i j) (pending : has p i) : has p j ∧ (g j &&& p) ≠ 0 := by
  induction path with
  | direct edge =>
    exact ⟨h.closed _ _ pending edge, fun z => (ready_iff ..).mp z _ pending edge⟩
  | more _ edge ih =>
    have prev := ih.1
    exact ⟨h.closed _ _ prev edge, fun z => (ready_iff ..).mp z _ prev edge⟩

theorem extract_ready (cov : Covers r g xs) {x : Op} (occurs : x ∈ xs)
    (free : ∀ y ∈ xs, ¬Path g (key y) (key x)) :
    ∃ rest, extract r x xs = some rest ∧ rest.Sublist xs ∧
      (∀ i, i ∈ rest.map key ↔ i ∈ xs.map key ∧ i ≠ key x) ∧
      rest.length + 1 = xs.length := by
  induction xs with
  | nil => contradiction
  | cons y ys ih =>
    obtain ⟨head, tail⟩ := List.pairwise_cons.mp cov
    by_cases eq : x = y
    · subst y
      refine ⟨ys, by simp [extract], (List.Sublist.refl _).cons _, ?_, rfl⟩
      intro i
      have missing : key x ∉ ys.map key := by
        intro hx
        obtain ⟨z, hz, he⟩ := List.mem_map.mp hx
        exact (head z hz).1 he.symm
      by_cases e : i = key x <;> simp [e,missing]
    · have mem := (List.mem_cons.mp occurs).resolve_left eq
      have move := (head x mem).2.resolve_right (free y List.mem_cons_self)
      obtain ⟨zs,pull,sub,keys,size⟩ := ih tail mem (fun z hz => free z (List.mem_cons_of_mem _ hz))
      refine ⟨y::zs, by simp [extract,eq,move,pull], sub.cons₂ _, ?_, by simp [size]⟩
      intro i
      simp only [List.map_cons, List.mem_cons, keys]
      by_cases e : i = key y
      · simp [e,(head x mem).1]
      · simp [e]

-- The list describes the children visited by the bit scan. Only an
-- actual successor with no pending predecessor can enter the frontier.
def release (g : Parents) (now : Mask) (i : Nat) : List Nat → Mask
  | [] => 0
  | j :: js =>
    let rest := release g now i js
    if has (g j) i ∧ j ≠ i ∧ (g j &&& now) = 0 then bit j ||| rest else rest

theorem released {now : Mask} {i k : Nat} (children : List Nat)
    (added : has (release g now i children) k) :
    has (g k) i ∧ k ≠ i ∧ (g k &&& now) = 0 := by
  induction children with
  | nil => simp [has,release] at added
  | cons j js ih =>
    simp only [release] at added
    split at added
    · rename_i eligible
      rcases (union_iff ..).mp added with same | old
      · rw [((bit_iff j k).mp same).1]
        exact eligible
      · exact ih old
    · exact ih added

theorem advance (v : Valid r g p f xs) {i : Nat} (hit : has f i)
    (children : List Nat) :
    ∃ x rest, key x = i ∧ extract r x xs = some rest ∧ rest.length + 1 = xs.length ∧
      Valid r g (p ^^^ bit i) ((f ^^^ bit i) ||| release g (p ^^^ bit i) i children) rest := by
  obtain ⟨here,ready⟩ := v.enabled i hit
  obtain ⟨x,mem,eq⟩ := List.mem_map.mp ((v.live i).mp here)
  have free : ∀ y ∈ xs, ¬Path g (key y) (key x) := by
    intro y hy path
    rw [eq] at path
    exact (predecessor_pending v path ((v.live _).mpr (List.mem_map_of_mem hy))).2 ready
  obtain ⟨rest,pull,sub,keys,size⟩ := extract_ready v.cover mem free
  refine ⟨x,rest,eq,pull,size,v.cover.sublist sub,?_,?_,?_⟩
  · intro j
    rw [drop_iff here, keys, eq, v.live]
  · intro a b pa dep
    have old := ((drop_iff here a).mp pa).1
    apply (drop_iff here b).mpr
    refine ⟨v.closed a b old dep, ?_⟩
    intro e
    subst b
    exact (ready_iff ..).mp ready a old dep
  · intro k fk
    rcases (union_iff ..).mp fk with old | new
    · obtain ⟨on,neq⟩ := (drop_iff hit k).mp old
      obtain ⟨live,clear⟩ := v.enabled k on
      exact ⟨(drop_iff here k).mpr ⟨live,neq⟩, (ready_iff ..).mpr
        (fun j p' => (ready_iff ..).mp clear j ((drop_iff here j).mp p').1)⟩
    · obtain ⟨dep,neq,clear⟩ := released children new
      exact ⟨(drop_iff here k).mpr ⟨v.closed i k here dep,neq⟩,clear⟩

-- Authenticated choices in the loop are restricted only by frontier.
-- The traversed child list can be in any order and may be incomplete.
inductive Issued (g : Parents) : Mask → Mask → List Nat → Prop where
  | stop {p f} : Issued g p f []
  | take {p f i ids} (children : List Nat) (member : has f i)
       (next : Issued g (p ^^^ bit i)
         ((f ^^^ bit i) ||| release g (p ^^^ bit i) i children) ids) :
       Issued g p f (i :: ids)

theorem complete_accepts {ids : List Nat} (v : Valid r g p f xs)
    (trace : Issued g p f ids) (count : ids.length = xs.length) :
    ∃ result, result.map key = ids ∧ accepts r xs result = true := by
  induction trace generalizing xs with
  | stop =>
    have e := List.length_eq_zero_iff.mp count.symm
    subst xs
    exact ⟨[],rfl,rfl⟩
  | take children hit _ ih =>
    obtain ⟨x,rest,k,pull,size,valid⟩ := advance v hit children
    obtain ⟨output,keys,checked⟩ := ih valid (by simp at count; omega)
    exact ⟨x::output, by simp [k,keys], by simp [accepts,pull,checked]⟩

theorem frontier_safe {V W : Type} {m : Model V W} (laws : Honest r m)
    {ids : List Nat} (v : Valid r g p f xs) (trace : Issued g p f ids)
    (count : ids.length = xs.length) :
    ∃ result, result.map key = ids ∧ xs.Perm result ∧
      ∀ s, run m result s = run m xs s := by
  obtain ⟨result,keys,check⟩ := complete_accepts v trace count
  obtain ⟨perm,equal⟩ := accepted_equivalent laws check
  exact ⟨result,keys,perm,fun s => (equal s).symm⟩

end Priroda.Frontier

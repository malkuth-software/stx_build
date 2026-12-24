import Priroda.Frontier

/-!
A graph constructor for the proof. The relation on conflicting pairs is
computed, not postulated. A sparse implementation can also use the frontier
theorem with paths through omitted, redundant predecessor edges.
-/
set_option autoImplicit false
namespace Priroda.Frontier

def pack : List Nat → Mask
  | [] => 0
  | a :: as => bit a ||| pack as

theorem has_pack (xs : List Nat) (i : Nat) :
    has (pack xs) i ↔ i ∈ xs ∧ i < 32 := by
  induction xs with
  | nil => simp [pack,has]
  | cons a as ih =>
    simp only [pack, union_iff, bit_iff, ih, List.mem_cons]
    exact or_and_right.symm

def blockers (r : ReadOnly) (xs : List Op) (y : Op) : List Op :=
  xs.filter (fun x => decide (key x < key y) && !independent r x y)

def graph (r : ReadOnly) (xs : List Op) : Parents := fun j =>
  pack ((xs.filter (fun y => decide (key y = j))).flatMap
          (fun y => (blockers r xs y).map key))

def pending (xs : List Op) := pack (xs.map key)
def initial (g : Parents) (xs : List Op) :=
  pack ((xs.map key).filter (fun i => decide (g i = 0)))

variable {r : ReadOnly} {xs : List Op}

theorem graph_covers (order : xs.Pairwise (fun x y => key x < key y))
    (small : ∀ x ∈ xs, key x < 29) : Covers r (graph r xs) xs := by
  apply List.Pairwise.imp_of_mem _ order
  intro x y hx hy lt
  refine ⟨Nat.ne_of_lt lt, ?_⟩
  by_cases h : independent r x y = true
  · exact Or.inl h
  · apply Or.inr
    apply Path.direct
    refine (has_pack _ _).mpr ⟨?_,Nat.lt_trans (small x hx) (by decide)⟩
    apply List.mem_flatMap.mpr
    refine ⟨y, List.mem_filter.mpr ⟨hy,by simp⟩, ?_⟩
    apply List.mem_map_of_mem
    exact List.mem_filter.mpr ⟨hx, by simp [lt,h]⟩

theorem start_valid (order : xs.Pairwise (fun x y => key x < key y))
    (small : ∀ x ∈ xs, key x < 29) :
    Valid r (graph r xs) (pending xs) (initial (graph r xs) xs) xs := by
  have width : ∀ i ∈ xs.map key, i < 32 := by
    intro i hi
    obtain ⟨x,hx,rfl⟩ := List.mem_map.mp hi
    exact Nat.lt_trans (small x hx) (by decide)
  refine ⟨graph_covers order small, ?_, ?_, ?_⟩
  · intro i
    exact ⟨fun h => ((has_pack _ _).mp h).1,
      fun h => (has_pack _ _).mpr ⟨h,width i h⟩⟩
  · intro i j _ parent
    obtain ⟨y,hy,_⟩ := List.mem_flatMap.mp ((has_pack _ _).mp parent).1
    obtain ⟨mem,test⟩ := List.mem_filter.mp hy
    have eq : key y = j := of_decide_eq_true test
    subst j
    exact (has_pack _ _).mpr ⟨List.mem_map_of_mem mem, Nat.lt_trans (small y mem) (by decide)⟩
  · intro i chosen
    obtain ⟨inside,lt⟩ := (has_pack _ _).mp chosen
    obtain ⟨mem,test⟩ := List.mem_filter.mp inside
    have zero : graph r xs i = 0 := of_decide_eq_true test
    exact ⟨(has_pack _ _).mpr ⟨mem,lt⟩, by simp [zero]⟩

-- No hypothesis that the result is a permutation, preserves dependencies,
-- has correct parent masks, or was chosen by an optimal priority strategy.
theorem dispatch_safe {V W : Type} {m : Model V W} (laws : Honest r m)
    (order : xs.Pairwise (fun x y => key x < key y))
    (small : ∀ x ∈ xs, key x < 29)
    {ids : List Nat}
    (trace : Issued (graph r xs) (pending xs) (initial (graph r xs) xs) ids)
    (count : ids.length = xs.length) :
    ∃ result, result.map key = ids ∧ xs.Perm result ∧
      ∀ s, run m result s = run m xs s :=
  frontier_safe laws (start_valid order small) trace count

end Priroda.Frontier

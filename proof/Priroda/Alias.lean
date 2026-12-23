import Priroda.Program

/-!
A concrete witness for a lying independence declaration. Inputs are
aliased references to one cell. A child writes one to that cell.
The two calls to inspect below see zero then one in the source.
A permutation preserving all ordinary SSA edges can still change that.
-/
set_option autoImplicit false
namespace Priroda.Alias

def algebra : Primitives Nat Nat where
  blank := 0
  immediate := fun _ _ _ => 1
  calculate := fun _ _ xs => xs.sum
  inspect := fun _ _ _ world => world
  interact := fun _ _ xs _ => (0, xs.getD 1 0)

def child : Body :=
  ⟨1, true, 1, [1],
   [⟨⟨0, .store, 0, 2, none⟩, 1, [some 0, none]⟩,
    ⟨⟨1, .compute, 1, 1, none⟩, 2, [some 0]⟩], [2]⟩

def parent : Body :=
  ⟨2, false, 1, [1,1,1],
   [⟨⟨0, .load, 1, 8, none⟩, 3, [some 0]⟩,
    ⟨⟨1, .call, 1, 1, some 0⟩, 4, [some 2]⟩,
    ⟨⟨2, .load, 1, 8, none⟩, 5, [some 1]⟩,
    ⟨⟨3, .compute, 1, 1, none⟩, 6, [some 3, some 5]⟩,
    ⟨⟨4, .compute, 1, 1, none⟩, 7, [some 4, some 6]⟩], [7]⟩

def unsafeParent : Body :=
  ⟨2, false, 1, [1,1,1],
   [⟨⟨0, .load, 1, 8, none⟩, 3, [some 0]⟩,
    ⟨⟨2, .load, 1, 8, none⟩, 4, [some 1]⟩,
    ⟨⟨1, .call, 1, 1, some 0⟩, 5, [some 2]⟩,
    ⟨⟨3, .compute, 1, 1, none⟩, 6, [some 3, some 4]⟩,
    ⟨⟨4, .compute, 1, 1, none⟩, 7, [some 5, some 6]⟩], [7]⟩

def swapNames : List Layout :=
  [⟨[0,1,2], [0,1,2]⟩, ⟨[0,1,2,3,5,4,6,7], [0,1,2,3,5,4,6,7]⟩]

theorem concrete_difference :
    compile algebra [child, parent] 1 [0,0,0] 0 = ([1],1) ∧
    compile algebra [child, unsafeParent] 1 [0,0,0] 0 = ([0],1) := by
  decide +kernel

theorem caught :
    check [child, parent] [child, unsafeParent] swapNames = false := by
  decide +kernel

theorem retained :
    certify [child, parent] [child, unsafeParent] swapNames = [child, parent] := by
  simp [certify, caught]

end Priroda.Alias

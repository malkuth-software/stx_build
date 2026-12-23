import Priroda.Program
import Priroda.Alias
import Priroda.Miss
import Priroda.Boundary

/- Lean should list only its standard logical foundations. All three
frontier results are parametric in the scheduling policy. -/
#print axioms Priroda.independent_commutes
#print axioms Priroda.issue_sound
#print axioms Priroda.Frontier.frontier_safe
#print axioms Priroda.Frontier.dispatch_safe
#print axioms Priroda.accepted_equivalent
#print axioms Priroda.run_rename
#print axioms Priroda.body_sound
#print axioms Priroda.checked_program
#print axioms Priroda.always_equivalent
#print axioms Priroda.every_invocation

#print axioms Priroda.Alias.concrete_difference
#print axioms Priroda.Alias.caught
#print axioms Priroda.Alias.retained

#print axioms Priroda.Miss.fanout
#print axioms Priroda.Miss.lower
#print axioms Priroda.Miss.wrong_divide
#print axioms Priroda.Miss.wrong_load
#print axioms Priroda.Miss.optimum_dates
#print axioms Priroda.Miss.witnessed

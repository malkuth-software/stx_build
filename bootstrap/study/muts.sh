D=/Volumes/Storage/priroda/coder/scripts; B=bootstrap/llvm
sh $D/mut.sh sources $B/folds.cpp 's/if (std::find(met.begin(),met.end(),from)==met.end()) met.push_back(from);/if (met.size()<2U) met.push_back(from);/' &
sh $D/mut.sh pinned $B/branches.cpp 's/item.pinned=stays(\*item.instruction);/item.pinned=false;/' &
wait
sh $D/mut.sh writers $B/sinking.cpp 's/if (op.mayWriteToMemory()) writers_.push_back(&op);//' &
sh $D/mut.sh raise $B/branches.cpp 's/if (home \&\& !stx_gate::study().raise) {/if (false) {/' &
wait

. /Volumes/Storage/priroda/coder/scripts/env.sh; T=tree
ls $T/bootstrap/llvm/*.cpp $T/scheduler/llvm/*.cpp $T/bootstrap/tests/*.cpp | grep -v "check.cpp\|count_driver" | xargs -P 6 -n 1 sh scripts/cc1.sh

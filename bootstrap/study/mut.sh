# usage: mut.sh name file sed-expression
. /Volumes/Storage/priroda/coder/scripts/env.sh; rm -rf mut-$1 outmut-$1; cp -r tree mut-$1
/usr/bin/sed -i '' "$3" mut-$1/$2; cmp -s tree/$2 mut-$1/$2 && echo "NO CHANGE $1"
python3 -B mut-$1/bootstrap/tests/run.py core outmut-$1 --include /opt/homebrew/opt/llvm@23/include --link /opt/homebrew/opt/llvm@23/lib/libLLVM.dylib --native arm64-apple-macosx26.0.0 apple-m1 > mut-$1.log 2>&1
echo "== $1: $(grep -v '^apple-m1 {\|^cortex\|^branches\|^memory\|^kernel' mut-$1.log | tail -2 | cut -c1-160)"; rm -rf mut-$1 outmut-$1

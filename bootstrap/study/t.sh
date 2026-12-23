. /Volumes/Storage/priroda/coder/scripts/env.sh; rm -rf out$1
python3 -B tree/bootstrap/tests/run.py core out$1 --include /opt/homebrew/opt/llvm@23/include --link /opt/homebrew/opt/llvm@23/lib/libLLVM.dylib --native arm64-apple-macosx26.0.0 apple-m1 $2 > t$1.log 2>&1; tail -${3:-25} t$1.log | cut -c1-${4:-400}

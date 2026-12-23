. /Volumes/Storage/priroda/coder/scripts/env.sh
[ -d core-build ] || { cmake -S core -B core-build -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release >/dev/null && nice ninja -C core-build -j 6 stx_priroda_stalls > core.log; }
rm -rf shaper; nice python3 -B tree/bootstrap/tools/compiler.py $STOCK tree/scheduler core core-build shaper > b.log 2>&1; tail -8 b.log | cut -c1-1500; ls -la shaper/clang-23

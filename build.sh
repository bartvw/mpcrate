#!/bin/sh
# Build mpcrate for the MPC Sample (aarch64) and run the offline engine tests.
#
# Uses a local Docker image with the toolchain (see build/Dockerfile). Create it once:
#   docker build --platform linux/arm64 -t mpcrate-build:noble build/
# Then:
#   sh build.sh
# Outputs go to out/: the plugin .so, mpcrate-probe and test_engine (all aarch64).
# The build runs with --network none: nothing is downloaded at build time.
set -e
cd "$(dirname "$0")"
mkdir -p out
docker run --rm --network none -v "$PWD":/src -w /src mpcrate-build:noble sh -c '
set -e
SPX=third_party/speexdsp-1.2.1
CF="-O2 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -DUSE_NEON -I. -I$SPX/include -I$SPX/include/speex"
echo "== engine test (offline simulation, no audio hardware)"
gcc $CF -o out/test_engine test_engine.c rate_engine.c -lm
out/test_engine | tail -n 1
strip out/test_engine
echo "== plugin"
gcc $CF -fPIC -DPIC -shared -o out/libasound_module_pcm_mpcrate.so mpcrate.c rate_engine.c \
    -Wl,--version-script=mpcrate.map -Wl,-z,defs -lasound -lm
strip out/libasound_module_pcm_mpcrate.so
gcc -O2 -Wall -o out/mpcrate-probe mpcrate-probe.c -lasound
strip out/mpcrate-probe
echo "exports:"; nm -D --defined-only out/libasound_module_pcm_mpcrate.so | grep -v " A "
'
ls -l out/

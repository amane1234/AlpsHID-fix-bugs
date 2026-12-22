#!/bin/sh
# Builds target/obj/alps_core.o: one object with the alps_core_* functions and nothing else, the file to link
# into the kext in place of AlpsCore.c (together with AlpsHID/AlpsCoreLog.c).
#
#   ./build-object.sh                              # for the host
#   TARGET=x86_64-apple-darwin ./build-object.sh   # for the kext (needs: rustup target add x86_64-apple-darwin)
#   FEATURES=test-exports ./build-object.sh        # target/obj/alps_core-test-exports.o, for the host tests
#
# It fails if the object needs a symbol other than alps_core_log (AlpsCoreLog.c) and the memory functions
# of libkern: a panic, unwinding, formatting or 128-bit division helper would mean a change pulled in the
# Rust runtime.
set -eu
cd "$(dirname "$0")"
mkdir -p target/obj
out=target/obj/alps_core${FEATURES:+-$FEATURES}.o
rm -f "$out"
# cargo does not run rustc again for an unchanged crate, and then no object is written
touch src/lib.rs
# no-redzone: kernel code must not use the red zone below the stack pointer (clang -mkernel does the same)
# fat LTO folds the used part of core into this object and drops the rest
cargo rustc --release --lib --crate-type=staticlib ${FEATURES:+--features "$FEATURES"} ${TARGET:+--target "$TARGET"} -- \
    -C lto=fat -C embed-bitcode=yes -C no-redzone=yes --emit=obj="$out"
undefined=$(nm -u "$out" | awk '{print $NF}' | sort -u)
echo "undefined symbols: $(echo $undefined | tr '\n' ' ')"
for symbol in $undefined; do
    case $symbol in
        memset|memcpy|memmove|memcmp|bcmp|___bzero|_memset|_memcpy|_memmove|_memcmp|_bcmp) ;;
        alps_core_log|_alps_core_log) ;;
        *) echo "unexpected undefined symbol: $symbol" >&2; exit 1 ;;
    esac
done
echo "exported symbols: $(nm -g --defined-only "$out" | awk '{print $NF}' | sort | tr '\n' ' ')"

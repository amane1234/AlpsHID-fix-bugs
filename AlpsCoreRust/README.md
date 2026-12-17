# AlpsCoreRust

`AlpsHID/AlpsCore.c` ported to Rust: the same `alps_core_*` functions with the same C ABI (`AlpsHID/AlpsCore.h`), so the IOKit glue in `AlpsHID.cpp` and the tests are unchanged. The kext links this crate's object in place of `AlpsCore.c`. `AlpsCore.c` stays in the repository as the reference the Rust code is compared with.

- `src/lib.rs`: struct mirrors (`#[repr(C)]`, size and offset checked at compile time against the C layout), device setup and retry, wake recovery, input state, the delivery queue.
- `src/protocol.rs`: the helpers of `AlpsProtocol.h` the core needs (checksum, request packets, T4 reply check, contact and trackstick decoding, geometry), on byte slices. With the `test-exports` feature they are also exported as `alps_rs_*`, so that `Tests/RustProtocolDiff.c` can compare them with the header.
- `../AlpsHID/AlpsCoreLog.c`: `alps_core_log()`, the one piece that must be C. `ops.log` takes a `va_list`, which Rust cannot build, so Rust calls this variadic function and it forwards to `ops.log`.

`no_std`, no allocation of its own (delivery records come from `ops.alloc`), no globals, `panic=abort` with a trapping panic handler. Indexing is bounds-checked, and arithmetic that wraps in C uses `wrapping_*`. Client callbacks re-enter the core, so no reference to the core is held across a call into the platform; everything goes through the raw pointer, and the fields that other threads read (`ready`, `lid_state`, `client`, `key_time`, `touchpad_disabled`) are accessed with atomics.

**Where the unsafe code is.** The crate denies `unsafe_op_in_unsafe_fn`. All access to the core, its ops, the delivery records and the platform's feature buffer is in the private `access` module of `src/lib.rs`: `CoreRef` (one read or write per field, the atomic fields, the ops, `alps_core_log()`), `Delivery` and `FeatureOps`/`FeatureBuffer` can only be made from pointers that C passed in or that the core holds, and their methods are safe. The `alps_core_*` entry points turn the pointer into a `CoreRef` and call the core, which is safe code. In `src/protocol.rs` only the `alps_rs_*` test exports touch pointers.

## Build

```bash
./build-object.sh                              # host
TARGET=x86_64-apple-darwin ./build-object.sh   # kext (rustup target add x86_64-apple-darwin)
```

The result is `target/obj/alps_core.o`, one object holding only the exported functions. The script fails if the object needs any symbol other than `alps_core_log` and `memset`/`memcpy`/`memmove`/`memcmp`/`bcmp`. The Xcode project runs it as the first build phase and links the object through `OTHER_LDFLAGS`; `AlpsCoreLog.c` is compiled as usual.

## Test

```bash
cargo test --lib                 # Rust unit tests
make -C ../Tests test-rust       # the C tests against the Rust object
```

`test-rust` builds the object with `FEATURES=test-exports` and runs, under ASan and UBSan: `AlpsCoreTests.c` (the same tests as for the C core), `RustProtocolDiff.c` (the protocol helpers against `AlpsProtocol.h`) and a replay of `fuzz_core.c` with 100,000 random inputs (`fuzz_replay.c`). libFuzzer itself still needs clang: `make -C ../Tests run-fuzz` fuzzes the C core.

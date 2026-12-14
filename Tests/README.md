# Driver tests

The driver logic is plain C with no IOKit dependency; `AlpsHID/AlpsHID.cpp` is only the IOKit glue (the `IOHIDEventService` subclass, locks, timers, HID transport and VoodooInput messages), because IOKit drivers must be C++ classes.

- `AlpsHID/AlpsProtocol.h`: report layouts, packet building and decoding, geometry.
- `AlpsHID/AlpsCore.h`, `AlpsCore.c`: device setup and retry, power and wake recovery, input state, the touchpad and lid switches, the delivery queue. The platform is reached only through `struct alps_core_ops`.
- `Tests/FakePlatform.h`: a simulated touchpad (register file, failure injection) and platform that also checks the core's contract: client callbacks run without the lock and never recurse, retain/release and allocations balance.

`AlpsHID/AlpsProtocol.h` holds everything the driver does with untrusted device data: the T4/U1 report layouts, contact and trackstick decoding, register request packets, T4 reply validation, feature-reply coverage and sensor geometry. It has no IOKit dependency, so the kext and these host tests compile the same code.

## Rust core

`AlpsCoreRust/` is a port of `AlpsCore.c` with the same C ABI; the kext links it instead of `AlpsCore.c` (see `AlpsCoreRust/README.md`). `make -C Tests test-rust` runs `AlpsCoreTests.c`, a differential test of the protocol helpers (`RustProtocolDiff.c`) and a replay of `fuzz_core.c` against the Rust object. `make -C Tests test` still tests the C core, which stays as the reference.

## Unit tests

```bash
make -C Tests test
```

Runs under AddressSanitizer and UBSan. `AlpsProtocolTests.c` covers the protocol layer, `AlpsCoreTests.c` the driver core: T4/U1 setup, the feature report exchange (coverage, short replies, wrong IDs, failing buffers), lid state and notification/snapshot ordering, VoodooInput client ownership (retain/release balance), retry and wake back-off, power transitions and stop, touch and thumb decoding, typing suppression, lid and touchpad switches, trackstick, re-entrant delivery, a client closing during delivery, and a 400,000-step randomized run. Where logic moved out of the kext, the original implementation (AlpsHID 36d1fce) is kept in the test as a reference and compared exhaustively or with a fixed pseudo-random sequence: checksum, T4 contact decoding and Y inversion, request packets, T4 reply checks, geometry and button decoding.

## Fuzzing

```bash
make -C Tests run-fuzz FUZZ_SECONDS=300
```

| Target | Covers |
|---|---|
| `fuzz_input_report` | The input report path of `handleInterruptReport`: report classification, the copy length rule, every contact slot and the trackstick deltas, with geometry from every T4 `CONFIG_3` value |
| `fuzz_core` | The whole core driven by arbitrary report, power, timer, client, keyboard and register-failure sequences, with client callbacks that re-enter the core; checks for leaks, lock misuse and recursion |
| `fuzz_feature_reply` | `writeBytes()` coverage tracking, the reply length check, T4 reply validation and request packets |

Inputs are copied into exact-size heap buffers, so a read past the data the driver validated is reported by ASan. Seeds are in `corpus/<target>`; new findings go to `build/corpus/<target>`. A crash writes `crash-*` in `Tests/`; reproduce it with `./build/<target> crash-...`.

libFuzzer needs clang with its runtime: on Linux `clang` and `libclang-rt-dev` (or the versioned package), on macOS Homebrew `llvm` (Apple's clang has no libFuzzer). The unit tests build with any C11 compiler.

The GitHub Actions workflow `.github/workflows/tests.yml` runs both on every push.

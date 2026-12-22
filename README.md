# AlpsHID

A satellite kext that uses VoodooI2C's multitouch engine to bring native multitouch to Alps HID touchpads on macOS. The trackpoint (StickPointer) and its buttons are supported too.

- [Installation](#installation)
- [Ignoring touches while typing](#ignoring-touches-while-typing)
- [Supported hardware](#supported-hardware)
- [Building](#building)
- [Credits](#credits)

## Installation

- You need **VoodooI2C** and **VoodooI2CHID**. Use the supplied VoodooI2CHID, as it contains a fix not yet in the main version.
- Injecting through Clover or OpenCore should work.

## Ignoring touches while typing

This is **off by default**. To turn it on, edit `AlpsHID.kext/Contents/Info.plist` and reboot.

| Key | Default | Meaning |
|---|---|---|
| `SuppressTouchWhileTyping` | `false` | Set to `true` to turn the feature on |
| `QuietTimeAfterTyping` | `500` | How long touches are ignored after a key press, in milliseconds |

Key presses are reported by VoodooPS2Keyboard.

## Supported hardware

### Tested laptops

| Vendor | Models |
|---|---|
| Dell | Latitude 5280, 5288, 5480, 5488, 5580, 7280, 7380, 7480, 7490<br>Precision 3520 |
| HP | ZBook G3 studio<br>Elite X2 1012 G1, Elite X2 1012 G2<br>EliteBook 1040 G3 |

### Product IDs

Devices with vendor ID `0x44e` and one of these product IDs should work. The models listed have a matching ID according to [linux-hardware.org](http://linux-hardware.org/), so they **may** work; being listed does not mean they were tested.

| Product ID | Status | Possibly supported models |
|---|---|---|
| `0x120B` | Confirmed | **Dell:** Precision 3520, Precision 7520, Precision 7720, Latitude 5280, Latitude 5289, Latitude 5480, Latitude 5580, Latitude 7280, Latitude 7380, Latitude 7480 |
| `0x120C` | Confirmed | **HP:** EliteBook Folio G1, EliteBook Folio 1040 G3, EliteBook 1030 G1, ZBook Studio G3, ZBook Studio G4 |
| `0x120D` | Should work | **HP:** Elite x2 1012 G1 |
| `0x1209` | Should work | Unknown |
| `0x1216` | Should work | **HP:** Elite x2 1012 G2 |
| `0x121F` | Experimental | **Dell:** Precision 3530, Latitude 5490, Latitude 5491, Latitude 5495, Latitude 5590, Latitude 5591, Latitude 7490 |
| `0x120A` | Experimental | **HP:** EliteBook 1040 G4, EliteBook x360 1020 G2, EliteBook x360 1030 G3<br>**Lenovo:** IdeaPad 330S, IdeaPad 530S, Yoga 530<br>**Dell:** Latitude 3480, Latitude 3490, Latitude 3580, Latitude 3590, Latitude 5290, Latitude 5300, Latitude 5300 2-in-1, Latitude 5310, Latitude 5310 2-in-1, Latitude 5420 Rugged, Latitude 5424 Rugged, Latitude 5490, Latitude 5491, Inspiron 5570, Inspiron 5575, Inspiron 5770, Latitude 7390, Latitude 7490, Latitude 7390 2-in-1 |
| `0x121E` | Experimental | **Lenovo:** V130, V145, V330, IdeaPad 130, IdeaPad 330 |
| `0x1215` | Experimental | **HP:** EliteBook x360 1030 G2 |
| `0x1217` | Experimental | **HP:** Pro x2 612 G2 |
| `0x1207` | Experimental | Unknown |
| `0x1220` | Experimental | **Dell:** Precision 7530, Precision 7540, Precision 7730, Precision 7740 |

## Building

You need Xcode and a Rust toolchain with the Intel target:

```sh
rustup target add x86_64-apple-darwin
```

**1. Get the source and the submodule**

```sh
git clone https://github.com/amane1234/AlpsHID-fix-bugs.git
cd AlpsHID-fix-bugs
git submodule init && git submodule update
```

**2. Add the MacKernel SDK** (inside the repository folder)

```sh
git clone https://github.com/acidanthera/MacKernelSDK.git
```

**3. Build**

```sh
xcodebuild \
  -project AlpsHID.xcodeproj \
  -target AlpsHID \
  -configuration Release \
  -sdk macosx \
  ARCHS=x86_64 \
  ONLY_ACTIVE_ARCH=NO \
  CODE_SIGNING_ALLOWED=NO \
  CODE_SIGNING_REQUIRED=NO \
  HEADER_SEARCH_PATHS='$(inherited) "$(PROJECT_DIR)/VoodooInput/VoodooInput/VoodooInputMultitouch"' \
  CONFIGURATION_BUILD_DIR="$PWD/build/Release" \
  clean build
```

The kext is written to `build/Release/AlpsHID.kext`.

### About the code

The driver logic is written in Rust ([`AlpsCoreRust/`](AlpsCoreRust/README.md)), a port of `AlpsHID/AlpsCore.c` with the same C ABI. The kext links the Rust object and a small C logging shim (`AlpsHID/AlpsCoreLog.c`). Host tests are described in [`Tests/README.md`](Tests/README.md).

## Credits

This code is derived and adapted from [VoodooI2CHID](https://github.com/alexandred/VoodooI2C)'s Multitouch Event Driver and Precision Touchpad Event Driver, and the [Linux kernel driver for the Alps HID touchpad](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-alps.c).

- [@kprinssu](https://github.com/kprinssu) for VoodooInput and its integration into AlpsHID.  Thanks!
- the [acidanthera team](https://github.com/acidanthera) for the MacKernel SDK.
- [@juico](https://github.com/juico) for fixing I2C and U1 support.
- [@lorys89](https://github.com/Lorys89) [@svilen88](https://github.com/Svilen88) [@QuanTrieuPCYT](https://github.com/QuanTrieuPCYT) for testing on the U1 touchpads
- [@mbarbierato](https://github.com/mbarbierato) for fixing speed/sensitivity issues on the U1 touchpads.

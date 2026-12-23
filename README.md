# nbt-term

Low-latency, bidirectional terminal from Termux on a Samsung Galaxy S26 Ultra
to a native QNX shell on a BMW NBT Evo head unit.

## Architecture

```text
Termux
  nbt_term_client.py
        |
        | 127.0.0.1:19119
        v
Android UsbBridgeService
        |
        | USB Android Open Accessory (AOA)
        v
QNX nbt_term_daemon
        |
        | PTY
        v
      /bin/sh
```

This project does not use Wi-Fi, ENET, guest/module runner processes, or
`fork`/`exec*` payloads. The QNX side is a native QNX program linked against
the external NBTFoundry SDK.

## Wire protocol

Both endpoints use a 5-byte header:

```text
[uint8_t type][uint32_t length, big-endian][payload]
```

| Type | Name | Payload |
|---|---|---|
| `0x01` | TLV_DATA | Raw terminal bytes |
| `0x02` | TLV_RESIZE | Two big-endian uint16 values: columns, rows |
| `0x03` | TLV_PING | Arbitrary payload, normally empty |
| `0x04` | TLV_PONG | Echo of the ping payload |

Each implementation parses frames from an incremental stream buffer. A frame
is rejected if its declared body exceeds the configured maximum.

## Repository layout

- `daemon/`: native QNX C++11 program and Makefile
- `client/`: Termux client and loopback mock server
- `android-bridge/`: Android Kotlin USB accessory foreground service

The NBTFoundry SDK is not part of this repository. Set `SDK_DIR` to its
external directory.

## NBT Manager package declaration

Include an accessory bridge in the NBT Manager package arguments:

```text
--bridge 1.19 --bridge-optional accessory
```

For a release package that requires the accessory bridge:

```text
--bridge 1.19 --bridge-uses accessory
```

Use the form appropriate to the package policy.

## Build the QNX daemon

Install the NBTFoundry SDK outside the repository and build for the NBT ARM
target:

```sh
make -C daemon qnx SDK_DIR=/absolute/path/to/nbtfoundry-sdk QNX_CPU=armle-v7
```

The daemon binary is written to `daemon/build/nbt_term_daemon`.

To syntax-check without a link step:

```sh
make -C daemon check-syntax \
  SDK_DIR=/absolute/path/to/nbtfoundry-sdk QNX_CPU=armle-v7
```

The Makefile also supports `QNX_CPU=x86`.

## Build the Android APK

Open `android-bridge/` in Android Studio or run:

```sh
cd android-bridge
./gradlew assembleDebug
```

The APK is generated under `android-bridge/app/build/outputs/apk/debug/`.
Do not commit APK/AAB or keystore artifacts.

## Termux loopback test

Run the mock server in one Termux shell:

```sh
python3 client/mock_server.py
```

Run the terminal client in another Termux shell:

```sh
python3 client/nbt_term_client.py
```

The mock server binds only to `127.0.0.1:19119`, accepts one connection, and
provides a local `/bin/sh` PTY for end-to-end protocol testing.

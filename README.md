# nbt-term

A low-latency, bidirectional terminal from Termux to a native BMW NBT Evo
QNX shell over USB Android Open Accessory (AOA). The Android bridge exposes
the accessory stream only to a local TCP client; no Wi-Fi/ENET or guest runner
is involved.

## Architecture

```text
Termux client <-> 127.0.0.1:19119 <-> Android UsbBridgeService
              <-> USB AOA <-> QNX nbt_term_daemon <-> /bin/sh PTY
```

The byte stream uses TLV frames: a one-byte type, a four-byte big-endian
payload length, then the payload. `0x01` carries terminal data, `0x02` carries
4-byte big-endian columns/rows, `0x03` is a ping, and `0x04` is its pong.

## NBT Manager package declaration

Declare the accessory bridge capability in the application's
`release/package.args`:

```text
--bridge 1.19 --bridge-optional accessory
```

Use `--bridge-uses accessory` instead when accessory support is mandatory.

## Build and run

Set `SDK_DIR` to the external NBTFoundry SDK checkout; the SDK is not vendored
here. Build the QNX daemon with the QNX SDP toolchain:

```sh
make -C daemon qnx SDK_DIR="$HOME/sdk" QNX_CPU=armle-v7
```

`QNX_CPU=armle-v7` selects ARM state (`-Wc,-marm`) for QNX 6.5.0 SP1. The
Makefile also supports `QNX_CPU=x86`. The daemon expects the NBT Manager to
provide `NBT_ACCESSORY_FD`.

Build the Android debug APK from `android-bridge/`:

```sh
cd android-bridge
./gradlew assembleDebug
```

Install the APK on the Android device, connect the phone to the head unit, and
accept the USB accessory prompt. In Termux, run the client:

```sh
python3 client/nbt_term_client.py
```

For a local loopback test without the car or APK, use two Termux shells. Start
the mock server in the first:

```sh
python3 client/mock_server.py
```

Then start `python3 client/nbt_term_client.py` in the second. The mock server
provides a local `/bin/sh` PTY using the same TLV protocol.

The client and mock server require only Python 3's standard library. The
Android service binds its TCP listener exclusively to `127.0.0.1:19119`.

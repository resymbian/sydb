# sydb/1 protocol

The on-phone server (`sydbd.exe`) and the host tool (`host/sydb.py`) talk over a byte stream: one
UTF-8 JSON object per line, `\n` terminated. Requests are flat objects with `id` (an integer) and
`op` (a string); replies carry the same `id` and `ok`.

```
host -> phone   {"id":1,"op":"ls","path":"E:\\"}
phone -> host   {"id":1,"ok":true,"path":"E:\\","items":[{"name":"Games","type":"dir","size":0,...}]}
```

* Requests are at most 8192 bytes including the newline.
* A human on the phone must authorise the connection before the server answers the first `hello`:
  the phone shows a global Yes/No dialog naming the remote address (TCP, once per accepted client)
  or `the serial cable` (serial, once at daemon start). No dialog, no connection: a refused or
  unavailable prompt closes the link.
* Authentication is mandatory (see below): after connecting, the host calls `hello`, then `auth`.
  Every other op before `auth` is answered with `code` = `-46` (`KErrPermissionDenied`).
* Replies are ASCII: characters outside printable ASCII are `\uXXXX` escaped, so a reply line can be
  read as UTF-8 and JSON-decoded by any client.
* Errors: `{"id":N,"ok":false,"error":"text","code":-X}` where `code` is the Symbian error (negative)
  or `KErrArgument`/`KErrNotSupported` style value. The link stays usable after an error.
* Paths are Symbian paths (`C:\data\file.txt`); `/` is accepted as a separator.
* Authentication is required and the channel is plaintext, so use a trusted LAN or a local socket;
  do not expose port 5555 to the internet.

## Binary payloads

`pull`, `push` and `screenshot` carry raw bytes after (or around) their JSON line. The order is:

| op | host sends | phone replies |
|---|---|---|
| `pull` | request line | header line (`size`, `crc32`) then exactly `size` bytes |
| `push` | request line (`size`, `crc32`), then the phone's `go` line, then `size` bytes | final line (after the bytes) |
| `screenshot` | request line | header line (`size`, `w`, `h`) then the BMP bytes |

A reply line is at most 8192 bytes; `ls` of a very large directory is not chunked yet.

`crc32` is a string with a hex value (`"0x1a2b3c4d"`, standard zlib/IEEE CRC-32) so the sign of a
32-bit integer never matters.

## Authentication

The phone keeps a shared token in `C:\\data\\sydbd.token` (64 hex chars, generated on first boot) or
in the `token=` key of `C:\\data\\sydbd.ini`. The token itself never crosses the wire:

```
host -> phone   {"id":1,"op":"hello"}
phone -> host   {"id":1,"ok":true,"ver":"0.2.0","transport":"tcp","auth":"required",
                 "nonce":"9f2c..."}          (16 random bytes, hex)
host -> phone   {"id":2,"op":"auth","proof":"<HMAC-SHA256(token, nonce) hex>"}
phone -> host   {"id":2,"ok":true}
```

* `hello` starts a new session: it discards any previous authentication and issues a fresh nonce.
* The key is the **raw bytes** of the token (hex-decoded), not its 64-character text.
* A wrong proof answers `{"ok":false,"error":"bad token","code":-46}`, and the phone closes the
  link after 5 failures on the same connection.
* On the serial transport the phone also sends an unsolicited
  `{"event":"hello","ver":...,"transport":"serial","auth":"required"}` line at start-up; clients
  can ignore it and use the `hello` op, which is the supported way.
* Generate the token on the host with `openssl rand -hex 16` if you prefer to set it yourself; write
  it to `C:\\data\\sydbd.token` (or `token=` in the ini) before starting the server.

## Verbs

### `hello`

Starts a session and returns a nonce; see Authentication.

### `auth`

Proves knowledge of the token; see Authentication.

### `ping`

```json
{"id":1,"op":"ping"}
{"id":1,"ok":true,"pong":true,"ver":"0.2.0","uptime_ms":123456}
```

### `info`

```json
{"id":2,"op":"info"}
{"id":2,"ok":true,"ver":"0.2.0","transport":"serial","uptime_ms":123456,
 "manufacturer":2,"model":...,"sw_version":...,
 "screen":{"w":240,"h":320,"mode":14}}
```

`manufacturer`, `model` and `sw_version` come from `HAL`; `screen` is present when the window server
is up.

### `ls`

```json
{"id":3,"op":"ls","path":"C:\\data"}
{"id":3,"ok":true,"path":"C:\\data","items":[
  {"name":"sydbd.ini","type":"file","size":42,"mtime":"2026-12-02T14:00:00","attrs":0}]}
```

`type` is `"file"` or `"dir"`; `mtime` is local time; `attrs` is the Symbian attribute bitmask.

### `pull`

```json
{"id":4,"op":"pull","path":"C:\\data\\sydbd.ini"}
{"id":4,"ok":true,"format":"raw","size":42,"total":42,"crc32":"0x1234abcd"}
<42 raw bytes>
```

Optional `offset` and `len` read a range; `size` is the number of bytes that follow, `total` the
whole file size. The read is a snapshot of the file at the time of the request.

### `push`

```json
{"id":5,"op":"push","path":"C:\\data\\x.txt","size":11,"crc32":"0x...","mkdir":true}
{"id":5,"ok":true,"go":true}
<11 raw bytes>
{"id":5,"ok":true,"size":11,"crc32":"0x..."}
```

The phone writes to `path.sydb-tmp`, then replaces `path` once the bytes and the CRC check out.
`mkdir` (optional, boolean) creates missing parent directories. A CRC mismatch deletes the temp file
and answers `ok:false` with `code` = `KErrCorrupt`.

### `screenshot`

```json
{"id":6,"op":"screenshot"}
{"id":6,"ok":true,"format":"bmp","w":240,"h":320,"size":307254}
<BMP bytes (54-byte header, 32-bit BI_RGB, bottom-up)>
```

Uses `CWsScreenDevice::CopyScreenToBitmap`, so it captures whatever the window server is showing.
It needs a running window server (a phone booted to the idle screen).

### `key`

```json
{"id":7,"op":"key","keys":"up,ok,1","delay_ms":30}
{"id":7,"ok":true,"sent":3}
```

Accepted names: `up down left right ok|select enter back|backspace menu lsk rsk call|yes end|no power
volup voldown`, plus a single character (`0`-`9`, `*`, `#`, letters). Each key is injected with
`RWsSession::SimulateKeyEvent` (down/up pair), then `delay_ms` elapses.

## Transports

* **tcp**: `sydbd` listens on `0.0.0.0:5555` (configurable). One client at a time; a new connection
  is accepted when the previous one closes.
* **serial**: `RBusDevComm` unit 1 at 115200 8N1. This is how qembian's virtual E51 exposes its
  second UART (`<instance>/agent.sock`). The host reaches that socket with `unix:PATH`, or a
  pseudo-terminal / tty device with `pty:PATH` (`tty:PATH` is an alias).

On qembian the virtual UART's FIFO is 16 bytes by default and its socket chardev does not pull more
bytes in until the guest drains it; a JSON line longer than the FIFO then stalls. Boot the test
instance with `-global syborg-serial.fifo-size=64` (qembian's `tools/sydb/daemon.py` does this when
`SYDB_SERIAL_FIFO64=1` is set) and everything works, including the 300 KiB screenshot.

Configuration file on the phone: `C:\data\sydbd.ini`.

```ini
transport=tcp
port=5555
token=<64 hex chars>        # optional; if set it wins over C:\data\sydbd.token
# transport=serial
# serial=1
# selftest=5599             # loopback TCP self test at start-up, then exit (testing only)
```

Command line overrides: `--tcp[=PORT]`, `--serial[=UNIT]`, `--port=PORT`, `--selftest[=PORT]`.

## Loopback self test

With `selftest=PORT` (or `--selftest=PORT`) the server binds `127.0.0.1:PORT`, connects to itself,
and drives `hello`, `auth`, `ping`, `ls` and the unauthenticated gate through the accepted socket.
Each step logs `SELFTEST <name> PASS|FAIL` and the process exits 0 (`SELFTEST PASSED`) or a non-zero
Symbian error. It needs no network card, only the stack's loopback interface, so it is how the TCP
transport is verified in qembian.

## Capabilities

The reference build is `All-TCB` (development). A signed for-phone build needs at least:

| Capability | Why |
|---|---|
| `NetworkServices` | TCP listener |
| `AllFiles` | `ls`, `pull`, `push` outside the app's private directory |
| `ReadDeviceData` | `HAL` identity, screen capture |
| `WriteDeviceData` | `SimulateKeyEvent` |
| `WriteUserData` | writing into the user's directories |

Install/update into `C:\sys\bin` additionally needs TCB; a SIS can carry the EXE to the private
directory instead.

## Versioning

`ver` is the server version; the wire format is `sydb/1` until a breaking change. Additive fields are
allowed without a version bump.

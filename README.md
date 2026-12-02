# sydb

**adb for Symbian phones.** A native on-phone server (`sydbd.exe`) plus a host CLI that gives you
files, screen capture and key injection over Wi-Fi (or any byte link).

The name is inherited from qembian's virtual-phone bridge, but this repository is standalone: no
emulator required, and it targets real S60 3rd Edition hardware (Nokia E51 first).

## Status

Milestone **M0**:

* native server for Symbian 9.2 (S60 3rd FP1), built with the S60 SDK and GCC symbianelf
* transports: TCP listener (physical phone) and `RBusDevComm` serial unit 1 (qembian's virtual E51)
* verbs: `ping`, `info`, `ls`, `pull`, `push` (CRC-checked, atomic-ish via temp file),
  `screenshot` (BMP), `key` (key injection)
* mandatory authentication: a per-phone token, HMAC-SHA256 challenge/response with a fresh nonce
  per session (no token on the wire)
* host CLI with `tcp:`, `unix:` and `pty:`/`tty:` transports
* all of the above exercised on qembian's virtual E51 (`ping`, `info`, `ls`, `push` + `pull` with
  CRC match, `screenshot` of 240x320x32 BMP, `key`), plus a loopback TCP self test that runs the
  real socket path (`listen`/`connect`/`accept`/send/recv) on the phone

Still to come: installable SIS + autostart, authentication, `text`/character input, `rm`/`mkdir`,
process/app listing, sync mode.

## Quick start

```sh
# 1. build the phone-side EXE
S60SDK=/path/to/S60_3rd_FP1/Epoc32 \
GCC14=/opt/symbianelf/bin/arm-none-symbianelf \
ELF2E32=/opt/elf2e32/bin/elf2e32_next \
server/build.sh

# 2. put sydbd.exe on the phone as C:\sys\bin\devagent.exe (see the qembian test below) or install
#    a SIS that runs it, and make sure C:\data\sydbd.ini says transport=tcp.

# 3. read the phone's token (C:\data\sydbd.token) into a file; the CLI finds it here by default
mkdir -p ~/.config/sydb && cat > ~/.config/sydb/token <<'EOF'
<the 64 hex chars from C:\data\sydbd.token>
EOF

# 4. from the host
python3 host/sydb.py -t tcp:192.168.1.50 ping
python3 host/sydb.py -t tcp:192.168.1.50 ls 'E:\'
python3 host/sydb.py -t tcp:192.168.1.50 push Snake.jar 'E:\Snake.jar'
python3 host/sydb.py -t tcp:192.168.1.50 screenshot e51.bmp
python3 host/sydb.py -t tcp:192.168.1.50 key down down ok
```

## Authentication

Every session starts with `hello`, which returns a fresh 16-byte nonce, and then `auth`, whose proof
is `HMAC-SHA256(token, nonce)`. No password or token crosses the wire, and a captured proof is useless
on the next session. The token lives on the phone in `C:\data\sydbd.token` (64 hex chars, generated on
first boot) or as `token=` in `C:\data\sydbd.ini`; you set it either way before first use if you want
to choose it. The host reads it from `--token`, `$SYDB_TOKEN` or `~/.config/sydb/token`.

A wrong proof closes the connection after five attempts (only on that connection; the limit is not
rate-limited across reconnects). The protocol is still plaintext, so keep it on a trusted LAN.

## Protocol

See [docs/protocol.md](docs/protocol.md). One JSON object per line; binary payloads for `pull`,
`push` and `screenshot`; CRC-32 checked.

## Testing on qembian's virtual E51

qembian's E51 has no emulated network card, so M0 is tested over its second UART: the host connects
to `<instance>/agent.sock`, the same socket that normally carries `devagent`. The test instance
therefore runs `sydbd` in place of the devagent:

1. In qembian, create a throw-away instance and boot it once so its drives exist.
2. Stop it. Copy `build/sydbd.exe` into the drive image as `C:\sys\bin\devagent.exe` and write
   `C:\data\sydbd.ini` with `transport=serial`.
3. Start it with the devagent bridge disabled so sydbd owns the UART, and with the virtual UART's
   FIFO raised to its 64-byte maximum (16 stalls any JSON line longer than 16 bytes):

```sh
SYDB_NO_AGENT=1 SYDB_SERIAL_FIFO64=1 python3 tools/sydb/sydb.py --instance NAME start --no-wait
```

4. From the host:

```sh
python3 host/sydb.py -t unix:$QEMBIAN/build/instances/NAME/agent.sock ping
python3 host/sydb.py -t unix:$QEMBIAN/build/instances/NAME/agent.sock ls 'C:\data'
python3 host/sydb.py -t unix:$QEMBIAN/build/instances/NAME/agent.sock push x.txt 'C:\data\x.txt'
python3 host/sydb.py -t unix:$QEMBIAN/build/instances/NAME/agent.sock screenshot e51.bmp
```

Those two `SYDB_*` switches live in qembian's `tools/sydb/daemon.py` and are test aids only: they
add `-global syborg-serial.fifo-size=64` to QEMU and skip the devagent on the serial unit.

The virtual E51 has no network card (its firmware only ships `wlanldd`), so the TCP listener is
verified with the built-in loopback self test instead: put `selftest=5599` in `C:\data\sydbd.ini`,
start the instance, and look for `SELFTEST ... PASS` lines in `serial.log`. The server exits after it.

## Why not USB

The E51's USB port only offers Nokia's PC Suite/Media transfer/Mass storage functions, and Symbian 9.2
has no CDC-ACM class driver. Raw USB I/O would need a kernel-side USB function driver plus a host
driver and kernel signing, so sydb uses TCP over Wi-Fi; USB mass-storage mode is fine for copying the
EXE and the token, not for the protocol.

## Capabilities and security

The reference build is All-TCB, which is only acceptable for a hacked/dev phone. `docs/protocol.md`
lists the capabilities a signed build needs. Authentication is mandatory (see above), but the channel
is plaintext: someone on the path can see file contents, and the token file itself is readable by
anything with `AllFiles`. Keep it on a trusted network, and do not expose port 5555 to the internet.

## License

MIT.

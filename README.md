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
* host CLI with `tcp:`, `unix:` and `pty:`/`tty:` transports
* all of the above exercised on qembian's virtual E51 (`ping`, `info`, `ls`, `push` + `pull` with
  CRC match, `screenshot` of 240x320x32 BMP, `key`); TCP is untested until it runs on the real phone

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

# 3. from the host
python3 host/sydb.py -t tcp:192.168.1.50 ping
python3 host/sydb.py -t tcp:192.168.1.50 ls 'E:\'
python3 host/sydb.py -t tcp:192.168.1.50 push Snake.jar 'E:\Snake.jar'
python3 host/sydb.py -t tcp:192.168.1.50 screenshot e51.bmp
python3 host/sydb.py -t tcp:192.168.1.50 key down down ok
```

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

## Capabilities and security

The reference build is All-TCB, which is only acceptable for a hacked/dev phone. `docs/protocol.md`
lists the capabilities a signed build needs. There is **no authentication**: anyone who can reach the
TCP port can read and write files and press keys. Keep it on a trusted network, and do not expose
port 5555 to the internet.

## License

MIT.

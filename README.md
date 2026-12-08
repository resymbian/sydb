# sydb

**adb for Symbian phones.** A native on-phone server (`sydbd.exe`) plus a host CLI that gives you
files, screen capture and key injection over Bluetooth RFCOMM or Wi-Fi (or any byte link).

The name is inherited from qembian's virtual-phone bridge, but this repository is standalone: no
emulator required, and it targets real S60 3rd Edition hardware (Nokia E51 first).

## Status

Version **0.2.9** is the current release:

* native server for Symbian 9.2 (S60 3rd FP1), built with the S60 SDK and GCC symbianelf
* transports: **Bluetooth RFCOMM** (`bt:MAC[:CH]`, default on phone, auto-scans free RFCOMM
  channels `22`, `20..30`, `13..19` on `KErrInUse`), **TCP over Wi-Fi** (`tcp:HOST[:PORT]`,
  with `RConnection` auto-reopen), and `RBusDevComm` serial unit 1 (qembian's virtual E51)
* verbs: `ping`, `info`, `ls`, `pull`, `push` (CRC-checked, atomic-ish via temp file),
  `screenshot` (BMP), `key` (key injection)
* mandatory authentication: an easy-to-type **6-digit pairing code** generated on first start in
  `C:\data\sydbd.token` (or a custom token in `C:\data\sydbd.ini`), using HMAC-SHA256
  challenge/response with a fresh nonce per session (no token on the wire)
* mandatory **on-phone confirmation**: the phone shows a Yes/No dialog naming the remote peer,
  and the connection is refused unless the person holding it presses Yes. Once approved, the peer
  is remembered for the full `sydbd` session so subsequent commands run without re-prompting;
  serial authorises the cable once when the daemon starts. If the dialog cannot be shown, there is
  no connection at all
* host CLI with `bt:`, `tcp:`, `unix:` and `pty:`/`tty:` transports, English `--help`/`--version`
  and a bundled skill for AI agents (`sydb skill`)
* signed SISX with the server, a default `C:\data\sydbd.ini` (`transport=bt`, `bt_channel=22`),
  a startup-list registration, and an **App Menu launcher** to start/stop the daemon cleanly and
  display the 6-digit pairing code and connection info on screen
* `deb`, `rpm` and Arch packages for the host CLI
* exercised on real Nokia E51 hardware over Bluetooth RFCOMM and Wi-Fi, plus qembian's virtual E51
  (`ping`, `info`, `ls`, `push` + `pull` with CRC match, `screenshot` of 240x320x32 BMP, `key`),
  and a loopback TCP self test (`listen`/`connect`/`accept`/send/recv) on the phone

Still to come: rate limiting of authentication across reconnects, `text`/character input,
`rm`/`mkdir`, process/app listing, sync mode.

## Install

Download the assets of the [latest release](https://github.com/resymbian/sydb/releases).
The SISX is the phone side; the other three are the host CLI for your Linux distribution.

### Phone (SISX)

The package installs `C:\sys\bin\sydbd.exe`, a default `C:\data\sydbd.ini` (`transport=bt`,
`bt_channel=22`, `port=5555`), an App Menu launcher, and `C:\private\101f875a\import\E0001DC0.rsc`,
the S60 startup-list record that starts the server at boot.

1. Copy `sydb-0.2.9.sisx` to the phone and open it from the File Manager.
2. Pair the phone with your Linux host over Bluetooth (for `bt:` transport), or connect to Wi-Fi
   (if using `transport=tcp` in `C:\data\sydbd.ini`).
3. Launch **sydbd** from the App Menu (or reboot). On the first start the server generates a
   6-digit pairing code in `C:\data\sydbd.token` and shows it on screen.
4. Give that code to the host (either via `--token 123456` or saved in `~/.config/sydb/token`).

```sh
mkdir -p ~/.config/sydb
printf '%s\n' '<6-digit code from phone or C:\data\sydbd.token>' > ~/.config/sydb/token
chmod 600 ~/.config/sydb/token
```

The package is self-signed, and the EXE is All-TCB, so installation needs the usual
installserver/Open4All patches of a jailbroken E51 (the same requirement as the other resymbian
apps). The phone does not need Nokia PC Suite.

### Host (Linux)

**Debian / Ubuntu / Mint**

```sh
sudo apt install ./sydb_0.2.9_all.deb
```

**Fedora / RHEL / openSUSE (RPM)**

```sh
sudo dnf install ./sydb-0.2.9-1.noarch.rpm
```

**Arch Linux / Manjaro**

```sh
sudo pacman -U sydb-0.2.9-1-any.pkg.tar.zst
```

All three install the same `/usr/bin/sydb`, the skill at
`/usr/share/sydb/skill/SKILL.md` and the MIT licence. Only Python 3 is required, and no third-party
Python module is used.

## Quick start

```sh
sydb --version
sydb --help

# Bluetooth RFCOMM (default channel 22, or specify :CH if auto-scan picked another)
sydb -t bt:AA:BB:CC:DD:EE:FF ping
sydb -t bt:AA:BB:CC:DD:EE:FF:12 --token 123456 info

# Wi-Fi TCP
sydb -t tcp:192.168.1.50 ping
sydb -t tcp:192.168.1.50 info
sydb -t tcp:192.168.1.50 ls 'E:\'
sydb -t tcp:192.168.1.50 push Snake.jar 'E:\Snake.jar'
sydb -t tcp:192.168.1.50 pull 'C:\data\sydbd.token' sydbd.token
sydb -t tcp:192.168.1.50 screenshot e51.bmp
sydb -t tcp:192.168.1.50 key down down ok
```

Global options (`-t`, `--token`, `--token-file`, `--json`, `--timeout`) go before the verb.
Use `sydb help` for the full English help, or run the checkout directly with
`python3 host/sydb.py`.

## AI-agent skill

### Setup with an AI assistant

Copy and paste this prompt to your AI assistant to have it read the setup skill and walk you through installing and configuring `sydb` on your Nokia E51:

```text
Read https://raw.githubusercontent.com/resymbian/sydb/main/skills/sydb-setup/SKILL.md (or skills/sydb-setup/SKILL.md if you have the repo) and guide me step by step to install, configure, and test sydb on my Nokia S60 3rd phone.
```

### Usage skill

The CLI ships a skill that tells an agent the transport, token, path, output and safety rules for
this tool, so it does not have to guess the protocol:

```sh
sydb skill          # the markdown skill, no phone contact
sydb skill path     # /usr/share/sydb/skill/SKILL.md, or the checkout path
```

Install it into an agent's skills directory when the agent supports the common layout:

```sh
install -Dm644 "$(sydb skill path)" ~/.agents/skills/sydb/SKILL.md
```

Every release includes the same file as `SKILL.md`, and the source lives at
[`skills/sydb/SKILL.md`](skills/sydb/SKILL.md).

## Build and release

Every release is built by GitHub Actions (`.github/workflows/build.yml`), never from a developer
machine:

* `sisx`: builds the S60 SDK image (`packaging/docker/Dockerfile`), compiles `sydbd.exe` with the
  image's GCCE toolchain, compiles the autostart resource, signs the SISX and asserts its UID and
  signature.
* `host`: builds the `.deb` on Ubuntu, the `.rpm` in a Fedora container and the Arch package in an
  Arch container (`packaging/build-all.sh`).
* `release`: downloads both artifacts, adds `SKILL.md` and `SHA256SUMS`, and creates or updates the
  `v<version>` release. A tag pushed by hand must match `VERSION` and the version line in
  `server/sydbd.pkg`.

The same steps run locally when the tools are available:

```sh
sh packaging/build-all.sh    # deb + rpm + Arch package
server/build.sh              # needs S60SDK/GCC14/ELF2E32
server/package.sh            # needs makesis/signsis/rcomp and a preprocessor
```

`packaging/build-rpm.sh` and `packaging/build-arch.sh` fall back to a throw-away container when the
native tool is missing. `server/package.sh` signs with a fresh development certificate unless
`server/dev.key`/`server/dev.cer` exist.

## Authentication and connection confirmation

There are two gates, and both are mandatory. First, the phone asks the person holding it whether to
allow the connection: a system Yes/No dialog naming the remote address (or `the serial cable`).
Once a peer is approved, it is remembered for the full `sydbd` session so subsequent commands run
without re-prompting; the serial transport shows it once when the daemon starts. Pressing No,
dismissing the dialog, or being unable to show it (for example, if the notifier is not available)
closes the link or exits the daemon. There is no configuration switch to skip it.

Because the dialog waits for a human, the first request can take as long as the user needs; the CLI's
`--timeout` (60 seconds by default) covers the wait as well as the request. If a command times out on
a new connection, check that the phone is showing the confirmation prompt.

After that, every session starts with `hello`, which returns a fresh 16-byte nonce, and then `auth`, whose proof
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
driver and kernel signing, so sydb uses Bluetooth RFCOMM or TCP over Wi-Fi; USB mass-storage mode
is fine for copying the SISX and the token, not for the protocol.

## Capabilities and security

The reference build is All-TCB, which is only acceptable for a hacked/dev phone. `docs/protocol.md`
lists the capabilities a signed build needs. Authentication and the on-phone confirmation are mandatory (see above), but the channel
is plaintext: someone on the path can see file contents, and the token file itself is readable by
anything with `AllFiles`. Keep it on a trusted network, and do not expose port 5555 to the internet.

## License

MIT.

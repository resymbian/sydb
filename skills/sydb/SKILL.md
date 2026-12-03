---
name: sydb
description: Control a Nokia/Symbian phone from a shell with the sydb CLI (files, screen capture, key injection) over Wi-Fi or qembian's serial socket.
---

# sydb agent skill

`sydb` is an adb-like bridge: `sydbd.exe` runs on the phone and the `sydb` CLI
on the host talks to it. Use the CLI; do not open the JSON protocol yourself
unless the CLI lacks a verb you need.

## Before you run anything

1. Confirm the CLI is installed and which version it is:

   ```sh
   sydb --version
   sydb help
   ```

2. The phone address comes from `-t/--transport`. It is **not** discoverable;
   ask the user or use the address they already gave you. Never scan the
   network or guess IPs.

3. Authentication is mandatory. The token is read in this order:
   `--token`, `$SYDB_TOKEN`, `~/.config/sydb/token`. If the command fails with
   `no token` or `authentication rejected`, stop and ask the user for the
   phone's token (`C:\data\sydbd.token`). Do not try empty tokens or brute
   force: five bad proofs close the connection and repeat attempts are useless.

4. A human on the phone must approve **every** connection. When the socket
   opens, the phone shows a Yes/No dialog naming the remote address (or "the
   serial cable"); the CLI waits until someone presses Yes. Tell the user to
   look at the phone and confirm. If a command times out on a new connection,
   the prompt is probably still on screen; do not retry in a loop.

5. Global options (`-t`, `--token`, `--token-file`, `--json`, `--timeout`)
   must come **before** the verb.

## Commands

```sh
sydb -t tcp:192.168.1.50 ping
sydb -t tcp:192.168.1.50 info
sydb -t tcp:192.168.1.50 ls 'C:\data'
sydb -t tcp:192.168.1.50 pull 'C:\data\sydbd.token' ./sydbd.token
sydb -t tcp:192.168.1.50 push ./local.bin 'E:\local.bin'
sydb -t tcp:192.168.1.50 push ./local.bin 'E:\dir\local.bin' --mkdir
sydb -t tcp:192.168.1.50 screenshot ./screen.bmp
sydb -t tcp:192.168.1.50 key down down ok
```

For a pre-connected test phone or qembian, the transport can be a socket:

```sh
sydb -t unix:/path/to/instance/agent.sock ping
```

Verbs and their contracts:

| Verb | Arguments | Effect |
| --- | --- | --- |
| `ping` | none | asks the phone for version and uptime; the cheapest health check |
| `info` | none | JSON: version, transport, HAL identity, screen size |
| `ls` | `PATH` (default `C:\`) | lists names, sizes and mtimes; a directory ends in `/` |
| `pull` | `REMOTE [LOCAL]` | downloads a file; CRC-32 is verified before writing |
| `push` | `LOCAL REMOTE [--mkdir]` | uploads a file; CRC-32 is verified by the phone |
| `screenshot` | `[OUT.bmp]` | saves a 32-bit BMP of the phone screen |
| `key` | one or more names | injects key presses in order |
| `skill` | none or `path` | prints this skill / its path; works without a phone |
| `help` | none | the full English help |

Valid key names: `up`, `down`, `left`, `right`, `ok`, `lsk`, `rsk`, `0`-`9`,
`*`, `#`, `call`, `end`.

## Path rules for Symbian

- Always quote paths in the shell: `'E:\Snake.jar'`.
- Use backslashes and a drive: `C:\data`, `E:\`, `Z:\resource`.
- `ls 'E:\'` lists the memory card root; bare `E:` is ambiguous.
- `push` overwrites the destination. Do not push into `C:\sys\bin`,
  `C:\private` or `Z:\` unless the user explicitly asked for it.
- Do not pull or modify `C:\private` or `C:\sys` data just to inspect the
  phone; ask first. `C:\data\sydbd.token` is the one intentional exception
  when the user wants the host set up.

## Using the output

- Add `--json` before the verb to print the phone's raw reply. It is intended
  for `ping`, `info` and `ls`; binary verbs (`pull`, `push`, `screenshot`)
  still write their files and print a human line.
- A failed phone reply prints `sydb: <error> (code <n>)` and exits 1. Quote the
  exact message to the user; do not invent a diagnosis.
- `-1`/`-46`-style negative codes are Symbian error codes. The common ones:
  `-46` permission denied / authentication required, `-1` not found,
  `-21`/`-22` bad argument or descriptor.
- A CRC mismatch means the transfer must be retried; do not use the file.

## Safety

- `key` really presses keys on the user's phone. Only send the sequence the
  user asked for, and never use it to accept prompts, install packages or
  change settings without explicit instruction.
- `screenshot` captures whatever is on screen, possibly private data. Write it
  where the user asked and do not publish it.
- The channel is plaintext JSON over TCP. Do not use it across the public
  internet; it is for a trusted LAN or a local socket.
- Do not run two writers against the same file at once.

## Troubleshooting

| Symptom | Likely cause / next step |
| --- | --- |
| `no token` | set `--token`/`$SYDB_TOKEN`/`~/.config/sydb/token`; ask the user |
| `authentication rejected` | wrong token; stop and ask, do not retry blindly |
| `connection refused` | server not running, wrong host/port, or the user pressed No on the phone |
| first command times out | the phone is waiting for the user to allow the connection |
| `phone closed the link` | phone rebooted or lost Wi-Fi; run `ping` again |
| `not found (code -1)` | quote the path again; check `ls` of its parent |
| `permission denied (code -46)` | phone-side capability or path is private; ask the user |
| BMP looks empty | phone screen may be off/locked; ask the user to unlock it |

## Installing the skill

The skill is bundled with the CLI. Print it with `sydb skill` and save it,
or copy it into an agent's skills directory:

```sh
sydb skill path
install -Dm644 "$(sydb skill path)" ~/.agents/skills/sydb/SKILL.md
```

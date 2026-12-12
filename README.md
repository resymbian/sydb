# sydb

**adb for Symbian phones.** A native on-phone server (`sydbd.exe`) and host CLI for file transfer, screen capture, and key injection over Bluetooth RFCOMM or Wi-Fi.

## Features

- **Transports:** Bluetooth RFCOMM (`bt:MAC[:CH]`, default on phone, auto-scans free channels) and TCP over Wi-Fi (`tcp:HOST[:PORT]`).
- **Commands:** `ping`, `info`, `ls`, `pull`, `push` (CRC-32 checked), `screenshot` (BMP), and `key`.
- **Auth & confirmation:** 6-digit pairing code generated in `C:\data\sydbd.token` (shown in the App Menu launcher), HMAC-SHA256 challenge/response, and on-phone Yes/No approval remembered per `sydbd` session.
- **Autostart & App Menu:** Starts at boot and includes an App Menu launcher to view the pairing code or stop the daemon.

## Install

### Phone (`SISX`)

1. Requires a hacked Symbian phone (`installserver` / Open4All).
2. Download `sydb-0.2.10.sisx` from [Releases](../../releases) and install it.
3. Pair the phone with your Linux host over Bluetooth (or connect to Wi-Fi if using `transport=tcp` in `C:\data\sydbd.ini`).
4. Open **sydbd** from the App Menu (or reboot) to see the 6-digit pairing code.

### Host (`Linux`)

Download the `.deb`, `.rpm`, or `.pkg.tar.zst` from [Releases](../../releases):

```sh
sudo apt install ./sydb_0.2.10_all.deb        # Debian / Ubuntu
sudo dnf install ./sydb-0.2.10-1.noarch.rpm   # Fedora / RHEL
sudo pacman -U sydb-0.2.10-1-any.pkg.tar.zst  # Arch Linux
```

Save your 6-digit code in `~/.config/sydb/token` (or pass `--token 123456`):

```sh
mkdir -p ~/.config/sydb && printf '%s\n' '123456' > ~/.config/sydb/token && chmod 600 ~/.config/sydb/token
```

## Quick start

```sh
sydb -t bt:AA:BB:CC:DD:EE:FF ping
sydb -t bt:AA:BB:CC:DD:EE:FF ls 'E:\'
sydb -t bt:AA:BB:CC:DD:EE:FF screenshot e51.bmp
sydb -t tcp:192.168.1.50 push App.jar 'E:\App.jar'
```

## Build

```sh
sh packaging/build-all.sh    # deb + rpm + Arch package
server/build.sh              # S60SDK / GCC14 / ELF2E32
server/package.sh            # makesis / signsis / rcomp
```

## License

MIT.

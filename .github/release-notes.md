adb for Symbian phones, built by GitHub Actions.

**0.2.0 — the phone always asks first.** Every TCP client now makes the phone show a Yes/No
dialog naming the remote address; the serial transport asks once when the daemon starts. A refused,
dismissed or unavailable prompt means no connection: there is no silent path into the device. The
token HMAC challenge still runs after the user says yes.

**Phone (SISX)** — signed with a development certificate; install on a jailbroken E51 with the
installserver/Open4All patches. It installs the server, a TCP configuration and a startup-list
record, so `sydbd` starts after a reboot. The token is `C:\data\sydbd.token` after the first boot.

**Host CLI (Python 3, no third-party modules)**

- Debian/Ubuntu: `sudo apt install ./sydb_<version>_all.deb`
- Fedora/RHEL: `sudo dnf install ./sydb-<version>-1.*.noarch.rpm`
- Arch: `sudo pacman -U sydb-<version>-1-any.pkg.tar.zst`

Run `sydb --help` for English usage and `sydb skill` for the bundled AI-agent skill. Verify the
downloads with `SHA256SUMS`.

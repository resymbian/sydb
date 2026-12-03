adb for Symbian phones, built by GitHub Actions.

**Phone (SISX)** — signed with a development certificate; install on a jailbroken E51 with the
installserver/Open4All patches. It installs the server, a TCP configuration and a startup-list
record, so `sydbd` starts after a reboot. The token is `C:\data\sydbd.token` after the first boot.

**Host CLI (Python 3, no third-party modules)**

- Debian/Ubuntu: `sudo apt install ./sydb_<version>_all.deb`
- Fedora/RHEL: `sudo dnf install ./sydb-<version>-1.*.noarch.rpm`
- Arch: `sudo pacman -U sydb-<version>-1-any.pkg.tar.zst`

Run `sydb --help` for English usage and `sydb skill` for the bundled AI-agent skill. Verify the
downloads with `SHA256SUMS`.

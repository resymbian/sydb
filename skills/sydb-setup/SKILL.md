---
name: sydb-setup
description: Step-by-step interactive guide for an AI assistant to help a user install, configure, and verify sydb on a Nokia S60 3rd phone (E51) and Linux host.
---

# sydb Setup Guide (AI Assistant Skill)

Follow these steps interactively with the user. Wait for the user to confirm each phone-side step before moving on.

## 1. Prerequisites check (Phone)
Ask the user to confirm:
- Phone model & OS: **Nokia E51 / S60 3rd Edition FP1 (Symbian 9.2)**.
- Because `sydbd.exe` uses `All-TCB` capabilities and is self-signed, the phone needs **installserver / Open4All** patches (standard on a jailbroken S60 3rd phone).
- The phone and the host computer are on the **same trusted private Wi-Fi network** (never expose port `5555` to untrusted networks).

## 2. Install the host CLI (`sydb`)
Check if `sydb` is already installed on the host:
```sh
sydb --version
```
If not installed, help the user install the latest release package for their distro from `https://github.com/resymbian/sydb/releases` (`.deb`, `.rpm`, or `.pkg.tar.zst`), or run directly from the repo with `python3 host/sydb.py`.

## 3. Install `sydbd` on the Nokia phone
1. Have the user download `sydb-<version>.sisx` from the latest GitHub release and copy it to the phone (`E:\` or `C:\`).
2. Open the `.sisx` from the phone's **File Manager** and install it to Phone Memory (`C:`).
3. **Reboot the phone** so the S60 startup-list (`C:\private\101f875a\import\E0001DC0.rsc`) launches `sydbd.exe` automatically.

## 4. Connect Wi-Fi and get the pairing code + IP
1. After rebooting, open **`sydbd`** from the phone's **Applications menu** (`Aplicaciones`).
2. It will prompt you to select your **Wi-Fi access point**, connect, and display a popup on screen with:
   - Your phone's **Wi-Fi IP and port** (e.g. `192.168.1.42:5555`)
   - Your **6-digit pairing code** (also saved in `C:\data\sydbd.token`)
3. Save the 6-digit code on the host:
```sh
mkdir -p ~/.config/sydb
printf '%s\n' '<6-DIGIT-CODE>' > ~/.config/sydb/token
chmod 600 ~/.config/sydb/token
```

## 5. Find the phone's Wi-Fi IP and test connection
1. Ask the user for the phone's Wi-Fi IP address (or check their router's DHCP leases / phone WLAN connection details).
2. Remind the user: **every TCP connection pops up a Yes/No confirmation dialog on the phone screen**. They must be holding the phone and press **Yes**.
3. Run a safe read-only test:
```sh
sydb -t tcp:<PHONE_IP> ping
sydb -t tcp:<PHONE_IP> info
```

## 6. Troubleshooting
- **Connection refused**: Check Wi-Fi is connected on the phone and `sydbd.exe` started after reboot. Verify `C:\data\sydbd.ini` has `transport=tcp` and `port=5555`.
- **Timeout on connect**: The Yes/No confirmation dialog is probably waiting on the phone screen. Do not retry in a loop; ask the user to check the phone.
- **Bad token**: Re-check `~/.config/sydb/token` has the exact 64 hex characters from `C:\data\sydbd.token` with no extra spaces. Five consecutive bad attempts trigger a 30-second cooldown.
- **Usage skill**: Once `ping` works, read `skills/sydb/SKILL.md` (or `sydb skill`) for day-to-day file/screenshot/key commands and safety rules.

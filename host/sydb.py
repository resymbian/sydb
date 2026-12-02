#!/usr/bin/env python3
"""sydb: host side of the sydb bridge for Symbian phones.

The phone runs sydbd.exe (server/sydbd.cpp); this tool speaks its line-JSON protocol over a byte
stream and gives you adb-like verbs.

Transports (-t/--transport, default tcp:127.0.0.1:5555):
  tcp:HOST[:PORT]      the physical phone on Wi-Fi (sydbd listens on 5555 by default)
  unix:PATH            a byte socket: qembian's virtual phone UART (build/instances/NAME/agent.sock)
  serial:PATH          alias of unix:
  pty:PATH             a pseudo-terminal or tty device (the same code path as tty:PATH)

Verbs:
  ping                       device liveness and version
  info                       version, transport, HAL identity, screen
  ls PATH                    list a directory
  pull REMOTE [LOCAL]        copy a file off the phone (CRC checked)
  push LOCAL REMOTE [--mkdir] copy a file to the phone (CRC checked)
  screenshot [OUT.bmp]       screen capture (BMP, 32-bit)
  key NAME...                inject key presses: up down left right ok lsk rsk 0-9 * # call end

Examples:
  sydb.py ping             # the token comes from --token, $SYDB_TOKEN or ~/.config/sydb/token
  sydb.py -t unix:../qembian/build/instances/sydbd-test/agent.sock screenshot /tmp/e51.bmp
  sydb.py -t tcp:192.168.1.50 ls 'E:\\'
  sydb.py push ./Snake.jar 'E:\\Snake.jar'
"""
import argparse
import hashlib
import hmac
import json
import os
import socket
import sys
import time
import zlib

DEFAULT_TRANSPORT = os.environ.get("SYDB_TRANSPORT", "tcp:127.0.0.1:5555")
DEFAULT_TOKEN_FILE = os.path.join(os.path.expanduser("~"), ".config", "sydb", "token")


def load_token(explicit=None, token_file=None):
    """--token, then $SYDB_TOKEN, then the token file (default ~/.config/sydb/token)."""
    if explicit:
        return explicit.strip()
    env = os.environ.get("SYDB_TOKEN")
    if env:
        return env.strip()
    path = token_file or DEFAULT_TOKEN_FILE
    try:
        with open(path) as f:
            token = f.read().strip()
    except OSError:
        raise SystemExit(
            "sydb: no token. Pass --token, set SYDB_TOKEN, or write the phone's "
            "C:\\data\\sydbd.token value to %s" % path)
    if not token:
        raise SystemExit("sydb: token file %s is empty" % path)
    return token


class Link:
    def __init__(self, spec, timeout=60.0):
        self.spec = spec
        self.timeout = timeout
        self.buf = b""
        self.sock = None
        self.fd = None
        kind, _, rest = spec.partition(":")
        if not rest:
            raise SystemExit("sydb: transport must be tcp:HOST[:PORT], unix:PATH or pty:PATH")
        if kind == "tcp":
            host, _, port = rest.rpartition(":") if ":" in rest else (rest, "", "5555")
            self.sock = socket.create_connection((host or "127.0.0.1", int(port)), timeout=timeout)
            self.sock.settimeout(timeout)
        elif kind in ("unix", "serial"):
            if not os.path.exists(rest):
                raise SystemExit("sydb: no such socket: %s" % rest)
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.settimeout(timeout)
            self.sock.connect(rest)
        elif kind in ("pty", "tty"):
            if not os.path.exists(rest):
                raise SystemExit("sydb: no such pty: %s" % rest)
            self.fd = os.open(rest, os.O_RDWR | os.O_NOCTTY)
        else:
            raise SystemExit("sydb: unknown transport %r" % kind)
        self.next_id = 1

    def close(self):
        try:
            if self.fd is not None:
                os.close(self.fd)
            elif self.sock is not None:
                self.sock.close()
        except OSError:
            pass

    def write(self, data):
        if self.fd is not None:
            while data:
                data = data[os.write(self.fd, data):]
        else:
            self.sock.sendall(data)

    def _fill(self):
        if self.fd is not None:
            chunk = os.read(self.fd, 65536)
        else:
            chunk = self.sock.recv(65536)
        if not chunk:
            raise RuntimeError("phone closed the link")
        self.buf += chunk

    def read_line(self):
        while b"\n" not in self.buf:
            self._fill()
        line, self.buf = self.buf.split(b"\n", 1)
        return line.rstrip(b"\r")

    def read_exact(self, n):
        while len(self.buf) < n:
            self._fill()
        data, self.buf = self.buf[:n], self.buf[n:]
        return data

    def authenticate(self, token):
        """hello -> HMAC-SHA256(token, nonce) -> auth; required before any other verb."""
        hello = self.request("hello")
        nonce_hex = hello.get("nonce")
        if not hello.get("ok") or not nonce_hex:
            raise SystemExit("sydb: phone did not offer authentication")
        try:
            key = bytes.fromhex(token)
        except ValueError:
            key = token.encode()
        proof = hmac.new(key, bytes.fromhex(nonce_hex), hashlib.sha256).hexdigest()
        rep = self.request("auth", proof=proof)
        if not rep.get("ok"):
            raise SystemExit("sydb: authentication rejected (wrong token?)")

    def request(self, op, **fields):
        req = {"id": self.next_id, "op": op}
        req.update(fields)
        self.next_id += 1
        self.write((json.dumps(req) + "\n").encode())
        for _ in range(16):                    # skip unsolicited events (hello, ...)
            line = self.read_line()
            try:
                rep = json.loads(line)
            except ValueError:
                raise RuntimeError("bad reply from phone: %r" % line[:200])
            if rep.get("id") == req["id"]:
                return rep
            if "id" in rep:
                raise RuntimeError("reply id %r does not match request %r" % (rep.get("id"), req["id"]))
        raise RuntimeError("too many unsolicited events before the reply")


def need(rep):
    if not rep.get("ok"):
        raise SystemExit("sydb: %s (code %s)" % (rep.get("error", "failed"), rep.get("code")))
    return rep


def parse_crc(value):
    if value is None:
        return None
    return int(value, 16) if str(value).lower().startswith("0x") else int(value)


def human_size(n):
    for unit in ("B", "KiB", "MiB", "GiB"):
        if n < 1024 or unit == "GiB":
            return ("%d %s" % (n, unit)) if unit == "B" else ("%.1f %s" % (n, unit))
        n /= 1024.0


def cmd_ping(link, args):
    rep = need(link.request("ping"))
    print("pong: sydbd %s, uptime %.1f s" % (rep.get("ver", "?"), rep.get("uptime_ms", 0) / 1000.0))


def cmd_info(link, args):
    rep = need(link.request("info"))
    print(json.dumps({k: v for k, v in rep.items() if k not in ("id", "ok")}, indent=2))


def cmd_ls(link, args):
    path = args[0] if args else "C:\\"
    rep = need(link.request("ls", path=path))
    print(rep.get("path", path))
    for item in rep.get("items", []):
        if item.get("type") == "dir":
            print("  %-16s            %s/" % (item.get("mtime", ""), item.get("name", "")))
        else:
            print("  %-16s %10s  %s" % (item.get("mtime", ""), item.get("size", 0), item.get("name", "")))


def cmd_pull(link, args):
    if not args:
        raise SystemExit("usage: sydb pull REMOTE [LOCAL]")
    remote = args[0]
    local = args[1] if len(args) > 1 else os.path.basename(remote.replace("\\", "/"))
    rep = need(link.request("pull", path=remote))
    size = int(rep.get("size", 0))
    data = link.read_exact(size) if size else b""
    crc = parse_crc(rep.get("crc32"))
    if crc is not None and zlib.crc32(data) & 0xFFFFFFFF != crc:
        raise SystemExit("sydb: CRC mismatch on pull (%s)" % remote)
    with open(local, "wb") as f:
        f.write(data)
    print("%s -> %s (%s)" % (remote, local, human_size(size)))


def cmd_push(link, args):
    if len(args) < 2:
        raise SystemExit("usage: sydb push LOCAL REMOTE [--mkdir]")
    local, remote = args[0], args[1]
    mkdir = "--mkdir" in args
    with open(local, "rb") as f:
        data = f.read()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    fields = {"path": remote, "size": len(data), "crc32": "0x%08x" % crc}
    if mkdir:
        fields["mkdir"] = True
    link.write((json.dumps(dict(fields, id=link.next_id, op="push")) + "\n").encode())
    link.next_id += 1
    line = link.read_line()
    rep = json.loads(line)
    if not rep.get("ok") or not rep.get("go"):
        need(rep)
    link.write(data)
    rep = need(json.loads(link.read_line()))
    print("%s -> %s (%s, crc 0x%08x)" % (local, remote, human_size(len(data)), parse_crc(rep.get("crc32", crc))))


def cmd_screenshot(link, args):
    out = args[0] if args else time.strftime("screenshot-%Y%m%d-%H%M%S.bmp")
    rep = need(link.request("screenshot"))
    size = int(rep.get("size", 0))
    data = link.read_exact(size) if size else b""
    with open(out, "wb") as f:
        f.write(data)
    print("%s (%dx%d, %s)" % (out, rep.get("w", 0), rep.get("h", 0), human_size(size)))


def cmd_key(link, args):
    if not args:
        raise SystemExit("usage: sydb key NAME...")
    rep = need(link.request("key", keys=",".join(args)))
    print("sent %d key(s)" % rep.get("sent", 0))


VERBS = {
    "ping": cmd_ping,
    "info": cmd_info,
    "ls": cmd_ls,
    "pull": cmd_pull,
    "push": cmd_push,
    "screenshot": cmd_screenshot,
    "key": cmd_key,
}


def main(argv):
    ap = argparse.ArgumentParser(prog="sydb", description="adb-like host for the sydb Symbian bridge")
    ap.add_argument("-t", "--transport", default=DEFAULT_TRANSPORT,
                    help="tcp:HOST[:PORT] or unix:PATH (default %s)" % DEFAULT_TRANSPORT)
    ap.add_argument("--timeout", type=float, default=60.0)
    ap.add_argument("--token", help="shared token from the phone (else $SYDB_TOKEN or a token file)")
    ap.add_argument("--token-file", help="file holding the token (default ~/.config/sydb/token)")
    ap.add_argument("--json", action="store_true", help="print raw replies")
    ap.add_argument("verb", choices=sorted(VERBS))
    ap.add_argument("args", nargs=argparse.REMAINDER)
    a = ap.parse_args(argv)
    link = Link(a.transport, a.timeout)
    try:
        link.authenticate(load_token(a.token, a.token_file))
        if a.json:
            rep = link.request(a.verb, **dict(zip(a.args[::2], a.args[1::2]))) if a.args else link.request(a.verb)
            print(json.dumps(rep, indent=2))
        else:
            VERBS[a.verb](link, a.args)
    finally:
        link.close()


if __name__ == "__main__":
    main(sys.argv[1:])

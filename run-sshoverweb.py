"""
Simple python script to run the server.
Copyright (c) 2026 Alan. All Rights Reserved.
"""

# This launches the server and copies the token for you using ctypes

import argparse
import ctypes
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from collections import deque
from ctypes import wintypes
from urllib.parse import quote, urlparse

DEFAULT_DOWNLOAD_ROOT = r"C:\sshoverweb_downloads"
EXE_NAMES = ("sshonweb.exe", "sshonweb_s.exe", "webssh.exe")
GITHUB_PAGE_ORIGIN = "https://alanbutidk.github.io/sshOverWeb"
TOKEN_RE = re.compile(r"[0-9a-f]{64}")  # the server prints a 64-char hex key
LINK_RE = re.compile(r"https://(?!api\.)[a-z0-9-]+\.trycloudflare\.com", re.I)
PROBLEM_RE = re.compile(r"\b(ERR|error|failed)\b", re.I)

# ---------------------------------------------------------------- clipboard
CF_UNICODETEXT = 13
GMEM_MOVEABLE = 0x0002

k32 = (
    ctypes.WinDLL("kernel32", use_last_error=True) if sys.platform == "win32" else None
)
u32 = ctypes.WinDLL("user32", use_last_error=True) if sys.platform == "win32" else None

if k32:
    # Explicit types: handles are 64-bit, the ctypes default (int) would truncate them.
    k32.GlobalAlloc.argtypes = [wintypes.UINT, ctypes.c_size_t]
    k32.GlobalAlloc.restype = wintypes.HGLOBAL
    k32.GlobalLock.argtypes = [wintypes.HGLOBAL]
    k32.GlobalLock.restype = ctypes.c_void_p
    k32.GlobalUnlock.argtypes = [wintypes.HGLOBAL]
    k32.GlobalUnlock.restype = wintypes.BOOL
    k32.GlobalFree.argtypes = [wintypes.HGLOBAL]
    k32.GlobalFree.restype = wintypes.HGLOBAL
    u32.OpenClipboard.argtypes = [wintypes.HWND]
    u32.OpenClipboard.restype = wintypes.BOOL
    u32.CloseClipboard.restype = wintypes.BOOL
    u32.EmptyClipboard.restype = wintypes.BOOL
    u32.GetClipboardData.argtypes = [wintypes.UINT]
    u32.GetClipboardData.restype = wintypes.HANDLE
    u32.SetClipboardData.argtypes = [wintypes.UINT, wintypes.HANDLE]
    u32.SetClipboardData.restype = wintypes.HANDLE
    u32.RegisterClipboardFormatW.argtypes = [wintypes.LPCWSTR]
    u32.RegisterClipboardFormatW.restype = wintypes.UINT


def _open_clipboard():
    for _ in range(20):  # another app may hold it for a moment
        if u32.OpenClipboard(None):
            return
        time.sleep(0.05)
    raise OSError("could not open the clipboard")


def _put(fmt, raw):
    h = k32.GlobalAlloc(GMEM_MOVEABLE, len(raw))
    if not h:
        raise OSError("GlobalAlloc failed")
    p = k32.GlobalLock(h)
    ctypes.memmove(p, raw, len(raw))
    k32.GlobalUnlock(h)
    if not u32.SetClipboardData(fmt, h):
        k32.GlobalFree(h)
        raise OSError(
            ctypes.get_last_error(), "SetClipboardData failed"
        )  # on success Windows owns h


def copy_secret(text):
    """Copy text, and ask Windows to keep it out of clipboard history and the cloud clipboard."""
    _open_clipboard()
    try:
        u32.EmptyClipboard()
        _put(CF_UNICODETEXT, (text + "\0").encode("utf-16-le"))
        for name in ("CanIncludeInClipboardHistory", "CanUploadToCloudClipboard"):
            _put(u32.RegisterClipboardFormatW(name), (0).to_bytes(4, "little"))
    finally:
        u32.CloseClipboard()


def clipboard_text():
    _open_clipboard()
    try:
        h = u32.GetClipboardData(CF_UNICODETEXT)
        p = k32.GlobalLock(h) if h else None
        if not p:
            return None
        try:
            return ctypes.wstring_at(p)
        finally:
            k32.GlobalUnlock(h)
    finally:
        u32.CloseClipboard()


def clear_if_ours(token):
    """Wipe the clipboard on exit, but only if it still holds our key."""
    try:
        if clipboard_text() == token:
            _open_clipboard()
            try:
                u32.EmptyClipboard()
            finally:
                u32.CloseClipboard()
            print("[launcher] Clipboard cleared.")
    except OSError:
        pass


# ------------------------------------------------------------------- launcher
def find_exe(explicit):
    if explicit:
        return os.path.abspath(explicit)
    here = os.path.dirname(os.path.abspath(__file__))
    for folder in (here, os.getcwd()):
        for name in EXE_NAMES:
            path = os.path.join(folder, name)
            if os.path.isfile(path):
                return path
    sys.exit(
        "Could not find the server exe (looked for %s). Use --exe PATH."
        % ", ".join(EXE_NAMES)
    )


def server_port(server_args):
    if "--port" in server_args:
        try:
            return int(server_args[server_args.index("--port") + 1])
        except (IndexError, ValueError):
            pass
    return 8080


def watch_tunnel(proc):
    """Runs in its own thread: show the tunnel link and nothing else from cloudflared."""
    link = None
    problems = deque(maxlen=3)
    for line in proc.stdout:
        if link is None:
            m = LINK_RE.search(line)
            if m:
                link = m.group(0)
                STATE["tunnel"] = link
                print("[launcher] Tunnel link: " + link, flush=True)
                continue
            if PROBLEM_RE.search(line):
                problems.append(line.strip())
    proc.wait()
    if link is None:
        STATE["tunnel_dead"] = True
        print("[launcher] cloudflared exited without giving a link.", flush=True)
        for p in problems:
            print("[launcher]   " + p, flush=True)
    else:
        print("[launcher] Tunnel closed.", flush=True)


def start_tunnel(explicit, port):
    path = explicit or shutil.which("cloudflared")
    if not path:
        print(
            "[launcher] cloudflared not found on PATH, skipping the tunnel "
            "(use --cloudflared PATH, or --no-tunnel to silence this).",
            flush=True,
        )
        return None
    proc = subprocess.Popen(
        [path, "tunnel", "--no-autoupdate", "--url", "http://127.0.0.1:%d" % port],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )
    threading.Thread(target=watch_tunnel, args=(proc,), daemon=True).start()
    return proc


STATE = {"tunnel": None, "tunnel_dead": False, "fp": None}
PAIR_RE = re.compile(r"PAIR CODE: ([A-Z2-9]{8})")
FP_RE = re.compile(r"TLS FINGERPRINT: ([0-9a-f]{64})")


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def server_bind(server_args):
    if "--bind" in server_args:
        try:
            return server_args[server_args.index("--bind") + 1]
        except IndexError:
            pass
    return "127.0.0.1"


def server_tls_port(server_args):
    if "--tls-port" in server_args:
        try:
            return int(server_args[server_args.index("--tls-port") + 1])
        except (IndexError, ValueError):
            pass
    return 8443


def pair_link(args, server_args, code):
    """sshow://pair link: your own proxy, else the encrypted LAN address, else the tunnel."""
    port = server_port(server_args)
    bind = server_bind(server_args)
    extra = ""
    if args.public_url:
        base = args.public_url
    elif args.lan:
        base = "https://%s:%d" % (lan_ip(), server_tls_port(server_args))
        if STATE["fp"]:
            extra = "&fp=" + STATE["fp"]  # the phone pins this certificate
    elif STATE["tunnel"]:
        base = STATE["tunnel"]
    elif bind not in ("127.0.0.1", "localhost"):
        base = "http://%s:%d" % (lan_ip() if bind in ("0.0.0.0", "::") else bind, port)
    else:
        base = "http://127.0.0.1:%d" % port
    if "://" not in base:
        base = "https://" + base
    u = urlparse(base)
    tls = "&tls=1" if u.scheme in ("https", "wss") else ""
    return "sshow://pair?host=%s&code=%s%s%s" % (
        quote(u.netloc, safe=":"),
        code,
        tls,
        extra,
    )


def show_qr(link):
    try:
        import qrcode
    except ImportError:
        print("[launcher] (pip install qrcode  to show a QR code here)", flush=True)
        return
    qr = qrcode.QRCode(border=1)
    qr.add_data(link)
    qr.make(fit=True)
    qr.print_ascii(invert=True)


def show_pair(args, server_args, code):
    def run():
        waiting_for_tunnel = (
            not args.public_url
            and not args.lan
            and args.tunnel == "cloudflared"
            and not args.no_tunnel
        )
        if args.lan and not args.public_url:
            for _ in range(40):  # the certificate fingerprint is printed at start
                if STATE["fp"]:
                    break
                time.sleep(0.25)
        if waiting_for_tunnel:
            for _ in range(60):  # the tunnel link shows up a few seconds after start
                if STATE["tunnel"] or STATE["tunnel_dead"]:
                    break
                time.sleep(0.5)
        link = pair_link(args, server_args, code)
        print("[launcher] Link your phone (code valid 2 minutes):", flush=True)
        print("[launcher]   " + link, flush=True)
        show_qr(link)

    threading.Thread(target=run, daemon=True).start()


def forward_stdin(proc):
    """Console input (Enter, p, l, r <id>) goes to the server."""
    try:
        for line in sys.stdin:
            proc.stdin.write(line)
            proc.stdin.flush()
    except (OSError, ValueError):
        pass
    finally:
        try:
            proc.stdin.close()
        except OSError:
            pass


def main():
    if sys.platform != "win32":
        sys.exit("This launcher is Windows-only (the server uses ConPTY).")
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, OSError):
        pass

    ap = argparse.ArgumentParser(
        description="Run sshonweb, copy its session key, and expose it. "
        "Any other options (--origin, --local, --port, --pair, --web ...) are passed to the server.",
        allow_abbrev=False,
    )
    ap.add_argument(
        "--exe", help="path to the server exe (default: next to this script)"
    )
    ap.add_argument(
        "--download-root",
        default=DEFAULT_DOWNLOAD_ROOT,
        help="folder that downloads are allowed from (default: %(default)s)",
    )
    ap.add_argument(
        "--no-downloads", action="store_true", help="start without file downloads"
    )
    ap.add_argument(
        "--no-copy", action="store_true", help="do not copy the session key"
    )
    ap.add_argument(
        "--tunnel",
        choices=("cloudflared", "none"),
        default="cloudflared",
        help="how to expose the server (default: cloudflared). "
        "Use none with nginx, Caddy, Tailscale or --lan.",
    )
    ap.add_argument("--no-tunnel", action="store_true", help="same as --tunnel none")
    ap.add_argument(
        "--cloudflared", help="path to cloudflared (default: found on PATH)"
    )
    ap.add_argument(
        "--public-url",
        help="address your own proxy serves (nginx, Caddy, Tailscale); "
        "used in the phone QR code",
    )
    ap.add_argument(
        "--lan",
        action="store_true",
        help="encrypted (TLS) listener on your network (--tls --phone) for a phone on the same Wi-Fi",
    )
    ap.add_argument(
        "--github-page-origin",
        action="store_true",
        help="allow the official web client on GitHub Pages to connect",
    )
    args, server_args = ap.parse_known_args()
    if args.no_tunnel:
        args.tunnel = "none"
    if args.lan:
        if "--tls" not in server_args:
            server_args += ["--tls"]
        if "--phone" not in server_args and "--pair" not in server_args:
            server_args += ["--phone"]
    if args.github_page_origin:
        # Two separate arguments. An origin is scheme://host only, without a path.
        server_args += ["--origin", GITHUB_PAGE_ORIGIN]
    exe = find_exe(args.exe)
    cmd = [exe]
    if not args.no_downloads and "--download-root" not in server_args:
        root = os.path.normpath(os.path.expandvars(args.download_root))
        os.makedirs(root, exist_ok=True)
        cmd += ["--download-root", root]
    cmd += server_args

    print("[launcher] " + " ".join(cmd), flush=True)
    # cwd = exe folder, so a relative --web index.html resolves next to the exe.
    proc = subprocess.Popen(
        cmd,
        cwd=os.path.dirname(exe),
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )
    threading.Thread(target=forward_stdin, args=(proc,), daemon=True).start()

    tunnel = None
    if args.tunnel == "cloudflared":
        tunnel = start_tunnel(args.cloudflared, server_port(server_args))
    if args.public_url:
        print("[launcher] Public address: " + args.public_url, flush=True)

    token = None
    try:
        for line in proc.stdout:
            print(line, end="", flush=True)
            if token is None and TOKEN_RE.fullmatch(line.strip()):
                token = line.strip()
                if not args.no_copy:
                    try:
                        copy_secret(token)
                        print(
                            "[launcher] Session key copied to the clipboard.",
                            flush=True,
                        )
                    except OSError as e:
                        print("[launcher] Could not copy the key: %s" % e, flush=True)
            mf = FP_RE.search(line)
            if mf:
                STATE["fp"] = mf.group(1)
            m = PAIR_RE.search(line)
            if m:
                show_pair(args, server_args, m.group(1))
        rc = proc.wait()
    except KeyboardInterrupt:
        proc.terminate()
        rc = proc.wait()
    finally:
        if tunnel and tunnel.poll() is None:
            tunnel.terminate()
        if token and not args.no_copy:
            clear_if_ours(token)
    sys.exit(rc)


if __name__ == "__main__":
    main()


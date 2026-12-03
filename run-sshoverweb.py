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
import subprocess
import sys
import threading
import time
from collections import deque
from ctypes import wintypes

DEFAULT_DOWNLOAD_ROOT = r"C:\sshoverweb_downloads"
EXE_NAMES = ("sshonweb.exe", "sshonweb_s.exe", "webssh.exe")
TOKEN_RE = re.compile(r"[0-9a-f]{64}")  # the server prints a 64-char hex key
LINK_RE = re.compile(r"https://(?!api\.)[a-z0-9-]+\.trycloudflare\.com", re.I)
PROBLEM_RE = re.compile(r"\b(ERR|error|failed)\b", re.I)

# ---------------------------------------------------------------- clipboard
CF_UNICODETEXT = 13
GMEM_MOVEABLE = 0x0002

k32 = ctypes.WinDLL("kernel32", use_last_error=True) if sys.platform == "win32" else None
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
        raise OSError(ctypes.get_last_error(), "SetClipboardData failed")  # on success Windows owns h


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
    sys.exit("Could not find the server exe (looked for %s). Use --exe PATH." % ", ".join(EXE_NAMES))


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
                print("[launcher] Tunnel link: " + link, flush=True)
                continue
            if PROBLEM_RE.search(line):
                problems.append(line.strip())
    proc.wait()
    if link is None:
        print("[launcher] cloudflared exited without giving a link.", flush=True)
        for p in problems:
            print("[launcher]   " + p, flush=True)
    else:
        print("[launcher] Tunnel closed.", flush=True)


def start_tunnel(explicit, port):
    path = explicit or shutil.which("cloudflared")
    if not path:
        print("[launcher] cloudflared not found on PATH, skipping the tunnel "
              "(use --cloudflared PATH, or --no-tunnel to silence this).", flush=True)
        return None
    proc = subprocess.Popen(
        [path, "tunnel", "--no-autoupdate", "--url", "http://127.0.0.1:%d" % port],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace", bufsize=1,
    )
    threading.Thread(target=watch_tunnel, args=(proc,), daemon=True).start()
    return proc


def main():
    if sys.platform != "win32":
        sys.exit("This launcher is Windows-only (the server uses ConPTY).")

    ap = argparse.ArgumentParser(
        description="Run sshonweb and copy its session key to the clipboard. "
                    "Any other options (--origin, --local, --port, --web ...) are passed to the server.",
        allow_abbrev=False,
    )
    ap.add_argument("--exe", help="path to the server exe (default: next to this script)")
    ap.add_argument("--download-root", default=DEFAULT_DOWNLOAD_ROOT,
                    help="folder that downloads are allowed from (default: %(default)s)")
    ap.add_argument("--no-downloads", action="store_true", help="start without file downloads")
    ap.add_argument("--no-copy", action="store_true", help="do not copy the session key")
    ap.add_argument("--no-tunnel", action="store_true", help="do not start cloudflared")
    ap.add_argument("--cloudflared", help="path to cloudflared (default: found on PATH)")
    args, server_args = ap.parse_known_args()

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
        cmd, cwd=os.path.dirname(exe),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace", bufsize=1,
    )

    tunnel = None if args.no_tunnel else start_tunnel(args.cloudflared, server_port(server_args))

    token = None
    try:
        for line in proc.stdout:
            print(line, end="", flush=True)
            if token is None and TOKEN_RE.fullmatch(line.strip()):
                token = line.strip()
                if not args.no_copy:
                    try:
                        copy_secret(token)
                        print("[launcher] Session key copied to the clipboard.", flush=True)
                    except OSError as e:
                        print("[launcher] Could not copy the key: %s" % e, flush=True)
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
<p align="center"><img src="logo/sshOverWeb.png" width="120" alt="sshOverWeb logo"></p>

<h1 align="center">sshOverWeb</h1>

<p align="center">A terminal in your browser that talks to your own Windows machine.</p>

Open a web page, paste a link and a key, and you get a proper terminal with tabs: `cmd.exe` in one, PowerShell in another, an SSH session to a Linux box in a third. You can also pull files down to whatever device you're on.

The page itself is just one HTML file, so it can live on GitHub Pages. The part that actually runs your shells is a small C program on your PC.

There is also an **Android app** (in [`phone/`](phone)) with an Esc/Ctrl/Alt/Fn key bar. You link your phone once by scanning a QR code, and after that it connects without typing a key.

> [!NOTE]
> Diagram made by `Claude AI`

```
 browser or phone app             how it gets in                your PC
âââââââââââââââââââââââââ wss:// ââââââââââââââââââââââââ    ââââââââââââââââââââââ
â index.html (GitHub    â ââââââº â cloudflared tunnel,  â ââº â sshonweb.exe       â
â Pages) or the Android â        â nginx / Caddy, or    â    â  ââ cmd / pwsh     â
â app                   â        â your Wi-Fi           â    â  ââ SSH to hosts   â
âââââââââââââââââââââââââ        ââââââââââââââââââââââââ    â  ââ file downloads â
                                                             ââââââââââââââââââââââ
```

## What you need

- Windows 10 version 1809 or newer (local shells use ConPTY)
- The server, built from `sshonweb.c` and `pairing.c` (see [Building](#building) below)
- A way in from outside your PC, only if you need one: [`cloudflared`](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/downloads/), or your own nginx or Caddy (see [Other ways to reach the server](#other-ways-to-reach-the-server))
- Optional: Python 3 for the [launcher](#the-launcher-optional) (`pip install qrcode` shows the phone QR code in the console)
- Optional: an Android phone for the [app](#the-android-app)

## Building

The server is one C file. It uses [CivetWeb](https://github.com/civetweb/civetweb) for the web server and [libssh](https://www.libssh.org/) for SSH. These steps use [MSYS2](https://www.msys2.org/) (UCRT64).

Install the tools once, from an MSYS2 UCRT64 shell:

```
pacman -S git mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libssh mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-zlib
```

### With make (easiest)

Install `make` too (`pacman -S make`), then run this in the repo folder:

```
make
```

It downloads CivetWeb on the first run, embeds the icon from `logo/`, compiles `sshonweb.c` and `pairing.c`, and produces `sshonweb.exe`. Use `make clean` to remove the build output, or `make distclean` to also delete the downloaded CivetWeb folder.

### By hand

Or run the steps yourself. Fetch CivetWeb next to the source, embed the icon, and compile everything into one exe:

```
git clone --depth 1 --branch v1.16 https://github.com/civetweb/civetweb
windres --include-dir=logo logo/icon.rc -O coff -o icon.o
gcc -O2 -o sshonweb.exe sshonweb.c pairing.c icon.o civetweb/src/civetweb.c -Icivetweb/include -DUSE_WEBSOCKET -DNO_SSL -DNO_CGI -DLIBSSH_STATIC -mconsole -static -lssh -lssl -lcrypto -lz -lws2_32 -lbcrypt -lcrypt32 -liphlpapi -lgdi32 -luser32 -ladvapi32
```

CivetWeb is compiled straight from its source, so there is no separate library to install. `-DNO_SSL` switches off CivetWeb's own HTTPS because the tunnel or proxy already provides it. `-DLIBSSH_STATIC` is needed for a static libssh build. `pairing.c` is the phone pairing code and uses the same OpenSSL that libssh needs.

If the linker says it can't find a static `-lssh` or `-lz`, build without `-static` and `-DLIBSSH_STATIC`. Then copy the DLLs the exe needs (check with `ldd sshonweb.exe`) from `ucrt64\bin` next to it.

## Quickest try: everything on one PC

No tunnel, no GitHub. The server can hand out the page itself:

```
sshonweb.exe --local --web index.html
```

Open <http://127.0.0.1:8080>. The server prints a **session key** (64 characters) in its console. Paste it into the page and hit Connect.

If you don't pass `--local`, only SSH sessions are allowed.

## The launcher (optional)

`run-sshoverweb.py` starts the server for you with downloads from `C:\sshoverweb_downloads`, copies the session key to your clipboard, starts cloudflared and prints only the tunnel link. Options it doesn't know are passed on to the server:

```
python run-sshoverweb.py --origin https://<you>.github.io --local
```

| Option | What it does |
| --- | --- |
| `--exe PATH` | Use a specific server exe (default: next to the script). |
| `--download-root DIR` | Use a different download folder. |
| `--no-downloads` | Start without file downloads. |
| `--no-copy` | Don't touch the clipboard. |
| `--tunnel cloudflared\|none` | How to expose the server. Default `cloudflared`. Use `none` with nginx, Caddy, Tailscale or `--lan`. |
| `--no-tunnel` | Same as `--tunnel none`. |
| `--cloudflared PATH` | Use a cloudflared that isn't on your PATH. |
| `--public-url URL` | The address your own proxy serves (for example `https://term.example.com`). Used in the phone QR code. |
| `--lan` | Listen on your network (`--bind 0.0.0.0 --phone`) so a phone on the same Wi-Fi can connect. |

Your keystrokes go to the server, so Enter still quits it and `p`, `l` and `r <id>` (see below) work in the launcher's console too. The clipboard is cleared again when the server stops.

## Using it from anywhere

### 1. Put the page on GitHub

Add `index.html` to a repo, then go to **Settings Ã¢ÂÂ Pages**, choose "Deploy from a branch", `main`, `/ (root)`. After a few minutes you'll have `https://<you>.github.io/<repo>/`.

### 2. Start the server

```
sshonweb.exe --origin https://<you>.github.io --local --download-root E:\share
```

`--origin` is only the scheme and host. Leave out the repo name and the trailing slash, even for a project page. If you use a custom domain, use that instead.

### 3. Start a tunnel

```
cloudflared tunnel --url http://127.0.0.1:8080
```

It prints a link ending in `trycloudflare.com`.

### 4. Connect

Open your GitHub Pages address, paste the tunnel link and the session key, pick **SSH remote** or **Local program**, and connect.

The link and the key change every time you restart cloudflared or the server, so you'll paste fresh ones each time. The page remembers your last link, host, user and program, but never the key or your SSH password.

### Other ways to reach the server

cloudflared is the quickest, but it isn't the only way in:

- **nginx:** [`deploy/nginx.conf`](deploy/nginx.conf) is a ready config for your own domain with TLS and WebSocket support. Run the launcher with `--tunnel none --public-url https://term.example.com`.
- **Caddy:** [`deploy/Caddyfile`](deploy/Caddyfile) does the same in four lines, with automatic HTTPS.
- **PC behind a home router:** run nginx or Caddy on a VPS and bring the port to it with a reverse SSH tunnel (`ssh -N -R 127.0.0.1:8080:127.0.0.1:8080 user@vps`) or a VPN such as WireGuard or Tailscale. Tailscale Serve can also proxy to `127.0.0.1:8080` with TLS and needs no changes to the server.
- **Same Wi-Fi:** `--lan` in the launcher, or `--bind 0.0.0.0 --phone` on the server. This is plain `ws://`, so the login is protected but the terminal traffic is **not encrypted**. Windows will ask about the firewall.

With any of these, start the server with `--origin` for the page that hosts the frontend, `--phone` for the Android app, or both.

## Server options

| Option | What it does |
| --- | --- |
| `--port N` | Port to listen on. Default `8080`. |
| `--origin URL` | Allows a web page to connect, e.g. your GitHub Pages address. You can repeat it, up to four times. |
| `--local` | Allows starting local programs (`cmd.exe`, `pwsh.exe`, any path). Off by default. |
| `--download-root DIR` | Turns on file downloads, limited to files inside `DIR`. |
| `--web FILE` | Serves a frontend file at `/`. Default `index.html`. Only needed when you open the page from the server itself. |
| `--bind ADDR` | Address to listen on. Default `127.0.0.1` (this PC only). `0.0.0.0` listens on your network. |
| `--phone` | Allows the Android app (and turns off the Host check that blocks proxied or LAN requests). |
| `--pair` | Same as `--phone`, and prints a one-time pairing code at start. |
| `--devices FILE` | Where linked phones are stored. Default `devices.txt`. |

While the server runs: `p` prints a new pairing code, `l` lists linked phones, `r <id>` revokes one, and Enter quits.

## Using the terminal

- **Tabs:** press **+** to open another session. Your link and key are already filled in, so you only choose what to run. Close a tab with its **ÃÂ** or a middle-click.
- **Local programs:** type a name (`cmd.exe`), a full path (`C:\Program Files\PowerShell\7\pwsh.exe`), or a command with arguments (`cmd.exe /k echo hi`). Use the chips for the common ones.
- **Copy and paste:** select text and press Ctrl+C to copy. With nothing selected, Ctrl+C sends the usual interrupt. Paste with Ctrl+V.
- **Text size:** the **AÃ¢ÂÂ** and **A+** buttons.
- **Downloading a file:** press **Download** and type a path relative to your `--download-root`, like `logs/output.txt`. The file is held in browser memory while it downloads, so it suits normal files better than multi-gigabyte ones.

## The Android app

A native app (Kotlin) in [`phone/`](phone). The terminal is the same xterm.js with JetBrains Mono as the web page, plus a key bar above the keyboard so normal PC actions work:

- **Esc, Tab, arrows, `^C`, Paste**
- **Ctrl, Alt, Shift:** tap once and the next key you press is modified (Ctrl then `c` sends Ctrl+C)
- **Fn:** switches the bottom row to F1 to F12
- **Home, End, PgUp, PgDn, Ins, Del** and common symbols like `| ~ / \ -`

> [!NOTE]
> The app and the pairing code are new. The pairing code is tested, but the app has not been tried on a real phone yet, so expect rough edges.

### Get the app

There is no store release. Build the APK with GitHub Actions: open the **Actions** tab, choose **Android APK**, press **Run workflow**, then download the `sshOverWeb-phone-debug` artifact and install the APK (Android will ask you to allow installing from this source). The workflow fetches xterm.js and the font into the app's assets, so a plain Android Studio build needs the same files (see the "Fetch xterm.js" step in [`.github/workflows/android.yml`](.github/workflows/android.yml)).

### Link your phone

1. Start the server with pairing on: `python run-sshoverweb.py --pair --local` (or `--pair` on the server itself).
2. In the app, press **Link this phone (scan QR)** and scan the QR code the launcher prints. Without the launcher, the server prints `PAIR CODE: ...`; the launcher builds the QR from it and the address it knows.
3. From then on, leave the session key empty and press **Connect**.

The phone makes its own key pair in the Android Keystore, and the private key never leaves it. The server only stores the public key. At every login the server sends a random value and the phone signs it. The full protocol is in [`phone/PROTOCOL.md`](phone/PROTOCOL.md).

In the app's program box you can use anything the web page accepts, for example `cmd.exe`, `pwsh.exe` or `ssh.exe user@host`.

## Be careful with this

Anyone who has the session key and the link can run commands on your PC if you started with `--local`. Treat the key like a password.

- The key is random and new on every start.
- It is sent inside the first message over an encrypted connection (`wss://`), never in a URL, so it doesn't end up in logs or browser history. Downloads send it in a request header.
- SSH passwords go to your server over that same encrypted connection, and your server makes the SSH connection for you.
- Downloads can only reach files inside `--download-root`.
- Quick tunnel links are public while they run. Stop cloudflared when you're done.
- Only password and keyboard-interactive SSH login are supported, not key files.
- A linked phone is as powerful as the session key: with `--local` it can start shells. `devices.txt` holds only public keys, but it decides who can log in, so keep it private and revoke lost phones with `r <id>`.
- Pairing codes work once, expire after 2 minutes and are burned after 5 wrong guesses.
- `--phone` turns off the Host check that normally limits the server to this PC. The origin list (for browsers) and the session key or device signature (for everyone) still apply.
- `--lan` is plain `ws://`: anyone on the network can read the terminal traffic. Prefer a tunnel, nginx or Caddy with TLS.

## When something goes wrong

**"Could not reach the server" in the terminal.** The page can't open the connection. Check that cloudflared is running, that you pasted the link from its latest start, and that `--origin` exactly matches the address the page is hosted on. The message shows the value it expects.

**"Invalid session key".** The key is from an older run of the server. Copy the newest one from the console.

**Local program won't start.** The server needs `--local`. Also check the program name or path.

**Download says it's disabled.** Start the server with `--download-root`.

**cloudflared fails with a 429 when creating the tunnel.** Cloudflare's free quick tunnels are rate limited and have no uptime guarantee. Wait a few minutes, try another network, or use a different tunnel (ngrok, Tailscale Funnel) or a named Cloudflare tunnel. If the browser is on the same PC, skip the tunnel and use the `--web` approach above.

**Phone: "Pairing failed".** The code is wrong, was already used, or is older than 2 minutes. Press `p` in the server console for a new one.

**Phone: "Unknown phone".** The server doesn't know this phone any more (it was revoked, or `devices.txt` changed). Link it again.

**Phone can't connect and nothing shows up on the server.** Start the server with `--phone` (or `--pair`). On the same Wi-Fi also use `--lan` and allow the program through the Windows firewall.

**Session drops after being idle.** The page sends a small keep-alive every 25 seconds, but quick tunnels can still cut connections. Reconnect in a new tab.

## Files

- `sshonweb.c`: the server
- `pairing.c` and `pairing.h`: one-time pairing codes and phone login (OpenSSL)
- `makefile`: builds the exe (`make`)
- `run-sshoverweb.py`: the launcher
- `index.html`: the whole web frontend (xterm.js is loaded from a CDN, the JetBrains Mono font from Google Fonts)
- `phone/`: the Android app and its [protocol notes](phone/PROTOCOL.md)
- `.github/workflows/android.yml`: builds the APK
- `deploy/`: `nginx.conf` and `Caddyfile` examples
- `logo/`: the logo (`logo.svg`, `sshOverWeb.png`), the Windows icon (`sshOverWeb.ico`) and `icon.rc`, embedded into the exe at build time
- `LICENSE`: the full GPL-3.0 text

## License

sshOverWeb is licensed under the **GNU General Public License v3.0**. See `LICENSE`.

It is built from, and loads, these third-party pieces. Their licenses are all compatible with distributing a GPL-3.0 program:

| Component | License | Used for |
| --- | --- | --- |
| [CivetWeb](https://github.com/civetweb/civetweb) | MIT | Web server and WebSockets, compiled into the exe |
| [libssh](https://www.libssh.org/) | LGPL-2.1 or later | SSH client |
| [OpenSSL](https://www.openssl.org/) 3.x | Apache-2.0 | Cryptography behind libssh |
| [zlib](https://zlib.net/) | zlib license | Compression for SSH |
| [xterm.js](https://github.com/xtermjs/xterm.js) and its fit addon | MIT | The terminal in the browser (loaded from a CDN) and in the Android app (bundled) |
| [JetBrains Mono](https://www.jetbrains.com/lp/mono/) | SIL Open Font License 1.1 | The font (loaded from Google Fonts, bundled in the Android app) |
| AndroidX, [OkHttp](https://square.github.io/okhttp/), [ZXing Android Embedded](https://github.com/journeyapps/zxing-android-embedded) | Apache-2.0 | The Android app |

A few practical notes if you share a built `sshonweb.exe`:

- Ship the source (or a link to it) with the exe, since that is what GPL asks for. That also covers the LGPL requirement of letting people rebuild against a different libssh.
- Include the license texts and copyright notices of CivetWeb (MIT), OpenSSL (Apache-2.0) and libssh (LGPL) next to the exe. The MIT and Apache licenses require this.
- libssh is "2.1 or later", which is what makes it combinable with GPL-3.0, but a few of its files are plain LGPL-2.1. Linking libssh dynamically (the DLL build above) sidesteps any argument about that.
- The Android APK bundles xterm.js (MIT), JetBrains Mono (OFL) and Apache-2.0 libraries, so keep their notices with any APK you share.
- This is a summary, not legal advice. If you're distributing commercially, have someone check it.

<p align="center"><img src="logo/sshOverWeb.png" width="120" alt="sshOverWeb logo"></p>

<h1 align="center">sshOverWeb</h1>

<p align="center">A terminal in your browser that talks to your own Windows machine.</p>

Open a web page, paste a link and a key, and you get a proper terminal with tabs: `cmd.exe` in one, PowerShell in another, an SSH session to a Linux box in a third. You can also pull files down to whatever device you're on.

The page itself is just one HTML file, so it can live on GitHub Pages. The part that actually runs your shells is a small C program on your PC.

> [!NOTE]
> Diagram made by `Claude AI`

```
 your browser                      Cloudflare                your PC
┌──────────────────┐  wss://…   ┌──────────────┐        ┌────────────────────┐
│ index.html       │ ─────────► │ cloudflared  │ ─────► │ sshonweb.exe       │
│ (GitHub Pages)   │            │ tunnel       │        │  ├─ cmd / pwsh     │
└──────────────────┘            └──────────────┘        │  ├─ SSH to hosts   │
                                                        │  └─ file downloads │
                                                        └────────────────────┘
```

## What you need

- Windows 10 version 1809 or newer (local shells use ConPTY)
- The server, built from `sshonweb.c` (see [Building](#building) below)
- [`cloudflared`](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/downloads/), only if you want to reach the server from outside your PC

## Building

The server is one C file. It uses [CivetWeb](https://github.com/civetweb/civetweb) for the web server and [libssh](https://www.libssh.org/) for SSH. These steps use [MSYS2](https://www.msys2.org/) (UCRT64).

Install the tools once, from an MSYS2 UCRT64 shell:

```
pacman -S git mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libssh mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-zlib
```

### With make (easiest)

Install `make` too (`pacman -S make`), put the `Makefile`, `icon.rc` and `icon.ico` next to `sshonweb.c`, and run:

```
make
```

It downloads CivetWeb on the first run, embeds the icon and produces `sshonweb.exe`. Use `make clean` to remove the build output, or `make distclean` to also delete the downloaded CivetWeb folder.

### By hand

Or run the steps yourself. Fetch CivetWeb next to the source, embed the icon, and compile everything into one exe:

```
git clone --depth 1 --branch v1.16 https://github.com/civetweb/civetweb
windres icon.rc -O coff -o icon.o
gcc -O2 -o sshonweb.exe sshonweb.c icon.o civetweb/src/civetweb.c -Icivetweb/include -DUSE_WEBSOCKET -DNO_SSL -DNO_CGI -DLIBSSH_STATIC -mconsole -static -lssh -lssl -lcrypto -lz -lws2_32 -lbcrypt -lcrypt32 -liphlpapi -lgdi32 -luser32 -ladvapi32
```

CivetWeb is compiled straight from its source, so there is no separate library to install. `-DNO_SSL` switches off CivetWeb's own HTTPS because the tunnel already provides it. `-DLIBSSH_STATIC` is needed for a static libssh build.

If the linker says it can't find a static `-lssh` or `-lz`, build without `-static` and `-DLIBSSH_STATIC`. Then copy the DLLs the exe needs (check with `ldd sshonweb.exe`) from `ucrt64\bin` next to it.

## Quickest try: everything on one PC

No tunnel, no GitHub. The server can hand out the page itself:

```
sshonweb.exe --local --web index.html
```

Open <http://127.0.0.1:8080>. The server prints a **session key** (64 characters) in its console. Paste it into the page and hit Connect.

If you don't pass `--local`, only SSH sessions are allowed.

## Using it from anywhere

### 1. Put the page on GitHub

Add `index.html` to a repo, then go to **Settings → Pages**, choose "Deploy from a branch", `main`, `/ (root)`. After a few minutes you'll have `https://<you>.github.io/<repo>/`.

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

## Server options

| Option | What it does |
| --- | --- |
| `--port N` | Port to listen on. Default `8080`. |
| `--origin URL` | Allows a web page to connect, e.g. your GitHub Pages address. You can repeat it, up to four times. |
| `--local` | Allows starting local programs (`cmd.exe`, `pwsh.exe`, any path). Off by default. |
| `--download-root DIR` | Turns on file downloads, limited to files inside `DIR`. |
| `--web FILE` | Serves a frontend file at `/`. Default `index.html`. Only needed when you open the page from the server itself. |

## Using the terminal

- **Tabs:** press **+** to open another session. Your link and key are already filled in, so you only choose what to run. Close a tab with its **×** or a middle-click.
- **Local programs:** type a name (`cmd.exe`), a full path (`C:\Program Files\PowerShell\7\pwsh.exe`), or a command with arguments (`cmd.exe /k echo hi`). Use the chips for the common ones.
- **Copy and paste:** select text and press Ctrl+C to copy. With nothing selected, Ctrl+C sends the usual interrupt. Paste with Ctrl+V.
- **Text size:** the **A−** and **A+** buttons.
- **Downloading a file:** press **Download** and type a path relative to your `--download-root`, like `logs/output.txt`. The file is held in browser memory while it downloads, so it suits normal files better than multi-gigabyte ones.

## Be careful with this

Anyone who has the session key and the link can run commands on your PC if you started with `--local`. Treat the key like a password.

- The key is random and new on every start.
- It is sent inside the first message over an encrypted connection (`wss://`), never in a URL, so it doesn't end up in logs or browser history. Downloads send it in a request header.
- SSH passwords go to your server over that same encrypted connection, and your server makes the SSH connection for you.
- Downloads can only reach files inside `--download-root`.
- Quick tunnel links are public while they run. Stop cloudflared when you're done.
- Only password and keyboard-interactive SSH login are supported, not key files.

## When something goes wrong

**"Could not reach the server" in the terminal.** The page can't open the connection. Check that cloudflared is running, that you pasted the link from its latest start, and that `--origin` exactly matches the address the page is hosted on. The message shows the value it expects.

**"Invalid session key".** The key is from an older run of the server. Copy the newest one from the console.

**Local program won't start.** The server needs `--local`. Also check the program name or path.

**Download says it's disabled.** Start the server with `--download-root`.

**cloudflared fails with a 429 when creating the tunnel.** Cloudflare's free quick tunnels are rate limited and have no uptime guarantee. Wait a few minutes, try another network, or use a different tunnel (ngrok, Tailscale Funnel) or a named Cloudflare tunnel. If the browser is on the same PC, skip the tunnel and use the `--web` approach above.

**Session drops after being idle.** The page sends a small keep-alive every 25 seconds, but quick tunnels can still cut connections. Reconnect in a new tab.

## Files

- `logo.svg`: the project logo, the same icon as the page's favicon
- `icon.ico` and `icon.rc`: the logo as a Windows icon, embedded into the exe at build time
- `Makefile`: builds the exe (`make`)
- `index.html`: the whole frontend (xterm.js is loaded from a CDN, the JetBrains Mono font from Google Fonts)
- `sshonweb.c`: the server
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
| [xterm.js](https://github.com/xtermjs/xterm.js) and its fit addon | MIT | The terminal in the browser (loaded from a CDN) |
| [JetBrains Mono](https://www.jetbrains.com/lp/mono/) | SIL Open Font License 1.1 | The font (loaded from Google Fonts) |

A few practical notes if you share a built `sshonweb.exe`:

- Ship the source (or a link to it) with the exe, since that is what GPL asks for. That also covers the LGPL requirement of letting people rebuild against a different libssh.
- Include the license texts and copyright notices of CivetWeb (MIT), OpenSSL (Apache-2.0) and libssh (LGPL) next to the exe. The MIT and Apache licenses require this.
- libssh is "2.1 or later", which is what makes it combinable with GPL-3.0, but a few of its files are plain LGPL-2.1. Linking libssh dynamically (the DLL build above) sidesteps any argument about that.
- This is a summary, not legal advice. If you're distributing commercially, have someone check it.

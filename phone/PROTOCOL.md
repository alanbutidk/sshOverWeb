# sshOverWeb Phone protocol

The phone talks to the same `/ws` endpoint as the web page. After the first
packet(s) everything is identical: binary frames `[0x00|bytes]` for input and
`[0x01|cols16|rows16]` for resize, raw terminal bytes back from the server.

All JSON values are strings (the server's parser only reads `"key":"value"`).

## Server options

    --phone            allow the phone app (Origin app://sshoverweb-phone, no Host pinning)
    --pair             --phone, and print a one-time pairing code at start
    --bind ADDR        listen on ADDR instead of 127.0.0.1 (e.g. 0.0.0.0 for the LAN)
    --devices FILE     where linked phones are stored (default devices.txt)

Console commands while it runs: `p` new pairing code, `l` list linked phones,
`r <id>` revoke one, Enter quits.

Without `--phone` the server rejects the phone's WebSocket (no allowed Origin).

## Connecting with the session key

    {"tok":"<session key>","mode":"local","cmd":"cmd.exe","cols":"80","rows":"24"}

## Link-your-phone

QR / deep link: `sshow://pair?host=<host:port>&code=<one-time code>[&tls=1][&fp=<sha256 hex>]`

`fp` is the SHA-256 fingerprint of the server's self-signed certificate (LAN with
`--tls`). The phone stores it with the address and from then on accepts only that
exact certificate, so the connection is encrypted and cannot be impersonated.
Through cloudflared, nginx or Caddy there is no `fp`; the normal certificate
checks apply.

The code is 8 characters, valid for 2 minutes, usable once, and burned after 5
wrong guesses.

    phone  -> {"pair":"<code>","name":"<device name>","pub":"<base64 SPKI, P-256>"}
    server -> {"dev":"<device id>"}            then closes

The private key lives in the Android Keystore and is never exported.

## Connecting without a key

    phone  -> {"dev":"<device id>"}
    server -> {"nonce":"<hex, 32 bytes>"}
    phone  -> {"sig":"<base64 ECDSA-SHA256 (DER) over the raw nonce bytes>",
               "mode":"local","cmd":"cmd.exe","cols":"80","rows":"24"}

The server checks `sig` against the stored public key, then starts the session.

## Reaching the server

- cloudflared: `https://...trycloudflare.com` (the phone uses wss).
- Your own reverse proxy: see `deploy/nginx.conf` and `deploy/Caddyfile`.
- Same Wi-Fi: `--lan` in the launcher (plain ws://, not encrypted).
- Tailscale: `tailscale serve` proxies to localhost with TLS.

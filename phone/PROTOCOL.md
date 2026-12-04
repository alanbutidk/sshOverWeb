# sshOverWeb Phone protocol

The phone talks to the same `/ws` endpoint as the web page. Everything after the
first packet(s) is identical: binary frames `[0x00|bytes]` for input and
`[0x01|cols16|rows16]` for resize, raw terminal bytes back from the server.

All JSON values are strings (the server's parser only reads `"key":"value"`).

## Connecting today (works with the current server)

Start the server with `--origin app://sshoverweb-phone` and send the same first
packet the web page sends:

    {"tok":"<session key>","mode":"local","cmd":"cmd.exe","cols":"80","rows":"24"}

The phone sends `Origin: app://sshoverweb-phone` because the server rejects a
WebSocket without an allowed Origin. Without `--origin` the server also pins the
Host header to 127.0.0.1, so a phone cannot reach it that way.

## Link-your-phone (needs server work, not implemented yet)

QR / deep link: `sshow://pair?host=<host:port>&code=<one-time code>[&tls=1]`

The server creates the code, shows it as a QR, and accepts it once within about
two minutes.

    phone  -> {"pair":"<code>","name":"<device name>","pub":"<base64 SPKI, P-256>"}
    server -> {"dev":"<device id>"}            then closes

The private key lives in the Android Keystore and is never exported.

## Connecting without a key (needs server work, not implemented yet)

    phone  -> {"dev":"<device id>"}
    server -> {"nonce":"<hex, 32 bytes>"}
    phone  -> {"sig":"<base64 ECDSA-SHA256 (DER) over the raw nonce bytes>",
               "mode":"local","cmd":"cmd.exe","cols":"80","rows":"24"}

The server verifies `sig` with the stored public key, then starts the session.
Revoking a phone deletes its stored public key.

## Server work still to do

- `--bind ADDR` (the server only listens on 127.0.0.1 today). A phone on the
  same Wi-Fi needs a LAN address; Tailscale Serve avoids this by proxying to
  localhost.
- A pair command that prints the QR, device store, and the two handshakes above.
- Transport encryption when not behind TLS (plain `ws://` on a LAN).

/*
 * sshOverWeb - browser terminal: SSH client + local shells (ConPTY) + file
 * download.
 *
 *   browser (xterm.js, hosted anywhere)  --wss-->  cloudflared  -->  this
 * server
 *
 * Usage:
 *   webssh.exe [--port N] [--origin https://you.github.io]... [--local]
 *              [--download-root DIR] [--web index.html]
 *
 *   --origin         extra allowed browser origin (the page that hosts the
 *                    frontend, e.g. GitHub Pages). Repeatable (max 4).
 *   --local          allow starting local programs (cmd.exe, pwsh.exe, any
 * path) in a pseudo-console. OFF by default: it is remote code execution for
 * whoever holds the session key.
 *   --download-root  enable GET /dl?path=... for files below DIR only.
 *   --web            frontend file to serve at / (default: index.html).
 *
 * Requires Windows 10 1809+ (ConPTY), CivetWeb, libssh.
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006 /* Win10 RS5: exposes CreatePseudoConsole */
#endif
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>

#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "civetweb.h"
#include <libssh/libssh.h>

#include "pairing.h"
#include "tls.h"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ws2_32.lib")

#define MAX_AUTH_MSG                                                           \
  4096 /* max size of the first (login) WebSocket message                      \
        */
#define MAX_ORIGINS 4

enum { MODE_SSH = 0, MODE_LOCAL = 1 };

static char RUNTIME_TOKEN[65] = {0};
static int g_port = 8080;
static int g_allow_local = 0;
static const char *g_web_file = "index.html";
static char g_origins[MAX_ORIGINS][128];
static int g_norigins = 0;

/* Phone app support (--phone / --pair). */
#define PHONE_ORIGIN "app://sshoverweb-phone"
static int g_phone = 0;
static char g_bind[64] = "127.0.0.1";
static const char *g_dev_file = "devices.txt";

/* Encrypted listener for phones on the LAN (--tls). */
static int g_tls = 0;
static int g_tls_port = 8443;
static const char *g_cert_file = "server.pem";
static char g_tls_fp[65];

static int g_dl_enabled = 0;
static wchar_t g_dl_root_in[1024];  /* as given, for joining      */
static wchar_t g_dl_root_fin[1024]; /* final path, for the check  */

typedef struct {
  struct mg_connection *ws_conn;
  int mode;
  /* ssh */
  ssh_session session;
  ssh_channel channel;
  CRITICAL_SECTION ssh_lock;
  /* local (ConPTY) */
  HPCON hpc;
  HANDLE in_w, out_r, proc, job;
  /* common */
  volatile LONG active; /* session running and websocket usable */
  volatile LONG stop;   /* reader thread must exit (local mode)  */
  int authed;
  int dev_stage; /* 1 = nonce sent to a phone, waiting for its signature */
  char dev[40];  /* id of the phone that is logging in                   */
  unsigned char nonce[32];
  HANDLE reader_thread;
} client_ctx;

/* ------------------------------------------------------------------ */
/* Token                                                              */
/* ------------------------------------------------------------------ */

static int generate_runtime_token(void) {
  unsigned char raw[32];
  if (BCryptGenRandom(NULL, raw, sizeof(raw),
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return 0;
  for (int i = 0; i < 32; i++)
    snprintf(RUNTIME_TOKEN + (i * 2), 3, "%02x", raw[i]);
  RUNTIME_TOKEN[64] = '\0';
  SecureZeroMemory(raw, sizeof(raw));
  return 1;
}

static int secure_token_match(const char *input, size_t len) {
  if (len != 64)
    return 0;
  unsigned char diff = 0;
  for (size_t i = 0; i < 64; i++)
    diff |= (unsigned char)input[i] ^ (unsigned char)RUNTIME_TOKEN[i];
  return diff == 0;
}

/* ------------------------------------------------------------------ */
/* Minimal JSON string extractor (flat objects of string values only) */
/* ------------------------------------------------------------------ */

static int hex4(const char *p, const char *end, unsigned *out) {
  if (end - p < 4)
    return 0;
  unsigned v = 0;
  for (int i = 0; i < 4; i++) {
    char c = p[i];
    v <<= 4;
    if (c >= '0' && c <= '9')
      v |= (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f')
      v |= (unsigned)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      v |= (unsigned)(c - 'A' + 10);
    else
      return 0;
  }
  *out = v;
  return 1;
}

static size_t put_utf8(char *out, size_t i, size_t sz, unsigned cp) {
  char tmp[4];
  size_t n;
  if (cp < 0x80) {
    tmp[0] = (char)cp;
    n = 1;
  } else if (cp < 0x800) {
    tmp[0] = (char)(0xC0 | (cp >> 6));
    tmp[1] = (char)(0x80 | (cp & 0x3F));
    n = 2;
  } else if (cp < 0x10000) {
    tmp[0] = (char)(0xE0 | (cp >> 12));
    tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    tmp[2] = (char)(0x80 | (cp & 0x3F));
    n = 3;
  } else {
    tmp[0] = (char)(0xF0 | (cp >> 18));
    tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    tmp[3] = (char)(0x80 | (cp & 0x3F));
    n = 4;
  }
  if (i + n + 1 > sz)
    return (size_t)-1;
  memcpy(out + i, tmp, n);
  return i + n;
}

/* Finds  "key":"value"  and decodes value (handles \n, \", \uXXXX, ...). */
static int json_get_str(const char *json, size_t jlen, const char *key,
                        char *out, size_t out_sz) {
  char pattern[32];
  int plen = snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
  if (plen <= 0 || (size_t)plen >= sizeof(pattern) || out_sz == 0)
    return 0;
  const char *end = json + jlen;
  const char *p = json;
  while (p + plen <= end) {
    /* the opening quote must not itself be escaped */
    if (memcmp(p, pattern, (size_t)plen) == 0 && (p == json || p[-1] != '\\')) {
      p += plen;
      size_t i = 0;
      while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
          p++;
          char c = *p++;
          unsigned cp;
          switch (c) {
          case 'n':
            cp = '\n';
            break;
          case 'r':
            cp = '\r';
            break;
          case 't':
            cp = '\t';
            break;
          case 'b':
            cp = '\b';
            break;
          case 'f':
            cp = '\f';
            break;
          case 'u': {
            if (!hex4(p, end, &cp))
              return 0;
            p += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 6 && p[0] == '\\' &&
                p[1] == 'u') {
              unsigned lo;
              if (hex4(p + 2, end, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                p += 6;
              }
            }
            break;
          }
          default:
            cp = (unsigned char)c;
            break; /* \" \\ \/ */
          }
          i = put_utf8(out, i, out_sz, cp);
        } else {
          i = put_utf8(out, i, out_sz, (unsigned char)*p++);
        }
        if (i == (size_t)-1)
          return 0; /* value too long */
      }
      out[i] = '\0';
      return p < end && *p == '"';
    }
    p++;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* HTTP helpers, origin policy                                        */
/* ------------------------------------------------------------------ */

static int log_message_handler(const struct mg_connection *conn,
                               const char *message) {
  (void)conn;
  fprintf(stderr, "[CivetWeb] %s\n", message);
  return 1;
}

static void ws_say(struct mg_connection *conn, const char *msg) {
  mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_BINARY, msg, strlen(msg));
}

static int http_reply(struct mg_connection *conn, int code, const char *reason,
                      const char *body, const char *extra_headers) {
  mg_printf(conn,
            "HTTP/1.1 %d %s\r\n"
            "Content-Type: text/plain; charset=utf-8\r\n"
            "Content-Length: %zu\r\n"
            "%s"
            "Connection: close\r\n\r\n%s",
            code, reason, strlen(body), extra_headers ? extra_headers : "",
            body);
  return 1;
}

/* The page that talks to us must be one we know: localhost, or --origin. */
static int origin_allowed(const char *origin) {
  if (!origin)
    return 0;
  char a[64], b[64];
  snprintf(a, sizeof(a), "http://127.0.0.1:%d", g_port);
  snprintf(b, sizeof(b), "http://localhost:%d", g_port);
  if (strcmp(origin, a) == 0 || strcmp(origin, b) == 0)
    return 1;
  if (g_phone && strcmp(origin, PHONE_ORIGIN) == 0)
    return 1;
  for (int i = 0; i < g_norigins; i++)
    if (strcmp(origin, g_origins[i]) == 0)
      return 1;
  return 0;
}

/* Without --origin we only expect local access, so also pin the Host header
 * (DNS-rebinding defence). Behind a tunnel the Host is the tunnel's name, so
 * the Origin allow-list plus the session key carry the protection instead. */
static int host_ok(const struct mg_connection *conn) {
  if (g_norigins > 0 || g_phone)
    return 1;
  const char *h = mg_get_header(conn, "Host");
  if (!h)
    return 0;
  char a[64], b[64];
  snprintf(a, sizeof(a), "127.0.0.1:%d", g_port);
  snprintf(b, sizeof(b), "localhost:%d", g_port);
  return strcmp(h, a) == 0 || strcmp(h, b) == 0;
}

static int bearer_ok(const struct mg_connection *conn) {
  const char *h = mg_get_header(conn, "Authorization");
  if (!h || strncmp(h, "Bearer ", 7) != 0)
    return 0;
  h += 7;
  return secure_token_match(h, strlen(h));
}

/* ------------------------------------------------------------------ */
/* Frontend + download endpoints                                      */
/* ------------------------------------------------------------------ */

static int index_handler(struct mg_connection *conn) {
  if (!host_ok(conn))
    return http_reply(conn, 403, "Forbidden", "Forbidden", NULL);
  FILE *f = fopen(g_web_file, "rb");
  if (!f)
    return http_reply(conn, 404, "Not Found",
                      "Frontend file not found. Use the hosted frontend, or "
                      "pass --web <index.html>.",
                      NULL);
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = (n > 0 && n < (8L << 20)) ? (char *)malloc((size_t)n) : NULL;
  if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
    free(buf);
    fclose(f);
    return http_reply(conn, 500, "Internal Server Error", "Read error", NULL);
  }
  fclose(f);
  mg_printf(conn,
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html; charset=utf-8\r\n"
            "Cache-Control: no-store\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "X-Frame-Options: DENY\r\n"
            "Referrer-Policy: no-referrer\r\n"
            "Content-Length: %ld\r\n\r\n",
            n);
  mg_write(conn, buf, (size_t)n);
  free(buf);
  return 1;
}

/* GET /dl?path=<relative path>   Authorization: Bearer <session key> */
static int download_handler(struct mg_connection *conn) {
  const struct mg_request_info *ri = mg_get_request_info(conn);
  const char *origin = mg_get_header(conn, "Origin");
  char cors[256] = "";
  if (origin) {
    if (!origin_allowed(origin))
      return http_reply(conn, 403, "Forbidden", "Origin not allowed", NULL);
    snprintf(cors, sizeof(cors),
             "Access-Control-Allow-Origin: %s\r\nVary: Origin\r\n"
             "Access-Control-Expose-Headers: Content-Disposition\r\n",
             origin);
  }
  if (strcmp(ri->request_method, "OPTIONS") == 0) {
    mg_printf(conn,
              "HTTP/1.1 204 No Content\r\n%s"
              "Access-Control-Allow-Methods: GET\r\n"
              "Access-Control-Allow-Headers: Authorization\r\n"
              "Access-Control-Max-Age: 600\r\n"
              "Content-Length: 0\r\nConnection: close\r\n\r\n",
              cors);
    return 1;
  }
  if (strcmp(ri->request_method, "GET") != 0)
    return http_reply(conn, 405, "Method Not Allowed", "GET only", cors);
  if (!bearer_ok(conn)) {
    Sleep(500);
    return http_reply(conn, 401, "Unauthorized", "Invalid session key", cors);
  }
  if (!g_dl_enabled)
    return http_reply(conn, 403, "Forbidden",
                      "Downloads are disabled (start with --download-root DIR)",
                      cors);

  char path[900];
  if (!ri->query_string ||
      mg_get_var(ri->query_string, strlen(ri->query_string), "path", path,
                 sizeof(path)) <= 0)
    return http_reply(conn, 400, "Bad Request", "Missing path", cors);

  /* always relative to the root: no drive letters, no UNC, no leading slash */
  if (strchr(path, ':') || path[0] == '\\' || path[0] == '/')
    return http_reply(conn, 403, "Forbidden", "Path must be relative", cors);

  wchar_t rel[800], full[2048];
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, rel, 800))
    return http_reply(conn, 400, "Bad Request", "Bad path encoding", cors);
  for (wchar_t *c = rel; *c; c++)
    if (*c == L'/')
      *c = L'\\';
  _snwprintf(full, 2048, L"%ls\\%ls", g_dl_root_in, rel);
  full[2047] = 0;

  HANDLE h = CreateFileW(full, GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return http_reply(conn, 404, "Not Found", "File not found", cors);

  /* resolve symlinks / junctions / ".." and require the result to be inside
   * root */
  wchar_t fin[2048];
  DWORD fl = GetFinalPathNameByHandleW(h, fin, 2048,
                                       FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  size_t rl = wcslen(g_dl_root_fin);
  if (GetFileType(h) != FILE_TYPE_DISK || fl == 0 || fl >= 2048 ||
      _wcsnicmp(fin, g_dl_root_fin, rl) != 0 || fin[rl] != L'\\') {
    CloseHandle(h);
    return http_reply(conn, 403, "Forbidden", "Outside the download folder",
                      cors);
  }

  LARGE_INTEGER sz;
  if (!GetFileSizeEx(h, &sz)) {
    CloseHandle(h);
    return http_reply(conn, 500, "Internal Server Error", "Size error", cors);
  }

  /* ASCII-safe suggested filename */
  char fname[128];
  const wchar_t *base = wcsrchr(fin, L'\\');
  base = base ? base + 1 : fin;
  size_t k = 0;
  for (; base[k] && k < sizeof(fname) - 1; k++) {
    wchar_t c = base[k];
    fname[k] = (c < 128 && (iswalnum(c) || c == L'.' || c == L'-' || c == L'_'))
                   ? (char)c
                   : '_';
  }
  fname[k] = 0;

  mg_printf(conn,
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/octet-stream\r\n"
            "Content-Length: %lld\r\n"
            "Content-Disposition: attachment; filename=\"%s\"\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "Cache-Control: no-store\r\n"
            "%sConnection: close\r\n\r\n",
            (long long)sz.QuadPart, fname, cors);

  static const DWORD CHUNK = 64 * 1024;
  char *buf = (char *)malloc(CHUNK);
  if (buf) {
    DWORD got;
    while (ReadFile(h, buf, CHUNK, &got, NULL) && got > 0)
      if (mg_write(conn, buf, got) <= 0)
        break;
    free(buf);
  }
  CloseHandle(h);
  return 1;
}

static int main_handler(struct mg_connection *conn, void *cbdata) {
  (void)cbdata;
  const char *uri = mg_get_request_info(conn)->local_uri;
  if (strcmp(uri, "/dl") == 0)
    return download_handler(conn);
  if (strcmp(uri, "/") == 0)
    return index_handler(conn);
  return http_reply(conn, 404, "Not Found", "Not Found", NULL);
}

/* ------------------------------------------------------------------ */
/* SSH backend                                                        */
/* ------------------------------------------------------------------ */

/* Trust-on-first-use host key check using ~/.ssh/known_hosts. */
static int verify_host_key(struct mg_connection *conn, ssh_session s) {
  char fpbuf[160] = "unknown";
  ssh_key key = NULL;
  unsigned char *hash = NULL;
  size_t hlen = 0;
  if (ssh_get_server_publickey(s, &key) == SSH_OK &&
      ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &hlen) ==
          SSH_OK) {
    char *fp = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hlen);
    if (fp) {
      snprintf(fpbuf, sizeof(fpbuf), "%s", fp);
      ssh_string_free_char(fp);
    }
    ssh_clean_pubkey_hash(&hash);
  }
  if (key)
    ssh_key_free(key);

  char msg[320];
  switch (ssh_session_is_known_server(s)) {
  case SSH_KNOWN_HOSTS_OK:
    return 1;
  case SSH_KNOWN_HOSTS_NOT_FOUND:
  case SSH_KNOWN_HOSTS_UNKNOWN:
    snprintf(msg, sizeof(msg), "New host key, trusting on first use.\r\n%s\r\n",
             fpbuf);
    ws_say(conn, msg);
    if (ssh_session_update_known_hosts(s) != SSH_OK)
      ws_say(conn, "(warning: could not save to known_hosts)\r\n");
    return 1;
  case SSH_KNOWN_HOSTS_CHANGED:
    snprintf(
        msg, sizeof(msg),
        "HOST KEY CHANGED - possible man-in-the-middle. Refusing.\r\n%s\r\n",
        fpbuf);
    ws_say(conn, msg);
    return 0;
  case SSH_KNOWN_HOSTS_OTHER:
    ws_say(conn, "Host key type differs from the one on record. Refusing.\r\n");
    return 0;
  default:
    ws_say(conn, "Host key check failed.\r\n");
    return 0;
  }
}

/* Password auth, falling back to keyboard-interactive (many servers use it). */
static int auth_password(ssh_session s, const char *pass) {
  int rc = ssh_userauth_password(s, NULL, pass);
  if (rc == SSH_AUTH_SUCCESS)
    return 1;
  rc = ssh_userauth_kbdint(s, NULL, NULL);
  for (int round = 0; rc == SSH_AUTH_INFO && round < 5; round++) {
    int n = ssh_userauth_kbdint_getnprompts(s);
    for (int i = 0; i < n; i++)
      ssh_userauth_kbdint_setanswer(s, (unsigned)i, pass);
    rc = ssh_userauth_kbdint(s, NULL, NULL);
  }
  return rc == SSH_AUTH_SUCCESS;
}

static DWORD WINAPI ssh_reader_thread(LPVOID param) {
  client_ctx *ctx = (client_ctx *)param;
  char buf[4096];
  while (InterlockedCompareExchange(&ctx->active, 0, 0)) {
    EnterCriticalSection(&ctx->ssh_lock);
    if (!ctx->channel) {
      LeaveCriticalSection(&ctx->ssh_lock);
      break;
    }
    /* read first, then test EOF, so trailing output is never dropped */
    int n = ssh_channel_read_nonblocking(ctx->channel, buf, sizeof(buf), 0);
    int finished = (n < 0) || (n == 0 && (ssh_channel_is_eof(ctx->channel) ||
                                          !ssh_channel_is_open(ctx->channel)));
    LeaveCriticalSection(&ctx->ssh_lock);

    if (n > 0) {
      if (mg_websocket_write(ctx->ws_conn, MG_WEBSOCKET_OPCODE_BINARY, buf,
                             (size_t)n) <= 0)
        break;
    } else if (finished) {
      break;
    } else {
      Sleep(5);
    }
  }
  /* Still "active" => the remote side ended the session: tell the browser. */
  if (InterlockedExchange(&ctx->active, 0))
    mg_websocket_write(ctx->ws_conn, MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE, "",
                       0);
  return 0;
}

static int start_ssh_session(struct mg_connection *conn, client_ctx *ctx,
                             const char *host, int port, const char *user,
                             char *pass, int cols, int rows) {
  unsigned int uport = (unsigned int)port;
  long timeout_s = 10;

  ctx->session = ssh_new();
  if (!ctx->session)
    return 0;
  ssh_options_set(ctx->session, SSH_OPTIONS_HOST, host);
  ssh_options_set(ctx->session, SSH_OPTIONS_PORT, &uport);
  ssh_options_set(ctx->session, SSH_OPTIONS_USER, user);
  ssh_options_set(ctx->session, SSH_OPTIONS_TIMEOUT, &timeout_s);

  if (ssh_connect(ctx->session) != SSH_OK) {
    char err[300];
    snprintf(err, sizeof(err), "SSH connect failed: %s\r\n",
             ssh_get_error(ctx->session));
    ws_say(conn, err);
    return 0;
  }
  if (!verify_host_key(conn, ctx->session))
    return 0;

  int ok = auth_password(ctx->session, pass);
  SecureZeroMemory(pass, strlen(pass));
  if (!ok) {
    ws_say(conn, "SSH authentication failed.\r\n");
    return 0;
  }

  ctx->channel = ssh_channel_new(ctx->session);
  if (!ctx->channel || ssh_channel_open_session(ctx->channel) != SSH_OK ||
      ssh_channel_request_pty_size(ctx->channel, "xterm-256color", cols,
                                   rows) != SSH_OK ||
      ssh_channel_request_shell(ctx->channel) != SSH_OK) {
    ws_say(conn, "SSH PTY/Shell request failed.\r\n");
    return 0;
  }

  InterlockedExchange(&ctx->active, 1);
  ctx->reader_thread = CreateThread(NULL, 0, ssh_reader_thread, ctx, 0, NULL);
  if (!ctx->reader_thread) {
    InterlockedExchange(&ctx->active, 0);
    return 0;
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* Local backend: any program in a Windows pseudo-console (ConPTY)    */
/* ------------------------------------------------------------------ */

static DWORD WINAPI local_reader_thread(LPVOID param) {
  client_ctx *ctx = (client_ctx *)param;
  char buf[4096];
  int quiet_after_exit = 0;

  while (!InterlockedCompareExchange(&ctx->stop, 0, 0)) {
    DWORD avail = 0, n = 0;
    if (!PeekNamedPipe(ctx->out_r, NULL, 0, NULL, &avail, NULL))
      break;
    if (avail) {
      if (!ReadFile(ctx->out_r, buf, (DWORD)sizeof(buf), &n, NULL) || n == 0)
        break;
      /* keep draining even if the websocket died, so ClosePseudoConsole
       * can never block on a full output pipe */
      if (InterlockedCompareExchange(&ctx->active, 0, 0) &&
          mg_websocket_write(ctx->ws_conn, MG_WEBSOCKET_OPCODE_BINARY, buf,
                             (size_t)n) <= 0)
        InterlockedExchange(&ctx->active, 0);
      quiet_after_exit = 0;
      continue;
    }
    /* ConPTY keeps its output pipe open after the program exits, so watch
     * the process and stop once it is gone and the pipe has gone quiet. */
    if (WaitForSingleObject(ctx->proc, 0) == WAIT_OBJECT_0) {
      if (++quiet_after_exit > 6)
        break;
      Sleep(30);
    } else {
      Sleep(5);
    }
  }
  if (InterlockedExchange(&ctx->active, 0))
    mg_websocket_write(ctx->ws_conn, MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE, "",
                       0);
  return 0;
}

static int start_local_session(struct mg_connection *conn, client_ctx *ctx,
                               const char *cmd, const char *cwd, int cols,
                               int rows) {
  wchar_t tmp[1024], wcmd[1100], wcwd[1024];
  char err[200];

  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cmd, -1, tmp, 1024)) {
    ws_say(conn, "Bad program string.\r\n");
    return 0;
  }
  /* "C:\Program Files\...\pwsh.exe" typed without quotes must not be
   * misparsed by CreateProcess as "C:\Program.exe" - quote it if it is a file
   */
  if (wcschr(tmp, L' ') && tmp[0] != L'"' &&
      GetFileAttributesW(tmp) != INVALID_FILE_ATTRIBUTES)
    _snwprintf(wcmd, 1100, L"\"%ls\"", tmp);
  else
    _snwprintf(wcmd, 1100, L"%ls", tmp);
  wcmd[1099] = 0;

  const wchar_t *pcwd = NULL;
  if (cwd[0]) {
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cwd, -1, wcwd,
                             1024)) {
      ws_say(conn, "Bad start-in folder string.\r\n");
      return 0;
    }
    DWORD at = GetFileAttributesW(wcwd);
    if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) {
      ws_say(conn, "Start-in folder not found.\r\n");
      return 0;
    }
    pcwd = wcwd;
  }

  HANDLE in_r = NULL, out_w = NULL;
  if (!CreatePipe(&in_r, &ctx->in_w, NULL, 0) ||
      !CreatePipe(&ctx->out_r, &out_w, NULL, 0)) {
    ws_say(conn, "CreatePipe failed.\r\n");
    if (in_r)
      CloseHandle(in_r);
    return 0;
  }
  COORD size = {(SHORT)cols, (SHORT)rows};
  HRESULT hr = CreatePseudoConsole(size, in_r, out_w, 0, &ctx->hpc);
  CloseHandle(in_r); /* the pseudo-console holds its own references */
  CloseHandle(out_w);
  if (FAILED(hr)) {
    ctx->hpc = NULL;
    snprintf(
        err, sizeof(err),
        "CreatePseudoConsole failed (0x%08lx). Needs Windows 10 1809+.\r\n",
        (unsigned long)hr);
    ws_say(conn, err);
    return 0;
  }

  STARTUPINFOEXW si;
  ZeroMemory(&si, sizeof(si));
  si.StartupInfo.cb = sizeof(si);
  /* Give the child the pseudo-console, never our own stdio. When this server
   * runs with redirected stdout (for example under the Python launcher), a
   * child that inherits our handles writes its output to that pipe instead of
   * the terminal session. */
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = INVALID_HANDLE_VALUE;
  si.StartupInfo.hStdOutput = INVALID_HANDLE_VALUE;
  si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
  SIZE_T attr_sz = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &attr_sz);
  si.lpAttributeList =
      (PPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, attr_sz);
  if (!si.lpAttributeList ||
      !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_sz) ||
      !UpdateProcThreadAttribute(si.lpAttributeList, 0,
                                 PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, ctx->hpc,
                                 sizeof(HPCON), NULL, NULL)) {
    if (si.lpAttributeList)
      HeapFree(GetProcessHeap(), 0, si.lpAttributeList);
    ws_say(conn, "Could not prepare pseudo-console attributes.\r\n");
    return 0;
  }

  PROCESS_INFORMATION pi;
  ZeroMemory(&pi, sizeof(pi));
  BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, FALSE,
                           EXTENDED_STARTUPINFO_PRESENT |
                               CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                           NULL, pcwd, &si.StartupInfo, &pi);
  DWORD gle = GetLastError();
  DeleteProcThreadAttributeList(si.lpAttributeList);
  HeapFree(GetProcessHeap(), 0, si.lpAttributeList);
  if (!ok) {
    snprintf(err, sizeof(err), "Could not start the program (error %lu).\r\n",
             (unsigned long)gle);
    ws_say(conn, err);
    return 0;
  }
  ctx->proc = pi.hProcess;

  /* Job object: closing the tab kills the whole process tree, not just the
   * shell. */
  ctx->job = CreateJobObjectW(NULL, NULL);
  if (ctx->job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    ZeroMemory(&li, sizeof(li));
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(ctx->job, JobObjectExtendedLimitInformation, &li,
                            sizeof(li));
    AssignProcessToJobObject(ctx->job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  InterlockedExchange(&ctx->active, 1);
  ctx->reader_thread = CreateThread(NULL, 0, local_reader_thread, ctx, 0, NULL);
  if (!ctx->reader_thread) {
    InterlockedExchange(&ctx->active, 0);
    return 0;
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* WebSocket handlers                                                 */
/* ------------------------------------------------------------------ */

/* return 0 = accept the upgrade, non-zero = reject */
static int ws_connect_handler(const struct mg_connection *conn, void *cbdata) {
  (void)cbdata;
  if (!origin_allowed(mg_get_header(conn, "Origin")))
    return 1;
  if (!host_ok(conn))
    return 1;
  return 0;
}

static void ws_ready_handler(struct mg_connection *conn, void *cbdata) {
  (void)cbdata;
  client_ctx *ctx = (client_ctx *)calloc(1, sizeof(client_ctx));
  if (!ctx)
    return;
  InitializeCriticalSection(&ctx->ssh_lock);
  ctx->ws_conn = conn;
  mg_set_user_connection_data(conn, ctx);
}

/* ---- phone app: link-your-phone and key-less login ---- */

static int handle_pair(struct mg_connection *conn, char *data, size_t len,
                       const char *code) {
  char name[64] = {0}, pub[256] = {0}, dev[40] = {0};
  json_get_str(data, len, "name", name, sizeof(name));
  int ok = json_get_str(data, len, "pub", pub, sizeof(pub)) &&
           pairing_try_pair(code, name, pub, dev, sizeof(dev));
  if (!ok) {
    ws_say(conn, "Pairing failed: the code is wrong or expired.\r\n");
    Sleep(1000);
    return 0;
  }
  char reply[96];
  snprintf(reply, sizeof(reply), "{\"dev\":\"%s\"}", dev);
  mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_TEXT, reply, strlen(reply));
  printf("Linked phone %s (%s)\n", dev, name);
  fflush(stdout);
  return 0; /* the phone reconnects with its device key */
}

static int handle_dev_hello(struct mg_connection *conn, client_ctx *ctx,
                            const char *dev) {
  if (!pairing_dev_known(dev) ||
      !pairing_new_nonce(ctx->nonce, sizeof(ctx->nonce))) {
    ws_say(conn, "Unknown phone. Link it again.\r\n");
    Sleep(1000);
    return 0;
  }
  snprintf(ctx->dev, sizeof(ctx->dev), "%s", dev);
  char hex[65], reply[96];
  for (int i = 0; i < 32; i++)
    snprintf(hex + i * 2, 3, "%02x", ctx->nonce[i]);
  snprintf(reply, sizeof(reply), "{\"nonce\":\"%s\"}", hex);
  mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_TEXT, reply, strlen(reply));
  ctx->dev_stage = 1;
  return 1; /* keep the connection: the signature comes next */
}

static int ws_data_handler(struct mg_connection *conn, int bits, char *data,
                           size_t len, void *cbdata) {
  (void)cbdata;
  int op = bits & 0x0F;
  if (op == MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE)
    return 0;
  if (op != MG_WEBSOCKET_OPCODE_TEXT && op != MG_WEBSOCKET_OPCODE_BINARY)
    return 1; /* ping / pong / continuation: ignore, keep the connection */

  client_ctx *ctx = (client_ctx *)mg_get_user_connection_data(conn);
  if (!ctx || len == 0)
    return 0;

  /* ---- first message: login / session request (JSON) ---- */
  if (!ctx->authed) {
    if (len > MAX_AUTH_MSG)
      return 0;
    char tok[128] = {0}, mode[16] = {0}, host[256] = {0}, port_str[16] = {0},
         user[128] = {0}, pass[256] = {0}, cmd[512] = {0}, cwd[512] = {0},
         cols_str[16] = {0}, rows_str[16] = {0};

    int auth_ok = 0;
    if (ctx->dev_stage == 1) {
      char sig[256] = {0};
      auth_ok = g_phone && json_get_str(data, len, "sig", sig, sizeof(sig)) &&
                pairing_verify(ctx->dev, ctx->nonce, sizeof(ctx->nonce), sig);
    } else {
      char pc[32] = {0}, dv[40] = {0};
      if (g_phone && json_get_str(data, len, "pair", pc, sizeof(pc)))
        return handle_pair(conn, data, len, pc);
      if (g_phone && json_get_str(data, len, "dev", dv, sizeof(dv)))
        return handle_dev_hello(conn, ctx, dv);
      auth_ok = json_get_str(data, len, "tok", tok, sizeof(tok)) &&
                secure_token_match(tok, strlen(tok));
    }
    if (!auth_ok) {
      SecureZeroMemory(data, len);
      ws_say(conn, ctx->dev_stage == 1 ? "Phone authentication failed.\r\n"
                                       : "Invalid Session Key.\r\n");
      Sleep(1000); /* slow down brute-force attempts */
      return 0;
    }
    json_get_str(data, len, "mode", mode, sizeof(mode));
    json_get_str(data, len, "cols", cols_str, sizeof(cols_str));
    json_get_str(data, len, "rows", rows_str, sizeof(rows_str));
    int cols = atoi(cols_str);
    int rows = atoi(rows_str);
    if (cols <= 0 || cols > 500)
      cols = 80;
    if (rows <= 0 || rows > 200)
      rows = 24;

    ctx->authed = 1;

    if (strcmp(mode, "local") == 0) {
      if (!g_allow_local) {
        SecureZeroMemory(data, len);
        ws_say(conn, "Local shells are disabled. Start the server with "
                     "--local to enable them.\r\n");
        return 0;
      }
      if (!json_get_str(data, len, "cmd", cmd, sizeof(cmd)) || !cmd[0])
        snprintf(cmd, sizeof(cmd), "cmd.exe");
      json_get_str(data, len, "cwd", cwd, sizeof(cwd));
      SecureZeroMemory(data, len);
      ctx->mode = MODE_LOCAL;
      return start_local_session(conn, ctx, cmd, cwd, cols, rows);
    }

    /* ssh */
    if (!json_get_str(data, len, "host", host, sizeof(host)) ||
        !json_get_str(data, len, "port", port_str, sizeof(port_str)) ||
        !json_get_str(data, len, "usr", user, sizeof(user)) ||
        !json_get_str(data, len, "pw", pass, sizeof(pass)) || !host[0] ||
        !user[0]) {
      SecureZeroMemory(data, len);
      SecureZeroMemory(pass, sizeof(pass));
      ws_say(conn, "Missing or invalid fields.\r\n");
      return 0;
    }
    SecureZeroMemory(data, len); /* the raw frame still holds the password */
    int port = atoi(port_str);
    if (port <= 0 || port > 65535)
      port = 22;
    ctx->mode = MODE_SSH;
    int ok = start_ssh_session(conn, ctx, host, port, user, pass, cols, rows);
    SecureZeroMemory(pass, sizeof(pass));
    return ok;
  }

  /* ---- later messages: [0x00 | bytes] = input, [0x01 | cols16 | rows16] =
   * resize ---- */
  if (!InterlockedCompareExchange(&ctx->active, 0, 0))
    return 0;
  unsigned char msg_type = (unsigned char)data[0];

  if (msg_type == 0x00 && len > 1) {
    if (ctx->mode == MODE_LOCAL) {
      DWORD w = 0;
      if (!WriteFile(ctx->in_w, data + 1, (DWORD)(len - 1), &w, NULL))
        return 0;
    } else {
      EnterCriticalSection(&ctx->ssh_lock);
      int rc = ssh_channel_write(ctx->channel, data + 1, (uint32_t)(len - 1));
      LeaveCriticalSection(&ctx->ssh_lock);
      if (rc < 0)
        return 0;
    }
  } else if (msg_type == 0x01 && len == 5) {
    int cols = ((unsigned char)data[1] << 8) | (unsigned char)data[2];
    int rows = ((unsigned char)data[3] << 8) | (unsigned char)data[4];
    if (cols > 0 && cols <= 500 && rows > 0 && rows <= 200) {
      if (ctx->mode == MODE_LOCAL) {
        COORD sz = {(SHORT)cols, (SHORT)rows};
        if (ctx->hpc)
          ResizePseudoConsole(ctx->hpc, sz);
      } else {
        EnterCriticalSection(&ctx->ssh_lock);
        ssh_channel_change_pty_size(ctx->channel, cols, rows);
        LeaveCriticalSection(&ctx->ssh_lock);
      }
    }
  }
  return 1;
}

static void ws_close_handler(const struct mg_connection *conn, void *cbdata) {
  (void)cbdata;
  client_ctx *ctx = (client_ctx *)mg_get_user_connection_data(conn);
  if (!ctx)
    return;
  InterlockedExchange(&ctx->active, 0);

  if (ctx->mode == MODE_LOCAL) {
    /* reader keeps draining while we tear down, so nothing can block */
    if (ctx->proc)
      TerminateProcess(ctx->proc, 1);
    if (ctx->job) {
      CloseHandle(ctx->job); /* kill-on-close: the whole process tree dies */
      ctx->job = NULL;
    }
    if (ctx->hpc) {
      ClosePseudoConsole(ctx->hpc);
      ctx->hpc = NULL;
    }
  }
  InterlockedExchange(&ctx->stop, 1);

  if (ctx->reader_thread) {
    DWORD w = WaitForSingleObject(ctx->reader_thread, 5000);
    CloseHandle(ctx->reader_thread);
    if (w != WAIT_OBJECT_0)
      return; /* reader is stuck: leak ctx rather than free it under the thread
               */
  }

  if (ctx->in_w)
    CloseHandle(ctx->in_w);
  if (ctx->out_r)
    CloseHandle(ctx->out_r);
  if (ctx->proc)
    CloseHandle(ctx->proc);

  EnterCriticalSection(&ctx->ssh_lock);
  if (ctx->channel) {
    ssh_channel_close(ctx->channel);
    ssh_channel_free(ctx->channel);
    ctx->channel = NULL;
  }
  if (ctx->session) {
    ssh_disconnect(ctx->session);
    ssh_free(ctx->session);
    ctx->session = NULL;
  }
  LeaveCriticalSection(&ctx->ssh_lock);
  DeleteCriticalSection(&ctx->ssh_lock);
  free(ctx);
}

/* ------------------------------------------------------------------ */
/* Startup                                                            */
/* ------------------------------------------------------------------ */

static void usage(const char *exe) {
  fprintf(stderr,
          "Usage: %s [--port N] [--origin https://you.github.io]... [--local]\n"
          "          [--download-root DIR] [--web index.html]\n"
          "          [--bind ADDR] [--phone] [--pair] [--devices FILE]\n"
          "          [--tls] [--tls-port N] [--cert FILE]\n",
          exe);
}

static int add_origin(const char *s) {
  if (g_norigins >= MAX_ORIGINS)
    return 0;
  size_t scheme = strncmp(s, "https://", 8) == 0  ? 8
                  : strncmp(s, "http://", 7) == 0 ? 7
                                                  : 0;
  if (!scheme)
    return 0;
  const char *slash =
      strchr(s + scheme, '/'); /* keep scheme://host[:port] only */
  size_t n = slash ? (size_t)(slash - s) : strlen(s);
  if (n <= scheme || n >= sizeof(g_origins[0]))
    return 0;
  memcpy(g_origins[g_norigins], s, n);
  g_origins[g_norigins][n] = 0;
  g_norigins++;
  return 1;
}

static int set_bind(const char *s) {
  size_t n = strlen(s);
  if (n == 0 || n >= sizeof(g_bind))
    return 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || c == '.' || c == ':' || c == '[' ||
          c == ']' || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
      return 0;
  }
  memcpy(g_bind, s, n + 1);
  return 1;
}

static void print_pair_code(void) {
  char code[16];
  if (!g_phone || !pairing_new_code(code, sizeof(code)))
    printf("Pairing is off. Start the server with --pair.\n");
  else
    printf("PAIR CODE: %s (valid %d s, one use)\n", code, PAIRING_CODE_TTL);
  fflush(stdout);
}

static int init_download_root(const char *dir) {
  wchar_t w[1024];
  if (!MultiByteToWideChar(CP_ACP, 0, dir, -1, w, 1024))
    return 0;
  size_t n = wcslen(w);
  while (n > 3 && (w[n - 1] == L'\\' || w[n - 1] == L'/'))
    w[--n] = 0;
  HANDLE h = CreateFileW(w, GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return 0;
  DWORD r = GetFinalPathNameByHandleW(h, g_dl_root_fin, 1024,
                                      FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  CloseHandle(h);
  if (r == 0 || r >= 1024)
    return 0;
  size_t fl = wcslen(g_dl_root_fin);
  while (fl > 3 && g_dl_root_fin[fl - 1] == L'\\')
    g_dl_root_fin[--fl] = 0;
  wcsncpy(g_dl_root_in, w, 1023);
  g_dl_root_in[1023] = 0;
  g_dl_enabled = 1;
  return 1;
}

int main(int argc, char **argv) {
  const char *dl_root = NULL;
  int want_pair = 0;
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (!strcmp(a, "--port") && i + 1 < argc) {
      g_port = atoi(argv[++i]);
      if (g_port <= 0 || g_port > 65535) {
        usage(argv[0]);
        return 1;
      }
    } else if (!strcmp(a, "--origin") && i + 1 < argc) {
      if (!add_origin(argv[++i])) {
        fprintf(stderr, "Bad --origin (use https://host[:port], max %d)\n",
                MAX_ORIGINS);
        return 1;
      }
    } else if (!strcmp(a, "--local")) {
      g_allow_local = 1;
    } else if (!strcmp(a, "--download-root") && i + 1 < argc) {
      dl_root = argv[++i];
    } else if (!strcmp(a, "--web") && i + 1 < argc) {
      g_web_file = argv[++i];
    } else if (!strcmp(a, "--bind") && i + 1 < argc) {
      if (!set_bind(argv[++i])) {
        fprintf(stderr, "Bad --bind address\n");
        return 1;
      }
    } else if (!strcmp(a, "--phone")) {
      g_phone = 1;
    } else if (!strcmp(a, "--pair")) {
      g_phone = 1;
      want_pair = 1;
    } else if (!strcmp(a, "--devices") && i + 1 < argc) {
      g_dev_file = argv[++i];
    } else if (!strcmp(a, "--tls")) {
      g_tls = 1;
    } else if (!strcmp(a, "--tls-port") && i + 1 < argc) {
      g_tls_port = atoi(argv[++i]);
      if (g_tls_port < 1 || g_tls_port > 65535) {
        fprintf(stderr, "Bad --tls-port\n");
        return 1;
      }
    } else if (!strcmp(a, "--cert") && i + 1 < argc) {
      g_cert_file = argv[++i];
    } else {
      usage(argv[0]);
      return 1;
    }
  }
  if (dl_root && !init_download_root(dl_root)) {
    fprintf(stderr, "ERROR: cannot use download root '%s'\n", dl_root);
    return 1;
  }
  if (!generate_runtime_token()) {
    fprintf(stderr, "ERROR: CSPRNG failed.\n");
    return 1;
  }
  if (g_phone && !pairing_init(g_dev_file)) {
    fprintf(stderr, "ERROR: cannot use the device file '%s'\n", g_dev_file);
    return 1;
  }
  if (!mg_check_feature(MG_FEATURES_WEBSOCKET)) {
    fprintf(stderr, "ERROR: No WS support.\n");
    return 1;
  }

  char listen_addr[160];
  snprintf(listen_addr, sizeof(listen_addr), "%s:%d", g_bind, g_port);
  if (g_tls) {
    if (!mg_check_feature(MG_FEATURES_TLS)) {
      fprintf(stderr,
              "ERROR: this build has no TLS support (see the makefile).\n");
      return 1;
    }
    if (!tls_prepare(g_cert_file, g_tls_fp, sizeof(g_tls_fp))) {
      fprintf(stderr, "ERROR: cannot create or read the certificate '%s'\n",
              g_cert_file);
      return 1;
    }
    size_t n = strlen(listen_addr);
    snprintf(listen_addr + n, sizeof(listen_addr) - n, ",0.0.0.0:%ds",
             g_tls_port);
  }
  const char *options[12];
  int no = 0;
  options[no++] = "listening_ports";
  options[no++] = listen_addr;
  options[no++] = "num_threads";
  options[no++] = "16";
  if (g_tls) {
    options[no++] = "ssl_certificate";
    options[no++] = g_cert_file;
    options[no++] = "ssl_protocol_version";
    options[no++] = "4"; /* TLS 1.2 and newer */
  }
  options[no] = NULL;

  struct mg_callbacks callbacks;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.log_message = log_message_handler;

  ssh_init();
  mg_init_library(MG_FEATURES_WEBSOCKET | (g_tls ? MG_FEATURES_TLS : 0));
  struct mg_context *ctx = mg_start(&callbacks, 0, options);
  if (!ctx) {
    fprintf(stderr, "ERROR: mg_start() failed (port %d in use?).\n", g_port);
    ssh_finalize();
    return 1;
  }
  mg_set_request_handler(ctx, "/", main_handler, NULL);
  mg_set_websocket_handler(ctx, "/ws", ws_connect_handler, ws_ready_handler,
                           ws_data_handler, ws_close_handler, NULL);

  printf("SSHOnWeb listening on http://%s:%d\n", g_bind, g_port);
  if (strcmp(g_bind, "127.0.0.1") != 0 && strcmp(g_bind, "[::1]") != 0)
    printf("WARNING: reachable from your network. Traffic is NOT encrypted "
           "unless nginx, cloudflared or a VPN adds TLS in front.\n");
  if (g_tls) {
    printf("TLS          : listening on 0.0.0.0:%d (self-signed, %s)\n",
           g_tls_port, g_cert_file);
    printf("TLS FINGERPRINT: %s\n", g_tls_fp);
  }
  printf("Phone app    : %s\n", g_phone ? "ENABLED (--phone)" : "off");
  printf("Local shells : %s\n", g_allow_local ? "ENABLED (--local)" : "off");
  printf("Downloads    : %s\n", g_dl_enabled ? dl_root : "off");
  for (int i = 0; i < g_norigins; i++)
    printf("Allowed origin: %s\n", g_origins[i]);
  printf("\nTunnel it with:  cloudflared tunnel --url http://127.0.0.1:%d\n",
         g_port);
  printf("Paste the https://....trycloudflare.com link into the frontend.\n");
  printf("\nSSHOverWeb Token (DO NOT SHARE WITH ANYONE!):\n%s\n",
         RUNTIME_TOKEN);
  printf("\nPress Enter to quit.%s\n",
         g_phone ? "  p = new pairing code, l = list phones, r <id> = revoke."
                 : "");
  if (want_pair)
    print_pair_code();
  fflush(stdout);
  char line[160];
  while (fgets(line, sizeof(line), stdin)) {
    if (line[0] == 'p' || line[0] == 'P') {
      print_pair_code();
    } else if (g_phone && (line[0] == 'l' || line[0] == 'L')) {
      pairing_list(stdout);
      fflush(stdout);
    } else if (g_phone && (line[0] == 'r' || line[0] == 'R') &&
               line[1] == ' ') {
      char *id = line + 2;
      id[strcspn(id, "\r\n ")] = 0;
      printf(pairing_revoke(id) ? "Revoked %s\n" : "No such phone: %s\n", id);
      fflush(stdout);
    } else if (line[0] == '\r' || line[0] == '\n' || line[0] == 'q' ||
               line[0] == 'Q') {
      break;
    }
  }

  SecureZeroMemory(RUNTIME_TOKEN, sizeof(RUNTIME_TOKEN));
  mg_stop(ctx);
  mg_exit_library();
  ssh_finalize();
  return 0;
}

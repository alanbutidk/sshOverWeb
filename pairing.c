/* pairing.c - one-time pairing codes and per-device P-256 login. */
#include "pairing.h"

#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_DEVICES 32
#define ID_LEN 16
#define NAME_LEN 48
#define PUB_LEN 200
#define MAX_CODE_TRIES 5

typedef struct {
  char id[ID_LEN + 1];
  char name[NAME_LEN];
  char pub[PUB_LEN];
} device_t;

static device_t g_dev[MAX_DEVICES];
static int g_ndev = 0;
static char g_path[512] = "devices.txt";
static char g_code[PAIRING_CODE_LEN + 1];
static time_t g_code_exp = 0;
static int g_code_tries = 0;

/* Tiny spin lock: sections are short and portable across gcc targets. */
static volatile int g_spin = 0;
static void lock(void) {
  while (__sync_lock_test_and_set(&g_spin, 1)) {
  }
}
static void unlock(void) { __sync_lock_release(&g_spin); }

/* ------------------------------------------------------------ base64 */

static int b64val(int c) {
  if (c >= 'A' && c <= 'Z')
    return c - 'A';
  if (c >= 'a' && c <= 'z')
    return c - 'a' + 26;
  if (c >= '0' && c <= '9')
    return c - '0' + 52;
  if (c == '+')
    return 62;
  if (c == '/')
    return 63;
  return -1;
}

static int b64_decode(const char *in, unsigned char *out, size_t cap,
                      size_t *outlen) {
  size_t n = strlen(in), o = 0;
  if (n == 0 || n % 4 != 0)
    return 0;
  for (size_t i = 0; i < n; i += 4) {
    int v[4], pad = 0;
    for (int k = 0; k < 4; k++) {
      char c = in[i + k];
      if (c == '=') {
        if (i + 4 != n || k < 2)
          return 0;
        v[k] = 0;
        pad++;
      } else {
        if (pad || (v[k] = b64val((unsigned char)c)) < 0)
          return 0;
      }
    }
    unsigned long w = ((unsigned long)v[0] << 18) | ((unsigned long)v[1] << 12) |
                      ((unsigned long)v[2] << 6) | (unsigned long)v[3];
    if (o + (size_t)(3 - pad) > cap)
      return 0;
    out[o++] = (unsigned char)(w >> 16);
    if (pad < 2)
      out[o++] = (unsigned char)(w >> 8);
    if (pad < 1)
      out[o++] = (unsigned char)w;
  }
  *outlen = o;
  return 1;
}

/* ------------------------------------------------------------ keys */

static EVP_PKEY *parse_pub(const char *b64) {
  unsigned char der[160];
  size_t n = 0;
  if (!b64_decode(b64, der, sizeof(der), &n))
    return NULL;
  const unsigned char *p = der;
  EVP_PKEY *k = d2i_PUBKEY(NULL, &p, (long)n);
  if (!k)
    return NULL;
  if ((size_t)(p - der) != n || EVP_PKEY_base_id(k) != EVP_PKEY_EC) {
    EVP_PKEY_free(k);
    return NULL;
  }
  const EC_KEY *ec = EVP_PKEY_get0_EC_KEY(k);
  const EC_GROUP *g = ec ? EC_KEY_get0_group(ec) : NULL;
  if (!g || EC_GROUP_get_curve_name(g) != NID_X9_62_prime256v1) {
    EVP_PKEY_free(k);
    return NULL;
  }
  return k;
}

/* ------------------------------------------------------------ store */

static void clean(char *dst, size_t sz, const char *src) {
  size_t i = 0;
  for (; src[i] && i + 1 < sz; i++)
    dst[i] = ((unsigned char)src[i] < 32 || src[i] == 127) ? '_' : src[i];
  dst[i] = 0;
}

static int save_locked(void) {
  FILE *f = fopen(g_path, "w");
  if (!f)
    return 0;
  for (int i = 0; i < g_ndev; i++)
    fprintf(f, "%s\t%s\t%s\n", g_dev[i].id, g_dev[i].name, g_dev[i].pub);
  return fclose(f) == 0;
}

int pairing_init(const char *store_path) {
  if (store_path && strlen(store_path) < sizeof(g_path))
    strcpy(g_path, store_path);
  lock();
  g_ndev = 0;
  FILE *f = fopen(g_path, "r");
  if (f) {
    char line[512];
    while (g_ndev < MAX_DEVICES && fgets(line, sizeof(line), f)) {
      line[strcspn(line, "\r\n")] = 0;
      char *t1 = strchr(line, '\t');
      char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
      if (!t1 || !t2)
        continue;
      *t1 = 0;
      *t2 = 0;
      if (strlen(line) > ID_LEN || strlen(t2 + 1) >= PUB_LEN)
        continue;
      device_t *d = &g_dev[g_ndev++];
      strcpy(d->id, line);
      clean(d->name, sizeof(d->name), t1 + 1);
      strcpy(d->pub, t2 + 1);
    }
    fclose(f);
  }
  unlock();
  return 1;
}

/* ------------------------------------------------------------ pairing */

int pairing_new_code(char *out, size_t sz) {
  static const char alpha[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; /* 32 */
  unsigned char r[PAIRING_CODE_LEN];
  if (sz <= PAIRING_CODE_LEN || RAND_bytes(r, sizeof(r)) != 1)
    return 0;
  lock();
  for (int i = 0; i < PAIRING_CODE_LEN; i++)
    g_code[i] = alpha[r[i] & 31];
  g_code[PAIRING_CODE_LEN] = 0;
  g_code_exp = time(NULL) + PAIRING_CODE_TTL;
  g_code_tries = 0;
  memcpy(out, g_code, PAIRING_CODE_LEN + 1);
  unlock();
  return 1;
}

int pairing_try_pair(const char *code, const char *name, const char *pub_b64,
                     char *dev_out, size_t dev_sz) {
  if (!code || !pub_b64 || dev_sz <= ID_LEN)
    return 0;
  char in[PAIRING_CODE_LEN + 1] = {0};
  size_t n = strlen(code);
  if (n != PAIRING_CODE_LEN)
    return 0;
  for (size_t i = 0; i < n; i++)
    in[i] = (code[i] >= 'a' && code[i] <= 'z') ? (char)(code[i] - 32) : code[i];

  EVP_PKEY *k = parse_pub(pub_b64);
  if (!k || strlen(pub_b64) >= PUB_LEN) {
    if (k)
      EVP_PKEY_free(k);
    return 0;
  }
  EVP_PKEY_free(k);

  unsigned char idraw[ID_LEN / 2];
  if (RAND_bytes(idraw, sizeof(idraw)) != 1)
    return 0;

  int ok = 0;
  lock();
  if (g_code_exp > time(NULL) && g_code_tries < MAX_CODE_TRIES &&
      g_ndev < MAX_DEVICES) {
    unsigned char diff = 0;
    for (int i = 0; i < PAIRING_CODE_LEN; i++)
      diff |= (unsigned char)in[i] ^ (unsigned char)g_code[i];
    if (diff == 0) {
      device_t *d = &g_dev[g_ndev];
      for (int i = 0; i < ID_LEN / 2; i++)
        snprintf(d->id + i * 2, 3, "%02x", idraw[i]);
      clean(d->name, sizeof(d->name), name ? name : "phone");
      strcpy(d->pub, pub_b64);
      g_ndev++;
      if (save_locked()) {
        strcpy(dev_out, d->id);
        g_code_exp = 0; /* one use */
        ok = 1;
      } else {
        g_ndev--;
      }
    } else if (++g_code_tries >= MAX_CODE_TRIES) {
      g_code_exp = 0; /* too many wrong guesses: burn the code */
    }
  }
  unlock();
  return ok;
}

/* ------------------------------------------------------------ login */

int pairing_dev_known(const char *dev) {
  int found = 0;
  lock();
  for (int i = 0; i < g_ndev; i++)
    if (strcmp(g_dev[i].id, dev) == 0)
      found = 1;
  unlock();
  return found;
}

int pairing_new_nonce(unsigned char *out, size_t n) {
  return RAND_bytes(out, (int)n) == 1;
}

int pairing_verify(const char *dev, const unsigned char *nonce, size_t nlen,
                   const char *sig_b64) {
  char pub[PUB_LEN] = {0};
  int have = 0;
  lock();
  for (int i = 0; i < g_ndev; i++)
    if (strcmp(g_dev[i].id, dev) == 0) {
      strcpy(pub, g_dev[i].pub);
      have = 1;
    }
  unlock();
  if (!have)
    return 0;

  unsigned char sig[128];
  size_t slen = 0;
  if (!b64_decode(sig_b64, sig, sizeof(sig), &slen))
    return 0;
  EVP_PKEY *k = parse_pub(pub);
  if (!k)
    return 0;
  EVP_MD_CTX *c = EVP_MD_CTX_new();
  int ok = c && EVP_DigestVerifyInit(c, NULL, EVP_sha256(), NULL, k) == 1 &&
           EVP_DigestVerify(c, sig, slen, nonce, nlen) == 1;
  if (c)
    EVP_MD_CTX_free(c);
  EVP_PKEY_free(k);
  return ok;
}

/* ------------------------------------------------------------ admin */

int pairing_revoke(const char *dev) {
  int ok = 0;
  lock();
  for (int i = 0; i < g_ndev; i++)
    if (strcmp(g_dev[i].id, dev) == 0) {
      memmove(&g_dev[i], &g_dev[i + 1], (size_t)(g_ndev - i - 1) * sizeof(device_t));
      g_ndev--;
      ok = save_locked();
      break;
    }
  unlock();
  return ok;
}

void pairing_list(FILE *f) {
  lock();
  if (g_ndev == 0)
    fprintf(f, "No linked phones.\n");
  for (int i = 0; i < g_ndev; i++)
    fprintf(f, "%s  %s\n", g_dev[i].id, g_dev[i].name);
  unlock();
}

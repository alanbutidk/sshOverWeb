/* tls.c - self-signed certificate for the encrypted LAN listener. */
#include "tls.h"

#include <openssl/asn1.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define CERT_DAYS 3650L

static int fp_of(X509 *x, char *out, size_t sz) {
  unsigned char md[EVP_MAX_MD_SIZE];
  unsigned int n = 0;
  if (sz < 65 || !X509_digest(x, EVP_sha256(), md, &n) || n != 32)
    return 0;
  for (unsigned i = 0; i < n; i++)
    snprintf(out + i * 2, 3, "%02x", md[i]);
  return 1;
}

/* Reuse an existing file when it holds a certificate that has not expired and
 * its key, so the fingerprint phones pinned stays the same between runs. */
static int load_existing(const char *path, char *fp, size_t sz) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return 0;
  X509 *x = PEM_read_X509(f, NULL, NULL, NULL);
  rewind(f);
  EVP_PKEY *k = PEM_read_PrivateKey(f, NULL, NULL, NULL);
  fclose(f);
  int ok = x && k && X509_cmp_current_time(X509_get0_notAfter(x)) > 0 &&
           fp_of(x, fp, sz);
  if (x)
    X509_free(x);
  if (k)
    EVP_PKEY_free(k);
  return ok;
}

static int generate(const char *path, char *fp, size_t sz) {
  int ok = 0;
  EVP_PKEY *pkey = NULL;
  EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
  X509 *x = NULL;
  BIGNUM *bn = NULL;
  FILE *f = NULL;

  if (!c || EVP_PKEY_keygen_init(c) <= 0 ||
      EVP_PKEY_CTX_set_ec_paramgen_curve_nid(c, NID_X9_62_prime256v1) <= 0 ||
      EVP_PKEY_keygen(c, &pkey) <= 0)
    goto done;

  x = X509_new();
  unsigned char sn[16];
  if (!x || RAND_bytes(sn, sizeof(sn)) != 1)
    goto done;
  sn[0] &= 0x7f; /* positive serial */
  bn = BN_bin2bn(sn, sizeof(sn), NULL);
  if (!bn || !BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x)))
    goto done;

  X509_set_version(x, 2);
  X509_gmtime_adj(X509_getm_notBefore(x), -86400L);
  X509_gmtime_adj(X509_getm_notAfter(x), CERT_DAYS * 86400L);
  X509_NAME *nm = X509_get_subject_name(x);
  if (!X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC,
                                  (const unsigned char *)"sshOverWeb", -1, -1,
                                  0) ||
      !X509_set_issuer_name(x, nm) || !X509_set_pubkey(x, pkey) ||
      !X509_sign(x, pkey, EVP_sha256()))
    goto done;

  f = fopen(path, "wb");
  if (!f)
    goto done;
#ifndef _WIN32
  chmod(path, 0600); /* it holds the private key */
#endif
  if (!PEM_write_X509(f, x) ||
      !PEM_write_PrivateKey(f, pkey, NULL, NULL, 0, NULL, NULL))
    goto done;
  ok = fp_of(x, fp, sz);

done:
  if (f && fclose(f) != 0)
    ok = 0;
  if (bn)
    BN_free(bn);
  if (x)
    X509_free(x);
  if (pkey)
    EVP_PKEY_free(pkey);
  if (c)
    EVP_PKEY_CTX_free(c);
  return ok;
}

int tls_prepare(const char *pem_path, char *fp_hex, size_t fp_sz) {
  if (load_existing(pem_path, fp_hex, fp_sz))
    return 1;
  return generate(pem_path, fp_hex, fp_sz);
}

/* pairing.h - one-time pairing codes and per-device login for the phone app. */
#ifndef PAIRING_H
#define PAIRING_H

#include <stddef.h>
#include <stdio.h>

#define PAIRING_CODE_LEN 8
#define PAIRING_CODE_TTL 120 /* seconds a pairing code stays valid */

/* Load (or start) the device store. Returns 1 on success. */
int pairing_init(const char *store_path);

/* Make a new one-time code, replacing any older one. */
int pairing_new_code(char *out, size_t sz);

/* Consume a code and store the phone's public key (base64 X.509 SPKI, P-256).
 * On success writes the new device id to dev_out. */
int pairing_try_pair(const char *code, const char *name, const char *pub_b64,
                     char *dev_out, size_t dev_sz);

int pairing_dev_known(const char *dev);
int pairing_new_nonce(unsigned char *out, size_t n);

/* Check an ECDSA-SHA256 signature (DER, base64) over nonce for a device. */
int pairing_verify(const char *dev, const unsigned char *nonce, size_t nlen,
                   const char *sig_b64);

int pairing_revoke(const char *dev);
void pairing_list(FILE *f);

#endif

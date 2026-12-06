/* tls.h - self-signed certificate for the encrypted LAN listener. */
#ifndef TLS_H
#define TLS_H

#include <stddef.h>

/* Make (or reuse) a self-signed P-256 certificate and its key in one PEM file.
 * fp_hex receives the SHA-256 fingerprint of the certificate (64 hex chars).
 * The phone pins this fingerprint, which it learns from the pairing QR code.
 * Returns 1 on success. */
int tls_prepare(const char *pem_path, char *fp_hex, size_t fp_sz);

#endif

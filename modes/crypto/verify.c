#include <openssl/evp.h>
#include <stdint.h>
#include <stddef.h>
#include "../profset.h"

/* Ed25519 through OpenSSL 3 (EVP, one-shot). 0 only when the signature is valid. */
int qcel_ed25519_verify(const uint8_t pub[32], const uint8_t *msg, size_t n, const uint8_t sig[64])
{
    EVP_PKEY *key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, 32);
    EVP_MD_CTX *ctx;
    int ok = 0;

    if (!key) return -1;
    ctx = EVP_MD_CTX_new();
    if (ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, key) == 1 && EVP_DigestVerify(ctx, sig, 64, msg, n) == 1) ok = 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok ? 0 : -1;
}

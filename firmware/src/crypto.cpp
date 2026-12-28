#include "crypto.h"

#include <mbedtls/gcm.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

#include "pubkey.h"

namespace companion {

Sha256::Sha256() : ctx_(new mbedtls_sha256_context) {
  auto* c = static_cast<mbedtls_sha256_context*>(ctx_);
  mbedtls_sha256_init(c);
  mbedtls_sha256_starts(c, 0);
}

Sha256::~Sha256() {
  auto* c = static_cast<mbedtls_sha256_context*>(ctx_);
  mbedtls_sha256_free(c);
  delete c;
}

void Sha256::update(const void* data, size_t n) {
  mbedtls_sha256_update(static_cast<mbedtls_sha256_context*>(ctx_), static_cast<const uint8_t*>(data), n);
}

void Sha256::finish(uint8_t out[32]) { mbedtls_sha256_finish(static_cast<mbedtls_sha256_context*>(ctx_), out); }

bool verifySignature(const uint8_t hash[32], const uint8_t* sig, size_t sigLen) {
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  const bool ok = mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const uint8_t*>(kSigningPublicKey),
                                              sizeof kSigningPublicKey) == 0 &&
                  mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, 32, sig, sigLen) == 0;
  mbedtls_pk_free(&pk);
  return ok;
}

bool aesGcmOpen(const uint8_t key[32], const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in,
                size_t n, const uint8_t tag[16], uint8_t* out) {
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
                  mbedtls_gcm_auth_decrypt(&gcm, n, nonce, 12, aad, aadLen, tag, 16, in, out) == 0;
  mbedtls_gcm_free(&gcm);
  return ok;
}

}  // namespace companion

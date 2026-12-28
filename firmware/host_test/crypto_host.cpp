// crypto.h for this computer, on the system libcrypto (declared by hand so the
// test does not need the OpenSSL headers).
#include <cstring>
#include "crypto.h"
#include "pubkey.h"

extern "C" {
typedef struct evp_md_ctx_st EVP_MD_CTX;
EVP_MD_CTX* EVP_MD_CTX_new();
void EVP_MD_CTX_free(EVP_MD_CTX*);
const void* EVP_sha256();
int EVP_DigestInit_ex(EVP_MD_CTX*, const void*, void*);
int EVP_DigestUpdate(EVP_MD_CTX*, const void*, size_t);
int EVP_DigestFinal_ex(EVP_MD_CTX*, unsigned char*, unsigned int*);
void* BIO_new_mem_buf(const void*, int);
int BIO_free(void*);
void* PEM_read_bio_PUBKEY(void*, void*, void*, void*);
void EVP_PKEY_free(void*);
void* EVP_PKEY_CTX_new(void*, void*);
void EVP_PKEY_CTX_free(void*);
int EVP_PKEY_verify_init(void*);
int EVP_PKEY_verify(void*, const unsigned char*, size_t, const unsigned char*, size_t);
void* EVP_CIPHER_CTX_new();
void EVP_CIPHER_CTX_free(void*);
const void* EVP_aes_256_gcm();
int EVP_DecryptInit_ex(void*, const void*, void*, const unsigned char*, const unsigned char*);
int EVP_DecryptUpdate(void*, unsigned char*, int*, const unsigned char*, int);
int EVP_DecryptFinal_ex(void*, unsigned char*, int*);
int EVP_CIPHER_CTX_ctrl(void*, int, int, void*);
}

namespace companion {

Sha256::Sha256() : ctx_(EVP_MD_CTX_new()) { EVP_DigestInit_ex(static_cast<EVP_MD_CTX*>(ctx_), EVP_sha256(), nullptr); }
Sha256::~Sha256() { EVP_MD_CTX_free(static_cast<EVP_MD_CTX*>(ctx_)); }
void Sha256::update(const void* d, size_t n) { EVP_DigestUpdate(static_cast<EVP_MD_CTX*>(ctx_), d, n); }
void Sha256::finish(uint8_t out[32]) { EVP_DigestFinal_ex(static_cast<EVP_MD_CTX*>(ctx_), out, nullptr); }

bool verifySignature(const uint8_t hash[32], const uint8_t* sig, size_t sigLen) {
  void* bio = BIO_new_mem_buf(kSigningPublicKey, -1);
  void* key = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
  void* ctx = EVP_PKEY_CTX_new(key, nullptr);
  const bool ok = EVP_PKEY_verify_init(ctx) == 1 && EVP_PKEY_verify(ctx, sig, sigLen, hash, 32) == 1;
  EVP_PKEY_CTX_free(ctx);
  EVP_PKEY_free(key);
  BIO_free(bio);
  return ok;
}

bool aesGcmOpen(const uint8_t key[32], const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in,
                size_t n, const uint8_t tag[16], uint8_t* out) {
  void* ctx = EVP_CIPHER_CTX_new();
  int len = 0, last = 0;
  uint8_t copy[16];
  memcpy(copy, tag, 16);
  const bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, key, nonce) == 1 &&
                  EVP_DecryptUpdate(ctx, nullptr, &len, aad, static_cast<int>(aadLen)) == 1 &&
                  EVP_DecryptUpdate(ctx, out, &len, in, static_cast<int>(n)) == 1 &&
                  EVP_CIPHER_CTX_ctrl(ctx, 0x11 /* set tag */, 16, copy) == 1 && EVP_DecryptFinal_ex(ctx, out + len, &last) == 1;
  EVP_CIPHER_CTX_free(ctx);
  return ok;
}

}  // namespace companion

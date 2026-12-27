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

}  // namespace companion

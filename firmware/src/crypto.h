// SHA-256 and the publisher's signature check (ECDSA P-256).
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

class Sha256 {
 public:
  Sha256();
  ~Sha256();
  void update(const void* data, size_t n);
  void finish(uint8_t out[32]);

 private:
  void* ctx_;
};

// True if `sig` (DER) is the publisher's signature of `hash`.
bool verifySignature(const uint8_t hash[32], const uint8_t* sig, size_t sigLen);

}  // namespace companion

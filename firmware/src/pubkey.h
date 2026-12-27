// Verifies .xte bundles and firmware images. The private key is only on the store server.
#pragma once

namespace companion {
constexpr char kSigningPublicKey[] = R"KEY(-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE49rbffJhkWl35AW0obivlTh5Oomb
WISP8MvBkjxrDb75TjnlDrp06+IJELO2WtU+M9tnvhXOPteoysNFrIZQBQ==
-----END PUBLIC KEY-----
)KEY";
}  // namespace companion

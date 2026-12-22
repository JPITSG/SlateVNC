#include "auth.hpp"
#include <stdexcept>
#include <mbedtls/des.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <fstream>
#endif

namespace slate {
Password::~Password() {
    volatile Byte* p = value.data();
    for (size_t i = 0; i < value.size(); ++i)
        p[i] = 0;
}
bool Password::valid() const {
    return std::all_of(value.begin(), value.end(), [](Byte c) { return c >= 32 && c < 127; });
}
void randomize(std::span<Byte> out) {
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, out.data(), ULONG(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
#else
    if (!std::ifstream("/dev/urandom", std::ios::binary)
             .read(reinterpret_cast<char*>(out.data()), out.size()))
#endif
        throw std::runtime_error("Random number generator unavailable");
}
Block challenge() {
    Block out;
    randomize(out);
    return out;
}

Block response(const Block& nonce, const Password& secret) {
    // VNC Auth transmits a DES challenge with reversed bit order in each key byte.
    Password key;
    for (size_t i = 0; i < 8; ++i) {
        unsigned b = secret.value[i], r = 0;
        for (int n = 0; n < 8; ++n) {
            r = (r << 1) | (b & 1);
            b >>= 1;
        }
        key.value[i] = Byte(r);
    }
    Block out{};
    mbedtls_des_context context;
    mbedtls_des_init(&context);
    bool ok = mbedtls_des_setkey_enc(&context, key.value.data()) == 0 &&
              mbedtls_des_crypt_ecb(&context, nonce.data(), out.data()) == 0 &&
              mbedtls_des_crypt_ecb(&context, nonce.data() + 8, out.data() + 8) == 0;
    mbedtls_des_free(&context);
    if (!ok) throw std::runtime_error("VNC authentication unavailable");
    return out;
}
bool matches(const Block& a, const Block& b) {
    volatile unsigned diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff = diff | unsigned(a[i] ^ b[i]);
    return diff == 0;
}
} // namespace slate

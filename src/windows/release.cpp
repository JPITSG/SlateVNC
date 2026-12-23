#include "update.hpp"
#include "../../updater/public_key.hpp"
#include <bcrypt.h>
#include <cstring>

namespace slate::update {
namespace {
using Digest = std::array<std::uint8_t, 32>;
struct Provider {
    BCRYPT_ALG_HANDLE handle{};
    explicit Provider(LPCWSTR algorithm) {
        if (BCryptOpenAlgorithmProvider(&handle, algorithm, nullptr, 0) != 0) handle = nullptr;
    }
    ~Provider() {
        if (handle) BCryptCloseAlgorithmProvider(handle, 0);
    }
};

bool sha256(Buffer data, Digest& digest) {
    Provider sha(BCRYPT_SHA256_ALGORITHM);
    BCRYPT_HASH_HANDLE hash{};
    if (!sha.handle || BCryptCreateHash(sha.handle, &hash, nullptr, 0, nullptr, 0, 0) != 0) return false;
    bool ok = BCryptHashData(hash, const_cast<PUCHAR>(data.data()), ULONG(data.size()), 0) == 0 &&
              BCryptFinishHash(hash, digest.data(), ULONG(digest.size()), 0) == 0;
    BCryptDestroyHash(hash);
    return ok;
}

// CNG expects a native header followed by big-endian exponent and modulus.
bool signedRecord(Buffer record, Buffer signature) {
    static_assert(sizeof(modulus) == 256);
    struct {
        BCRYPT_RSAKEY_BLOB header;
        BYTE exponent[3], n[256];
    } blob{{BCRYPT_RSAPUBLIC_MAGIC, 2048, 3, 256, 0, 0}, {1, 0, 1}, {}};
    std::memcpy(blob.n, modulus, sizeof(modulus));
    Provider rsa(BCRYPT_RSA_ALGORITHM);
    Digest digest;
    BCRYPT_KEY_HANDLE key{};
    if (!rsa.handle || !sha256(record, digest) ||
        BCryptImportKeyPair(rsa.handle, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, reinterpret_cast<PUCHAR>(&blob),
                            sizeof(blob.header) + 3 + sizeof(modulus), 0) != 0)
        return false;
    BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
    auto result = BCryptVerifySignature(key, &padding, digest.data(), ULONG(digest.size()),
                                        const_cast<PUCHAR>(signature.data()), ULONG(signature.size()),
                                        BCRYPT_PAD_PKCS1);
    BCryptDestroyKey(key);
    return result == 0;
}
} // namespace

bool readRelease(Buffer ticket, Release& release) {
    // The signed 64-byte record uses little-endian integers, as does Windows x64.
    if (ticket.size() != ticketSize || std::memcmp(ticket.data(), "SLATE01", 8) ||
        !signedRecord(ticket.first(64), ticket.subspan(64)))
        return false;
    Release r{};
    static_assert(sizeof(Version) == 6);
    std::memcpy(&r.version, ticket.data() + 8, 6);
    std::memcpy(&r.size, ticket.data() + 16, 4);
    std::memcpy(r.digest.data(), ticket.data() + 32, r.digest.size());
    if (r.size < 64 || r.size > 100 * 1024 * 1024) return false;
    release = r;
    return true;
}

bool verifyImage(const Release& release, Buffer image) {
    if (image.size() != release.size || image.size() < 64 || std::memcmp(image.data(), "MZ", 2)) return false;
    std::uint32_t pe;
    std::memcpy(&pe, image.data() + 60, 4);
    if (pe > image.size() - 6 || std::memcmp(image.data() + pe, "PE\0\0\x64\x86", 6)) return false;
    Digest digest;
    return sha256(image, digest) && digest == release.digest;
}

bool verifyPackage(Buffer data, Release& release) {
    return data.size() >= ticketSize && readRelease(data.first(ticketSize), release) &&
           release.version >= current && verifyImage(release, data.subspan(ticketSize));
}

std::optional<Version> readVersion(const std::wstring& path) {
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size || size > 1024 * 1024) return {};
    Bytes info(size);
    VS_FIXEDFILEINFO* v = nullptr;
    UINT n = 0;
    wchar_t* original = nullptr;
    if (!GetFileVersionInfoW(path.c_str(), 0, size, info.data()) ||
        !VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&v), &n) || n < sizeof(*v) ||
        v->dwSignature != VS_FFI_SIGNATURE || v->dwFileType != VFT_APP || LOWORD(v->dwFileVersionLS) ||
        !VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\OriginalFilename",
                        reinterpret_cast<void**>(&original), &n) ||
        n != std::size(filename) || std::memcmp(original, filename, sizeof(filename)))
        return {};
    return Version{HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS), HIWORD(v->dwFileVersionLS)};
}

bool versionMatches(const std::wstring& path, const Release& release) {
    return readVersion(path) == release.version;
}
} // namespace slate::update

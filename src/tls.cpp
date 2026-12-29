#include "tls.hpp"
#include "auth.hpp"
#include <stdexcept>
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/ecp.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

namespace slate {
namespace {
int generator(void*, unsigned char* out, size_t size) noexcept {
    try {
        randomize({out, size});
        return 0;
    } catch (...) {
        return MBEDTLS_ERR_ECP_RANDOM_FAILED;
    }
}
void check(int code) {
    if (code < 0) throw std::runtime_error("The encryption key or certificate is unusable");
}
void wipe(Bytes& bytes) {
    volatile Byte* p = bytes.data();
    for (size_t i = 0; i < bytes.size(); ++i)
        p[i] = 0;
}
struct Key {
    mbedtls_pk_context context;
    Key() { mbedtls_pk_init(&context); }
    ~Key() { mbedtls_pk_free(&context); }
    void parse(const Bytes& der) {
        check(mbedtls_pk_parse_key(&context, der.data(), der.size(), nullptr, 0, generator, nullptr));
        if (!mbedtls_pk_can_do(&context, MBEDTLS_PK_ECDSA)) check(-1);
    }
};
} // namespace

Identity::~Identity() {
    wipe(key);
}
Identity createIdentity() {
    Key key;
    check(mbedtls_pk_setup(&key.context, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)));
    check(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key.context), generator, nullptr));
    struct Writer {
        mbedtls_x509write_cert context;
        Writer() { mbedtls_x509write_crt_init(&context); }
        ~Writer() { mbedtls_x509write_crt_free(&context); }
    } writer;
    auto* crt = &writer.context;
    // Viewers remember the key itself, so the certificate names no PC and its
    // fixed dates neither expire in use nor depend on either clock.
    std::array<Byte, 16> serial;
    randomize(serial);
    serial[0] = Byte((serial[0] & 0x7f) | 0x40);
    mbedtls_x509write_crt_set_version(crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(crt, &key.context);
    mbedtls_x509write_crt_set_issuer_key(crt, &key.context);
    check(mbedtls_x509write_crt_set_serial_raw(crt, serial.data(), serial.size()));
    check(mbedtls_x509write_crt_set_subject_name(crt, "CN=Slate VNC"));
    check(mbedtls_x509write_crt_set_issuer_name(crt, "CN=Slate VNC"));
    check(mbedtls_x509write_crt_set_validity(crt, "20200101000000", "20491231235959"));
    check(mbedtls_x509write_crt_set_basic_constraints(crt, 0, -1));
    check(mbedtls_x509write_crt_set_key_usage(crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE));

    // Both functions fill the end of the buffer.
    Identity result;
    auto encode = [](Bytes& target, auto function) {
        Bytes buffer(1024);
        int size = function(buffer.data(), buffer.size());
        check(size);
        target.assign(buffer.end() - size, buffer.end());
        wipe(buffer);
    };
    encode(result.key, [&](Byte* p, size_t n) { return mbedtls_pk_write_key_der(&key.context, p, n); });
    encode(result.certificate,
           [&](Byte* p, size_t n) { return mbedtls_x509write_crt_der(crt, p, n, generator, nullptr); });
    return result;
}
std::string certificateHash(const Identity& identity) {
    Byte digest[32];
    check(mbedtls_sha256(identity.certificate.data(), identity.certificate.size(), digest, 0));
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (auto b : digest) {
        result += hex[b >> 4];
        result += hex[b & 15];
    }
    return result;
}
std::string keyPin(const Identity& identity) {
    Key key;
    key.parse(identity.key);
    Byte der[256], digest[32], text[48];
    int size = mbedtls_pk_write_pubkey_der(&key.context, der, sizeof(der));
    check(size);
    check(mbedtls_sha256(der + sizeof(der) - size, size, digest, 0));
    size_t length = 0;
    check(mbedtls_base64_encode(text, sizeof(text), &length, digest, sizeof(digest)));
    return {text, text + length};
}

struct TlsServer::State {
    Key key;
    mbedtls_x509_crt certificate;
    mbedtls_ssl_config config;
    State() {
        mbedtls_x509_crt_init(&certificate);
        mbedtls_ssl_config_init(&config);
    }
    ~State() {
        mbedtls_ssl_config_free(&config);
        mbedtls_x509_crt_free(&certificate);
    }
};
TlsServer::TlsServer(const Identity& identity) : state(std::make_unique<State>()) {
    static constexpr int suites[] = {MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
                                     MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, 0};
    auto& s = *state;
    s.key.parse(identity.key);
    check(
        mbedtls_x509_crt_parse_der(&s.certificate, identity.certificate.data(), identity.certificate.size()));
    check(mbedtls_pk_check_pair(&s.certificate.pk, &s.key.context, generator, nullptr));
    check(mbedtls_ssl_config_defaults(&s.config, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT));
    mbedtls_ssl_conf_min_tls_version(&s.config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&s.config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_ciphersuites(&s.config, suites);
    mbedtls_ssl_conf_rng(&s.config, generator, nullptr);
    check(mbedtls_ssl_conf_own_cert(&s.config, &s.certificate, &s.key.context));
    // The library looks up CPU features on first use. Do that here, before
    // several connections can ask at once.
    mbedtls_aes_context aes;
    const Byte zero[16]{};
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_enc(&aes, zero, 128);
    mbedtls_aes_free(&aes);
}
TlsServer::~TlsServer() = default;

struct TlsSession::State {
    mbedtls_ssl_context ssl;
    Receive receive;
    Bytes* output = nullptr; // Where this call may send. Null while reading.
    explicit State(Receive r) : receive(std::move(r)) { mbedtls_ssl_init(&ssl); }
    ~State() { mbedtls_ssl_free(&ssl); }
    static int send(void* self, const unsigned char* data, size_t size) noexcept {
        auto* output = static_cast<State*>(self)->output;
        // Only a renegotiation request or a protocol error wants to answer
        // during a read. Neither has a place in a VNC session.
        if (!output) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        try {
            output->insert(output->end(), data, data + size);
        } catch (...) {
            return MBEDTLS_ERR_SSL_ALLOC_FAILED;
        }
        return int(size);
    }
    static int fetch(void* self, unsigned char* data, size_t size) {
        int got = static_cast<State*>(self)->receive(data, size);
        return got < 0 ? MBEDTLS_ERR_SSL_WANT_READ : got;
    }
};
TlsSession::TlsSession(const TlsServer& server, Receive receive)
    : state(std::make_unique<State>(std::move(receive))) {
    check(mbedtls_ssl_setup(&state->ssl, &server.state->config));
    mbedtls_ssl_set_bio(&state->ssl, state.get(), State::send, State::fetch, nullptr);
}
TlsSession::~TlsSession() = default;
int TlsSession::handshake(Bytes& output) {
    state->output = &output;
    int result = mbedtls_ssl_handshake(&state->ssl);
    state->output = nullptr;
    return !result ? 1 : result == MBEDTLS_ERR_SSL_WANT_READ ? -1 : 0;
}
int TlsSession::read(void* data, size_t size) {
    int got = mbedtls_ssl_read(&state->ssl, static_cast<unsigned char*>(data), size);
    return got > 0 ? got : got == MBEDTLS_ERR_SSL_WANT_READ ? -1 : 0;
}
bool TlsSession::write(View data, Bytes& output) {
    state->output = &output;
    while (!data.empty()) {
        int done = mbedtls_ssl_write(&state->ssl, data.data(), data.size());
        if (done <= 0) break;
        data = data.subspan(done);
    }
    state->output = nullptr;
    return data.empty();
}
} // namespace slate

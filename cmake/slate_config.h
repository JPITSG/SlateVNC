#pragma once
// VNC password authentication.
#define MBEDTLS_DES_C
#define MBEDTLS_PLATFORM_C

// Optional encryption: a TLS 1.2 server with one P-256 key, ECDHE and AES-GCM.
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_SRV_C
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_AES_C
#define MBEDTLS_AESNI_C
// The tables would otherwise be filled on first use, which is not thread safe.
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_GCM_C
#ifdef _WIN32
#define MBEDTLS_GCM_ALT
#endif
#define MBEDTLS_CIPHER_C
#define MBEDTLS_MD_C
// RFC 6455 WebSocket handshake only.
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C

// The key and its self-signed certificate.
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PK_WRITE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CREATE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_CRT_WRITE_C

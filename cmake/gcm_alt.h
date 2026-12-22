#pragma once
// On Windows, src/windows/gcm.cpp hands AES-GCM to the system.
typedef struct mbedtls_gcm_context {
    void* key;
} mbedtls_gcm_context;

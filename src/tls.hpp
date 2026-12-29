#pragma once
#include "frame.hpp"
#include <functional>
#include <string>
namespace slate {
// The private key and self-signed certificate of one PC, both DER encoded.
struct Identity {
    Bytes key, certificate;
    ~Identity();
};
Identity createIdentity();
// SHA-256 of the public key in Base64, the form that viewers show as "pin-sha256".
std::string keyPin(const Identity&);
std::string certificateHash(const Identity&); // SHA-256 in hexadecimal for the browser certificate dialog.

// Settings shared by every encrypted connection. Nothing in it changes after construction.
class TlsServer {
    struct State;
    std::unique_ptr<State> state;
    friend class TlsSession;

  public:
    explicit TlsServer(const Identity&); // Throws if the identity is unusable.
    ~TlsServer();
};

// One connection. Calls must not overlap. Results count bytes, with -1 for "wait
// for more input" and 0 for a connection that ended or broke the protocol.
class TlsSession {
    struct State;
    std::unique_ptr<State> state;

  public:
    using Receive = std::function<int(void*, size_t)>;
    TlsSession(const TlsServer&, Receive);
    ~TlsSession();
    int handshake(Bytes& output); // Adds what to send. Returns 1 when complete.
    int read(void*, size_t);
    bool write(View, Bytes& output); // Adds the encrypted form of the whole view.
};
} // namespace slate

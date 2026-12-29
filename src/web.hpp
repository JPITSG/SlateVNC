#pragma once
#include "frame.hpp"
#include <array>
#include <functional>
#include <string_view>
#include <utility>

namespace slate::web {
struct Asset {
    std::string_view type;
    View bytes;
};
Asset asset(std::string_view path); // Generated from the viewer bundle.
struct Reply {
    std::string headers;
    View body{};
    bool upgrade{};
};
Reply respond(std::string_view request, bool encrypted);

// WebSocket messages can span many frames, and have no relationship to
// RFB message boundaries. Deliver only the binary stream to the RFB reader.
class WebSocket {
    using Pull = std::function<size_t(Byte*, size_t)>;
    using Control = std::function<void(Byte, View)>;
    Pull pull;
    Control control;
    std::array<Byte, 4096> buffer;
    size_t pos{}, end{}, left{}, offset{}, fragmented{};
    bool continuing{};
    std::array<Byte, 4> mask;
    Byte next();
    bool frame();
    size_t payload(Byte*, size_t);

  public:
    WebSocket(Pull p, Control c) : pull(std::move(p)), control(std::move(c)) {}
    size_t read(Byte*, size_t); // Zero for a close or a protocol error.
};
} // namespace slate::web

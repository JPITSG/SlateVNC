#include "web.hpp"
#include <map>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>

namespace slate::web {
namespace {
using Text = std::string_view;
std::string lower(Text value) {
    std::string result(value);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}
Text trim(Text text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.remove_suffix(1);
    return text;
}
bool containsToken(Text list, Text token) {
    while (!list.empty()) {
        auto comma = list.find(',');
        if (lower(trim(list.substr(0, comma))) == token) return true;
        if (comma == Text::npos) break;
        list.remove_prefix(comma + 1);
    }
    return false;
}
std::string acceptKey(Text key) {
    // RFC 6455 section 4.2.2. This only establishes the transport.
    Byte nonce[18], digest[20], encoded[32];
    size_t n{};
    if (key.size() != 24 || !key.ends_with("==") ||
        mbedtls_base64_decode(nonce, sizeof(nonce), &n, reinterpret_cast<const Byte*>(key.data()),
                              key.size()) ||
        n != 16)
        return {};
    auto input = std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    if (mbedtls_sha1(reinterpret_cast<const Byte*>(input.data()), input.size(), digest) ||
        mbedtls_base64_encode(encoded, sizeof(encoded), &n, digest, sizeof(digest)))
        return {};
    return {encoded, encoded + n};
}
Reply page(Text status, Asset file = {}, bool head = false) {
    std::string headers =
        "HTTP/1.1 " + std::string(status) +
        "\r\nConnection: close\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
        "img-src 'self' data: blob:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; "
        "form-action 'none'\r\n";
    if (!file.type.empty()) headers += "Content-Type: " + std::string(file.type) + "; charset=utf-8\r\n";
    headers += "Content-Length: " + std::to_string(file.bytes.size()) + "\r\n\r\n";
    return {std::move(headers), head ? View{} : file.bytes};
}
} // namespace

Reply respond(Text request, bool encrypted) {
    auto bad = [] { return page("400 Bad Request"); };
    auto line = [&] {
        auto n = request.find("\r\n");
        if (n == Text::npos) return Text{};
        auto result = request.substr(0, n);
        request.remove_prefix(n + 2);
        return result;
    };
    auto first = line();
    bool head = first.starts_with("HEAD ");
    if ((!head && !first.starts_with("GET ")) || !first.ends_with(" HTTP/1.1")) return bad();
    auto path = first.substr(head ? 5 : 4);
    if (path.size() < 10 || path.front() != '/') return bad();
    path.remove_suffix(9);
    std::map<std::string, Text> fields;
    while (request != "\r\n") {
        auto field = line();
        auto split = field.find(':');
        if (split == Text::npos || !split || fields.size() >= 80) return bad();
        auto name = lower(field.substr(0, split));
        if (name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != Text::npos ||
            field.find_first_of("\r\n\0", 0, 3) != Text::npos ||
            !fields.emplace(name, trim(field.substr(split + 1))).second)
            return bad();
    }
    auto host = lower(fields["host"]);
    if (host.empty() || host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.:-[]_") != Text::npos ||
        fields.contains("transfer-encoding") ||
        (fields.contains("content-length") && fields["content-length"] != "0"))
        return bad();
    if (path != "/socket") {
        auto file = asset(path == "/" ? "/index.html" : path);
        if (file.type.empty()) return page("404 Not Found");
        return page("200 OK", file, head);
    }
    if (head || lower(fields["upgrade"]) != "websocket" || !containsToken(fields["connection"], "upgrade") ||
        fields["sec-websocket-version"] != "13")
        return bad();
    if (lower(fields["origin"]) != (encrypted ? "https://" : "http://") + host) return page("403 Forbidden");
    auto accept = acceptKey(fields["sec-websocket-key"]);
    if (accept.empty()) return bad();
    return {"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " +
                accept + "\r\n\r\n",
            {},
            true};
}

Byte WebSocket::next() {
    if (pos == end) {
        end = pull(buffer.data(), buffer.size());
        pos = 0;
    }
    return buffer[pos++];
}
size_t WebSocket::payload(Byte* out, size_t count) {
    size_t n = std::min(count, left);
    if (pos == end)
        n = pull(out, n);
    else {
        n = std::min(n, end - pos);
        std::copy_n(buffer.data() + pos, n, out);
        pos += n;
    }
    for (size_t i = 0; i < n; ++i)
        out[i] ^= mask[offset++ % 4];
    left -= n;
    return n;
}
bool WebSocket::frame() {
    constexpr size_t limit = 2 * 1024 * 1024; // Includes a full clipboard message.
    Byte flags = next(), length = next(), op = flags & 15;
    bool fin = flags & 128;
    if ((flags & 0x70) || !(length & 128)) return false; // No extensions. Clients must mask.
    left = length & 127;
    if (op >= 8 && (!fin || left > 125)) return false;
    if (left >= 126) {
        bool wide = left == 127;
        std::uint64_t size = 0;
        for (int i = 0; i < (wide ? 8 : 2); ++i)
            size = (size << 8) | next();
        if (size < (wide ? 65536u : 126u) || size > limit) return false;
        left = size_t(size);
    }
    for (auto& b : mask)
        b = next();
    offset = 0;
    if (op >= 8) {
        if (op > 10 || (op == 8 && left == 1)) return false;
        Byte data[125];
        while (left)
            payload(data + offset, left);
        if (op == 9) control(10, {data, offset});
        if (op == 8) control(8, {});
        return op != 8;
    }
    if (op != (continuing ? 0 : 2) || left > limit - fragmented) return false;
    continuing = !fin;
    fragmented = fin ? 0 : fragmented + left;
    return true;
}
size_t WebSocket::read(Byte* out, size_t count) {
    while (!left)
        if (!frame()) return 0;
    return payload(out, count);
}
} // namespace slate::web

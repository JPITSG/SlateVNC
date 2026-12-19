#pragma once
#include "frame.hpp"
#include <array>
namespace slate {
using Block = std::array<Byte, 16>;
struct Password {
    std::array<Byte, 8> value{};
    ~Password();
    bool valid() const;
};
Block challenge();
Block response(const Block&, const Password&);
bool matches(const Block&, const Block&);
} // namespace slate

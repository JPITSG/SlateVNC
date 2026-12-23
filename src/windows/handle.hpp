#pragma once
#include <windows.h>
#include <sddl.h>
#include <stdexcept>
#include <utility>

namespace slate {
struct Handle {
    HANDLE value;
    explicit Handle(HANDLE h = nullptr) : value(h) {}
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        reset(std::exchange(other.value, nullptr));
        return *this;
    }
    ~Handle() { reset(); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
        if (*this) CloseHandle(value);
        value = h;
    }
};

// Access rules in the security descriptor definition language.
struct AccessRules {
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    explicit AccessRules(const wchar_t* rules) {
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(rules, SDDL_REVISION_1,
                                                                  &attributes.lpSecurityDescriptor, nullptr))
            throw std::runtime_error("Windows could not prepare access rules");
    }
    AccessRules(const AccessRules&) = delete;
    AccessRules& operator=(const AccessRules&) = delete;
    ~AccessRules() { LocalFree(attributes.lpSecurityDescriptor); }
};
} // namespace slate

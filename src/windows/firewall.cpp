#include "setup.hpp"
#include <netfw.h>
#include <wrl/client.h>

namespace slate::setup {
namespace {
using Microsoft::WRL::ComPtr;
struct Name {
    BSTR value;
    explicit Name(const std::wstring& text) : value(SysAllocString(text.c_str())) {}
    Name(const Name&) = delete;
    Name& operator=(const Name&) = delete;
    ~Name() { SysFreeString(value); }
};
bool allow(const std::wstring& program) {
    ComPtr<INetFwPolicy2> policy;
    ComPtr<INetFwRules> rules;
    ComPtr<INetFwRule> rule;
    long now = 0;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(policy.GetAddressOf()))) ||
        FAILED(policy->get_CurrentProfileTypes(&now)) || FAILED(policy->get_Rules(rules.GetAddressOf())))
        return false;
    // The network in use counts as public unless someone has said otherwise.
    const long profiles = now | NET_FW_PROFILE2_PRIVATE | NET_FW_PROFILE2_DOMAIN;
    // A rule for another copy of the app may already have the plain name.
    const Name name(L"Slate VNC service"), path(program), description(L"Lets viewers connect to Slate VNC.");
    if (SUCCEEDED(rules->Item(name.value, rule.GetAddressOf()))) {
        // A rule that someone has switched off stays off.
        long already = 0;
        return SUCCEEDED(rule->get_Profiles(&already)) &&
               ((already & now) == now || SUCCEEDED(rule->put_Profiles(already | profiles)));
    }
    return SUCCEEDED(CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(rule.GetAddressOf()))) &&
           SUCCEEDED(rule->put_Name(name.value)) && SUCCEEDED(rule->put_Description(description.value)) &&
           SUCCEEDED(rule->put_ApplicationName(path.value)) &&
           SUCCEEDED(rule->put_Protocol(NET_FW_IP_PROTOCOL_TCP)) &&
           SUCCEEDED(rule->put_Direction(NET_FW_RULE_DIR_IN)) && SUCCEEDED(rule->put_Profiles(profiles)) &&
           SUCCEEDED(rule->put_Action(NET_FW_ACTION_ALLOW)) && SUCCEEDED(rule->put_Enabled(VARIANT_TRUE)) &&
           SUCCEEDED(rules->Add(rule.Get()));
}
} // namespace
bool allowConnections(const std::wstring& program) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool allowed = allow(program);
    if (SUCCEEDED(com)) CoUninitialize();
    return allowed;
}
} // namespace slate::setup

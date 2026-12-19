#include "windows/update.hpp"
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace slate::update;
#define CHECK(test)                                                                                          \
    do {                                                                                                     \
        if (!(test)) {                                                                                       \
            std::cerr << "Failure at " << __LINE__ << " - " #test "\n";                                      \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

Bytes readFile(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

DWORD permissions(const wchar_t* rules, bool folder) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(rules, SDDL_REVISION_1, &sd, nullptr))
        return ERROR_INVALID_SECURITY_DESCR;
    PSID owner = nullptr;
    PACL acl = nullptr;
    BOOL present{}, inherited{};
    DWORD status = ERROR_INVALID_SECURITY_DESCR;
    if (GetSecurityDescriptorOwner(sd, &owner, &inherited) &&
        GetSecurityDescriptorDacl(sd, &present, &acl, &inherited) && present)
        status = checkPermissions(owner, acl, folder);
    LocalFree(sd);
    return status;
}

int main(int argc, char** argv) {
    CHECK(argc == 3);
    // Include inherited Program Files grants without depending on account name resolution.
    CHECK(permissions(L"O:BAD:(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFX;;;BU)(A;OICIIO;GA;;;CO)"
                      L"(A;ID;FA;;;S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464)",
                      true) == 0);
    CHECK(permissions(L"O:SYD:(A;;FA;;;BA)(A;;FRFX;;;BU)", false) == 0);
    CHECK(permissions(L"O:BUD:(A;;FRFX;;;BU)", true) == unsafeFolderOwner);
    CHECK(permissions(L"O:BUD:(A;;FRFX;;;BU)", false) == unsafeFileOwner);
    CHECK(permissions(L"O:BAD:(A;;FW;;;BU)", true) == unsafeFolderPermissions);
    CHECK(permissions(L"O:BAD:(A;;WD;;;WD)", false) == unsafeFilePermissions);
    CHECK(permissions(L"O:BAD:(A;;FA;;;S-1-5-80-0)", false) == unsafeFilePermissions);
    CHECK(checkPermissions(nullptr, nullptr, false) == unsafeFileOwner);
    auto ticket = readFile(argv[1]), image = readFile(argv[2]);
    Release release{};
    CHECK(ticket.size() == ticketSize);
    CHECK(readRelease(ticket, release));
    CHECK(release.version == current);
    CHECK(verifyImage(release, image));
    const auto path = std::filesystem::path(argv[2]).wstring();
    CHECK(versionMatches(path, release));
    auto wrong = release;
    wrong.version.patch ^= 1;
    CHECK(!versionMatches(path, wrong));
    CHECK(!readRelease(Buffer(ticket).first(ticketSize - 1), release));
    for (auto index : {0, 8, 16, 32, 63, 64, 319}) {
        ticket[index] ^= 1;
        CHECK(!readRelease(ticket, release));
        ticket[index] ^= 1;
    }
    Bytes package = ticket;
    package.insert(package.end(), image.begin(), image.end());
    CHECK(verifyPackage(package, release));
    package.back() ^= 1;
    CHECK(!verifyPackage(package, release));
    CHECK(install(nullptr, package, false) == ERROR_INVALID_DATA);
    package.pop_back();
    CHECK(!verifyPackage(package, release));
    CHECK(!verifyPackage({}, release));

    Version older{1, 0, 9}, newer{1, 0, 10};
    CHECK(shouldDownload(older, newer, true, L"1.0.9"));
    CHECK(!shouldDownload(older, newer, true, L"1.0.10"));
    CHECK(shouldDownload(older, newer, false, L"1.0.10"));
    CHECK(shouldDownload(newer, newer, false, L""));
    CHECK(!shouldDownload(newer, newer, true, L""));
    CHECK(!shouldDownload(newer, older, false, L""));
    CHECK(!shouldDownload(newer, older, true, L""));
    DWORD status{};
    for (auto line : {L"--update-apply", L"--update-prepare 5 ../",
                      L"--update-prepare 4294967296 0123456789abcdef0123456789abcdef",
                      L"--update-finish 0 0123456789abcdef0123456789abcdef",
                      L"--update-clean 1 ffffffffffffffffffffffffffffffff extra"})
        CHECK(command(line, status) && status == ERROR_INVALID_PARAMETER);
    CHECK(!command(L"--startup", status));
    std::cout << "Signed release, image verification, update policy and helper arguments passed\n";
}

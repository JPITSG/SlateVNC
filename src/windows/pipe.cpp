#include "pipe.hpp"
#include "install.hpp"

namespace slate {
namespace {
constexpr DWORD bufferSize = 65536;
// Connecting needs no right to create further instances of the pipe.
constexpr DWORD connectAccess =
    FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE;
struct Section final : Memory {
    Section(HANDLE map, DWORD access, size_t pixels) {
        data = static_cast<Pixel*>(MapViewOfFile(map, access, 0, 0, pixels * sizeof(Pixel)));
        size = pixels;
        if (!data) throw std::runtime_error("Windows could not map the shared image");
    }
    ~Section() override { UnmapViewOfFile(data); }
};
Handle event() {
    return Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
}
} // namespace

Pipe::Pipe(Handle pipe, size_t limit, DWORD patience)
    : end(std::move(pipe)), stop(event()), arrived(event()), written(event()), largest(limit),
      patience(patience) {
    if (!end || !stop || !arrived || !written) throw std::runtime_error("Windows could not open a pipe");
}
void Pipe::close() {
    SetEvent(stop.value);
    std::unique_lock lock(use); // Pending calls notice the event and leave.
    end.reset();
}
bool Pipe::wait(OVERLAPPED& io, BOOL started, DWORD timeout, HANDLE process) {
    if (!started && GetLastError() == ERROR_PIPE_CONNECTED) return true;
    if (!started && GetLastError() != ERROR_IO_PENDING) return false;
    HANDLE any[] = {stop.value, io.hEvent, process};
    if (WaitForMultipleObjects(process ? 3 : 2, any, FALSE, timeout) == WAIT_OBJECT_0 + 1) return true;
    CancelIoEx(end.value, &io);
    DWORD count{};
    GetOverlappedResult(end.value, &io, &count, TRUE);
    return false;
}
bool Pipe::accept(HANDLE process, DWORD timeout) {
    std::shared_lock lock(use);
    OVERLAPPED io{};
    io.hEvent = arrived.value;
    return end && wait(io, ConnectNamedPipe(end.value, &io), timeout, process);
}
bool Pipe::transfer(bool output, void* data, size_t size, DWORD timeout) {
    std::shared_lock lock(use);
    for (auto* p = static_cast<Byte*>(data); size;) {
        const auto part = DWORD(std::min<size_t>(size, 1024 * 1024));
        OVERLAPPED io{};
        io.hEvent = output ? written.value : arrived.value;
        DWORD count{};
        if (!end ||
            !wait(io,
                  output ? WriteFile(end.value, p, part, nullptr, &io)
                         : ReadFile(end.value, p, part, nullptr, &io),
                  timeout) ||
            !GetOverlappedResult(end.value, &io, &count, FALSE) || !count)
            return false;
        p += count;
        size -= count;
    }
    return true;
}
bool Pipe::send(View message) {
    std::lock_guard lock(sending);
    auto size = std::uint32_t(message.size());
    if (transfer(true, &size, sizeof(size), patience) &&
        transfer(true, const_cast<Byte*>(message.data()), size, patience))
        return true;
    SetEvent(stop.value); // A partial message leaves nothing to continue with.
    return false;
}
bool Pipe::receive(Bytes& message, DWORD timeout) {
    std::uint32_t size{};
    if (!transfer(false, &size, sizeof(size), timeout) || size > largest) return false;
    message.resize(size);
    return transfer(false, message.data(), size, timeout);
}
DWORD Pipe::client() const {
    ULONG id{};
    return GetNamedPipeClientProcessId(end.value, &id) ? id : 0;
}
DWORD Pipe::server() const {
    ULONG id{};
    return GetNamedPipeServerProcessId(end.value, &id) ? id : 0;
}
DWORD Pipe::clientSession() const {
    ULONG session{};
    return GetNamedPipeClientSessionId(end.value, &session) ? session : DWORD(-1);
}
Handle Pipe::clientToken() {
    std::shared_lock lock(use);
    HANDLE token{};
    if (end && ImpersonateNamedPipeClient(end.value)) {
        OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token);
        if (!RevertToSelf()) std::terminate(); // Never continue as somebody else.
    }
    return Handle(token);
}
std::unique_ptr<Memory> Pipe::share(size_t pixels, std::uint64_t& ticket) {
    const std::uint64_t size = std::uint64_t(pixels) * sizeof(Pixel);
    Handle map(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, DWORD(size >> 32),
                                  DWORD(size), nullptr));
    HANDLE theirs{};
    if (!map ||
        !DuplicateHandle(GetCurrentProcess(), map.value, peer.value, &theirs, FILE_MAP_READ, FALSE, 0))
        throw std::runtime_error("Windows could not share the image");
    ticket = reinterpret_cast<std::uintptr_t>(theirs);
    return std::make_unique<Section>(map.value, FILE_MAP_WRITE, pixels);
}
std::unique_ptr<Memory> Pipe::open(std::uint64_t ticket, size_t pixels) {
    Handle map(reinterpret_cast<HANDLE>(std::uintptr_t(ticket)));
    return std::make_unique<Section>(map.value, FILE_MAP_READ, pixels);
}

std::wstring privateName() {
    const auto id = update::randomId();
    if (id.empty()) throw std::runtime_error("Windows provided no random data");
    return L"\\\\.\\pipe\\SlateVNC." + id;
}
Handle createPipe(const std::wstring& name, const AccessRules& security, bool only) {
    return Handle(CreateNamedPipeW(
        name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (only ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
        PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, bufferSize, bufferSize, 0,
        const_cast<SECURITY_ATTRIBUTES*>(&security.attributes)));
}
Handle connectPipe(const std::wstring& name) {
    // The other end may learn who connects, but never act in their name.
    return Handle(CreateFileW(name.c_str(), connectAccess, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                              nullptr));
}
std::pair<Handle, Handle> connectedPipes() {
    const auto name = privateName();
    auto first = createPipe(name, AccessRules(L"D:P(A;;GA;;;SY)"));
    auto second = connectPipe(name);
    if (!first || !second) throw std::runtime_error("Windows could not connect two processes");
    return {std::move(first), std::move(second)};
}
} // namespace slate

#pragma once
#include "handle.hpp"
#include "../link.hpp"
#include <shared_mutex>
#include <string>

namespace slate {
// A channel between two processes on this PC. Each message follows its length.
class Pipe final : public Channel {
    Handle end, stop, arrived, written;
    Handle peer; // The process that opens shared memory.
    std::shared_mutex use;
    std::mutex sending;
    std::atomic<size_t> largest;
    const DWORD patience;
    bool wait(OVERLAPPED&, BOOL started, DWORD timeout, HANDLE process = nullptr);
    bool transfer(bool output, void* data, size_t size, DWORD timeout);

  public:
    // An end that accepts nothing for as long as "patience" is gone or stuck.
    explicit Pipe(Handle pipe, size_t largestMessage = 2 * 1024 * 1024, DWORD patience = 10000);
    ~Pipe() override { close(); }
    // Waits for the other end to connect, or for its process to end first.
    bool accept(HANDLE process = nullptr, DWORD timeout = INFINITE);
    DWORD client() const; // The process that connected.
    DWORD server() const; // The process that created the pipe.
    // Who that is. Read a message first, as Windows requires.
    Handle clientToken();
    DWORD clientSession() const;
    void allow(size_t largestMessage) { largest = largestMessage; }
    void shareWith(Handle process) { peer = std::move(process); }
    bool send(View message) override;
    bool receive(Bytes& message) override { return receive(message, INFINITE); }
    bool receive(Bytes& message, DWORD timeout);
    void close() override;
    std::unique_ptr<Memory> share(size_t pixels, std::uint64_t& ticket) override;
    std::unique_ptr<Memory> open(std::uint64_t ticket, size_t pixels) override;
};

std::wstring privateName(); // One that nobody can guess.
// Invalid if someone else already uses the name. Only this PC can connect.
Handle createPipe(const std::wstring& name, const AccessRules&, bool only = true);
Handle connectPipe(const std::wstring& name);
std::pair<Handle, Handle> connectedPipes();
} // namespace slate

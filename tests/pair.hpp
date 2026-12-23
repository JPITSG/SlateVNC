#pragma once
#include "link.hpp"
#include <deque>
#include <functional>
#include <utility>

// Both ends of a channel in one process. Like a pipe, it holds a limited amount.
class PairedChannel final : public slate::Channel {
    struct Queue {
        std::mutex guard;
        std::condition_variable change;
        std::deque<slate::Bytes> messages;
        size_t held = 0;
        std::function<void()> afterSend;
        bool closed = false, idle = false; // Idle when the receiver has handled everything.
    };
    struct Shared {
        std::mutex guard;
        std::vector<std::shared_ptr<std::vector<slate::Pixel>>> blocks;
    };
    struct Block final : slate::Memory {
        std::shared_ptr<std::vector<slate::Pixel>> storage;
        explicit Block(std::shared_ptr<std::vector<slate::Pixel>> s) : storage(std::move(s)) {
            data = storage->data();
            size = storage->size();
        }
    };
    std::shared_ptr<Queue> in, out;
    std::shared_ptr<Shared> shared;
    PairedChannel(std::shared_ptr<Queue> i, std::shared_ptr<Queue> o, std::shared_ptr<Shared> s)
        : in(std::move(i)), out(std::move(o)), shared(std::move(s)) {}

  public:
    using Ends = std::pair<std::shared_ptr<PairedChannel>, std::shared_ptr<PairedChannel>>;
    static Ends create() {
        auto a = std::make_shared<Queue>(), b = std::make_shared<Queue>();
        auto s = std::make_shared<Shared>();
        return {std::shared_ptr<PairedChannel>(new PairedChannel(a, b, s)),
                std::shared_ptr<PairedChannel>(new PairedChannel(b, a, s))};
    }
    void afterNextSend(std::function<void()> action) {
        std::lock_guard lock(out->guard);
        out->afterSend = std::move(action);
    }
    bool send(slate::View message) override {
        std::unique_lock lock(out->guard);
        out->change.wait(lock, [&] { return out->closed || out->held < 65536; });
        if (out->closed) return false;
        out->messages.emplace_back(message.begin(), message.end());
        out->held += message.size();
        out->change.notify_all();
        if (out->afterSend) {
            auto action = std::exchange(out->afterSend, {});
            lock.unlock();
            action();
        }
        return true;
    }
    bool receive(slate::Bytes& message) override {
        std::unique_lock lock(in->guard);
        in->idle = in->messages.empty();
        in->change.notify_all();
        in->change.wait(lock, [&] { return in->closed || !in->messages.empty(); });
        in->idle = false;
        if (in->messages.empty()) return false;
        message = std::move(in->messages.front());
        in->messages.pop_front();
        in->held -= message.size();
        in->change.notify_all();
        return true;
    }
    // Waits until the other end has handled everything sent so far.
    void settle() {
        std::unique_lock lock(out->guard);
        out->change.wait(lock, [&] { return out->closed || (out->idle && out->messages.empty()); });
    }
    void close() override {
        for (auto& queue : {in, out}) {
            std::lock_guard lock(queue->guard);
            queue->closed = true;
            queue->change.notify_all();
        }
    }
    std::unique_ptr<slate::Memory> share(size_t pixels, std::uint64_t& ticket) override {
        std::lock_guard lock(shared->guard);
        shared->blocks.push_back(std::make_shared<std::vector<slate::Pixel>>(pixels));
        ticket = shared->blocks.size();
        return std::make_unique<Block>(shared->blocks.back());
    }
    std::unique_ptr<slate::Memory> open(std::uint64_t ticket, size_t pixels) override {
        std::lock_guard lock(shared->guard);
        auto block = std::make_unique<Block>(std::exchange(shared->blocks.at(ticket - 1), {}));
        if (block->size != pixels) throw std::runtime_error("Unexpected size");
        return block;
    }
};

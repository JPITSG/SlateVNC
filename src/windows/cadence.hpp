#pragma once
#include <algorithm>
#include <chrono>

namespace slate {
class Cadence {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    Clock::duration interval;
    Time deadline;

  public:
    static constexpr auto idleInterval = std::chrono::milliseconds(4);
    Cadence(int fps, Time start)
        : interval(Clock::duration(std::chrono::seconds(1)) / fps), deadline(start) {}

    // Give the application time to paint. Leave room for the last measured
    // cost of capture and a millisecond of scheduling jitter.
    Time afterInput(Time now, Clock::duration cost) const {
        using namespace std::chrono_literals;
        constexpr auto paint = 9ms;
        // Only the 30 fps schedule leaves two such windows between reads.
        if (interval < 2 * paint) return deadline;
        const auto early = now + paint;
        return early + cost + 1ms < deadline ? early : deadline;
    }

    Time next(Time now, bool idleGpu) {
        // After a quiet DXGI poll we have already observed the frame limit.
        // Check sooner for the first new presentation after an idle period.
        if (idleGpu)
            deadline = now + idleInterval;
        else
            // Absorb small wakeup delays. Rebase after a missed period
            // instead of queuing catch-up frames.
            deadline = std::max(deadline + interval, now);
        return deadline;
    }
};
} // namespace slate

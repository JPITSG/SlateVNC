#pragma once
#include <algorithm>
#include <chrono>

namespace slate {
class Cadence {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    Clock::duration interval;
    Time deadline;

    // Only the 30 and 60 fps schedules leave two useful repaint windows.
    // Budget the last read's cost and a millisecond of scheduling jitter.
    Time ifRoom(Time early, Clock::duration cost) const {
        using namespace std::chrono_literals;
        return interval >= 16ms && early + cost + 1ms < deadline ? early : deadline;
    }

  public:
    static constexpr auto idleInterval = std::chrono::milliseconds(4);
    Cadence(int fps, Time start)
        : interval(Clock::duration(std::chrono::seconds(1)) / fps), deadline(start) {}

    Time afterInput(Time now, Clock::duration cost) const {
        using namespace std::chrono_literals;
        const auto paint = std::min(interval / 2, Clock::duration(9ms));
        return ifRoom(now + paint, cost);
    }

    // A regular read less than one 60 Hz refresh after input can precede
    // the repaint. If still quiet, also look halfway to the next read.
    bool mayMissPaint(Time input) const {
        using namespace std::chrono_literals;
        return deadline - input < 17ms;
    }

    Time midpoint(Time now, Clock::duration cost) const {
        return ifRoom(std::max(now, deadline - interval / 2), cost);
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

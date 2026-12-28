#ifndef RADAPTER_BACKOFF_HPP
#define RADAPTER_BACKOFF_HPP

namespace radapter {

/// Delay between reconnect attempts: `baseMs` for the first one, doubled after
/// every failed attempt up to a cap, so a long outage is not retried at the
/// configured rate forever. One instance belongs to one reconnecting link.
///
/// Call Next() once per attempt when arming the retry timer, Reset() when the
/// link comes up, and Repeated() to tell a first failure from the repeats.
class Backoff {
public:
    /// growth stops here: an unreachable peer is still tried every half a minute
    static constexpr unsigned DefaultCapMs = 30000;

    explicit Backoff(unsigned capMs = DefaultCapMs) : capMs(capMs) {}

    /// Delay the next attempt waits; counts one more failed attempt
    unsigned Next(unsigned baseMs);

    /// A connection came up: the next failure waits `baseMs` again
    void Reset() { attempts = 0; }

    /// The attempt that just failed was not the first one (its delay had grown)
    bool Repeated() const { return attempts > 1; }

private:
    unsigned capMs;
    unsigned attempts = 0;
};

inline unsigned Backoff::Next(unsigned baseMs)
{
    unsigned delay = baseMs;
    for (unsigned i = 0; i < attempts && delay < capMs; ++i) {
        delay = delay > capMs / 2 ? capMs : delay * 2;
    }
    ++attempts;
    return delay;
}

}

#endif //RADAPTER_BACKOFF_HPP

#include "radapter/backoff.hpp"

namespace radapter {

Backoff::Backoff(unsigned capMs) : capMs(capMs)
{}

unsigned Backoff::Next(unsigned baseMs)
{
    unsigned delay = baseMs;
    for (unsigned i = 0; i < attempts && delay < capMs; ++i) {
        delay = delay > capMs / 2 ? capMs : delay * 2;
    }
    ++attempts;
    return delay;
}

void Backoff::Reset()
{
    attempts = 0;
}

bool Backoff::Repeated() const
{
    return attempts > 1;
}

}

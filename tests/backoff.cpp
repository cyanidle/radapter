#include "radapter/backoff.hpp"
#include <cstdio>

using namespace radapter;

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++failures; \
    } \
} while (0)

int main()
{
    Backoff b;
    CHECK(!b.Repeated());

    CHECK(b.Next(1000) == 1000);
    CHECK(!b.Repeated());
    CHECK(b.Next(1000) == 2000);
    CHECK(b.Repeated());
    CHECK(b.Next(1000) == 4000);
    CHECK(b.Next(1000) == 8000);
    CHECK(b.Next(1000) == 16000);
    CHECK(b.Next(1000) == 30000);
    CHECK(b.Next(1000) == 30000);

    b.Reset();
    CHECK(!b.Repeated());
    CHECK(b.Next(1000) == 1000);

    // a base above the cap is still what the caller configured
    Backoff big;
    CHECK(big.Next(60000) == 60000);
    CHECK(big.Next(60000) == 60000);

    // no growth from 0: the caller asked for back-to-back retries
    Backoff zero;
    CHECK(zero.Next(0) == 0);
    CHECK(zero.Next(0) == 0);

    Backoff tight(500);
    CHECK(tight.Next(100) == 100);
    CHECK(tight.Next(100) == 200);
    CHECK(tight.Next(100) == 400);
    CHECK(tight.Next(100) == 500);
    CHECK(tight.Next(100) == 500);

    if (failures) {
        std::fprintf(stderr, "backoff test FAILED (%d)\n", failures);
        return 1;
    }
    std::printf("backoff test OK\n");
    return 0;
}

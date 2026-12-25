#include "radapter/loop.hpp"
#include <chrono>
#include <csignal>
#include <cstdio>
#include <exception>
#include <memory>
#include <thread>
#include <vector>
#include <unistd.h>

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
    Loop loop;
    std::vector<int> order;
    loop.StartTimer(30, [&]{ order.push_back(2); });
    loop.StartTimer(10, [&]{ order.push_back(1); });
    auto stopped = loop.StartTimer(5, [&]{ order.push_back(99); });
    loop.StopTimer(stopped);

    int ticks = 0;
    Loop::Id rep = 0;
    rep = loop.StartTimer(10, [&]{
        if (++ticks == 3) {
            loop.StopTimer(rep);
        }
    }, true);

    int zeroTicks = 0;
    Loop::Id zero = 0;
    zero = loop.StartTimer(0, [&]{
        if (++zeroTicks == 3) {
            loop.StopTimer(zero);
        }
    }, true);

    int posted = 0;
    bool postOnLoopThread = false;
    std::thread poster([&]{
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        loop.Post([&]{
            posted = 1;
            postOnLoopThread = loop.IsLoopThread();
        });
    });

    int fds[2];
    CHECK(::pipe(fds) == 0);
    int polled = 0;
    Loop::Id pollId = 0;
    pollId = loop.StartPoll(fds[0], Loop::Read, [&](int fd, int status, int events){
        CHECK(status == 0);
        CHECK(events & Loop::Read);
        char buf[8];
        auto n = ::read(fd, buf, sizeof(buf));
        if (n > 0) ++polled;
        loop.StopPoll(pollId);
        ::close(fd);
    });
    loop.StartTimer(20, [&]{
        auto n = ::write(fds[1], "x", 1);
        (void)n;
    });

    int signaled = 0;
    loop.StartSignal(SIGUSR1, [&]{
        signaled = 1;
        loop.Stop();
    });
    std::thread raiser([&]{
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        ::raise(SIGUSR1);
    });

    loop.Run();
    poster.join();
    raiser.join();
    ::close(fds[1]);

    CHECK(order.size() == 2 && order[0] == 1 && order[1] == 2);
    CHECK(ticks == 3);
    CHECK(zeroTicks == 3);
    CHECK(posted == 1 && postOnLoopThread);
    CHECK(polled == 1);
    CHECK(signaled == 1);

    int once = 0;
    loop.Post([&]{ once = 1; });
    loop.RunOnce();
    CHECK(once == 1);

    int fired = 0;
    auto onceId = loop.StartTimer(5, [&]{
        ++fired;
        loop.Stop();
    }, true);
    loop.Run();
    CHECK(fired == 1);
    loop.StopTimer(onceId);

    bool rejected = false;
    loop.StartTimer(5, [&]{
        try {
            loop.Run();
        } catch (std::exception&) {
            rejected = true;
        }
        loop.Stop();
    });
    loop.Run();
    CHECK(rejected);

    int nested = 0;
    loop.Post([&]{
        loop.StartTimer(5, [&]{
            ++nested;
            loop.Stop();
        });
        loop.Run();
    });
    loop.RunOnce();
    CHECK(nested == 1);

    int dropped = 0;
    auto kept = std::make_shared<int>(0);
    std::weak_ptr<int> alive = kept;
    loop.Post([&, kept]{ ++dropped; });
    loop.Post([&, kept]{ ++dropped; });
    kept.reset();
    loop.ClearPosted();
    loop.RunOnce();
    CHECK(dropped == 0);
    CHECK(alive.expired());

    if (failures) {
        std::fprintf(stderr, "loop test FAILED (%d)\n", failures);
        return 1;
    }
    std::printf("loop test OK\n");
    return 0;
}

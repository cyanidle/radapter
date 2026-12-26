#pragma once

#include "radapter/can.hpp"
#include "radapter/signal.hpp"
#include "radapter/worker.hpp"

namespace radapter::can {

class ICanWorker : public Worker
{
public:
    using Worker::Worker;

    virtual bool CanFd() const = 0;
    virtual void SendFrame(BusFrame const& frame) = 0;
    virtual void SetFilters(vector<FilterSpec> const& filters) = 0;
    virtual vector<FilterSpec> const& Filters() const = 0;

    Signal<void(BusFrame const&)> sigGotFrame;
};

}

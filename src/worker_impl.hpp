#pragma once

#include "radapter/worker.hpp"
#include "glua/glua.hpp"

namespace radapter {

// object which represents worker inside lua
struct WorkerImpl {
    lua_State* L;
    WorkerHandle self{};
    Signal<void(Value const&)>::Connection msgConn{};
    Signal<void(Value const&)>::Connection eventConn{};
    Value currentSender = {};
    bool dropLogged = false;
    LuaValue listeners = {};
    LuaValue evListeners = {};
    int workerSelfRef = LUA_NOREF;

    ~WorkerImpl() {
        if (auto* w = self.get()) {
            w->sigSendMsg.disconnect(msgConn);
            w->sigSendEvent.disconnect(eventConn);
            if (w->_Impl == this) {
                w->_Impl = nullptr;
            }
        }
    }
};

DESCRIBE("radapter::WorkerImpl", WorkerImpl, void) {}

}

#pragma once
#include "modbus_settings.hpp"
#include "modbus_proto.hpp"
#include "modbus_units.hpp"
#include "future/move_func.hpp"
#include <functional>
#include <memory>

namespace radapter::modbus {

using ModbusCallback = fut::MoveFunc<void(DataUnit, std::exception_ptr)>;

struct Request {
    int slave_id = 0;
    bool write = false;
    unsigned timeout = 150;
    DataUnit unit;
    ModbusCallback cb;
};

class MasterDevice {
public:
    using StateFn = std::function<void(bool)>;
    using SubId = uint64_t;

    MasterDevice(Instance* inst, TcpDevice const& cfg);
    MasterDevice(Instance* inst, RtuDevice const& cfg);
    ~MasterDevice();
    MasterDevice(MasterDevice const&) = delete;
    MasterDevice& operator=(MasterDevice const&) = delete;

    string const& Label() const;
    bool IsConnected() const;

    SubId Subscribe(StateFn cb);
    void Unsubscribe(SubId id);

    void Start();
    void Execute(Request req);
    void Close();

private:
    struct Impl;
    std::shared_ptr<Impl> impl;
};

class SlaveDevice {
public:
    using WrittenFn = fut::MoveFunc<void(RegisterType, uint16_t, uint16_t)>;

    SlaveDevice(Instance* inst, TcpDevice const& cfg);
    SlaveDevice(Instance* inst, RtuDevice const& cfg);
    ~SlaveDevice();
    SlaveDevice(SlaveDevice const&) = delete;
    SlaveDevice& operator=(SlaveDevice const&) = delete;

    string const& Label() const;
    void Start();
    void Close();
    void Claim(Worker* by);
    void Unclaim(Worker* by);

    void SetAddress(uint16_t address);
    void DefineBank(RegisterType bank, uint16_t base, uint16_t count);
    bool SetData(RegisterType bank, uint16_t address, vector<uint16_t> const& words);
    uint16_t GetData(RegisterType bank, uint16_t address) const;
    void SetOnWritten(WrittenFn cb);

private:
    struct Impl;
    std::shared_ptr<Impl> impl;
};

Value PushDevice(lua_State* L, std::shared_ptr<MasterDevice> dev);
Value PushDevice(lua_State* L, std::shared_ptr<SlaveDevice> dev);

void Parse(std::shared_ptr<MasterDevice>& out, Value const& conf, TraceFrame const& frame = {});
void Parse(std::shared_ptr<SlaveDevice>& out, Value const& conf, TraceFrame const& frame = {});
void Dump(std::shared_ptr<MasterDevice> const& in, Value& out);
void Dump(std::shared_ptr<SlaveDevice> const& in, Value& out);
void PopulateSchema(std::shared_ptr<MasterDevice>&, Value& schema);
void PopulateSchema(std::shared_ptr<SlaveDevice>&, Value& schema);

}

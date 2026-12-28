#pragma once

#include <radapter/radapter.hpp>
#include "builtin.hpp"
#include "wire.hpp"

namespace radapter 
{

enum class BinaryCrc
{
    modbus,
};

RAD_DESCRIBE(BinaryCrc) {
    MEMBER("modbus", _::modbus);
}

enum class BinaryProtocol
{
	msgpack,
	text,
};

RAD_DESCRIBE(BinaryProtocol) {
    MEMBER("msgpack", _::msgpack);
    MEMBER("text", _::text);
}

enum class BinaryFraming
{
	slip,
	line,
};

RAD_DESCRIBE(BinaryFraming) {
    MEMBER("slip", _::slip);
    MEMBER("line", _::line);
}

struct BinaryConfig : WorkerConfig {
	BinaryFraming framing;
	BinaryProtocol protocol;
    optional<BinaryCrc> crc;
    optional<wire::Compression> compression;
    WithDefault<int> compression_level = -1;
};

RAD_DESCRIBE(BinaryConfig) {
	PARENT(WorkerConfig);
	RAD_MEMBER(framing);
	RAD_MEMBER(protocol);
    RAD_MEMBER(crc);
    RAD_MEMBER(compression);
    RAD_MEMBER(compression_level);
}

class BinaryWorker : public Worker
{
public:
	BinaryWorker(BinaryConfig const& config, Instance* parent, const char* category);
	~BinaryWorker() override;
protected:
	void ReceiveBinary(vector<uint8_t>& buffer);
	virtual void SendBinary(string_view buffer) = 0;
	void OnMsg(Value const& msg) override;
private:
	struct Impl;
	std::unique_ptr<Impl> d;
};

}

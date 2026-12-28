#include "./binary_worker.hpp"
#include "radapter/json.hpp"
#include "lua.hpp"
#include <json_view/parse.hpp>
#include <json_view/dump.hpp>
#include "slipa.hpp"
#include <algorithm>

using namespace jv;

using namespace radapter;

using ProtoParser = Value(*)(lua_State*, Arena& alloc, string_view frame);
using FramesParser = vector<Value>(*)(Worker* w, vector<uint8_t>& buffer, ProtoParser parser, BinaryConfig const& config);

using ProtoDumper = Bytes(*)(Value const& msg);
using FramesDumper = Bytes(*)(Value const& msg, ProtoDumper intoProto, BinaryConfig const& config);

static uint16_t CRC16_Modbus(const uint8_t *nData, size_t wLength);

static vector<Value> parseSlipFrames(Worker* w, vector<uint8_t>& buffer, ProtoParser fromProto, BinaryConfig const& config) {
	vector<Value> result;
	auto* L = w->LuaState();
	std::vector<uint8_t> recv;
	while (true) {
		auto end = std::find(buffer.begin(), buffer.end(), uint8_t(slipa::END));
		if (end == buffer.end()) return result;
		auto at = size_t(end - buffer.begin());
		try {
			auto src = string_view(reinterpret_cast<char const*>(buffer.data()), at);
			auto err = slipa::Read(src, [&](string_view part) {
				recv.insert(recv.end(), part.begin(), part.end());
			});
			if (err != slipa::NoError) {
				Raise("Error unpacking SLIP frame: {}",
					err == slipa::UnterminatedEscape ? "Unterminated ESC" : "Invalid ESC");
			}
			size_t bodyLen = recv.size();
			if (config.crc) {
				if (recv.size() < 2) {
					Raise("frame is too short for its CRC");
				}
				bodyLen -= 2;
				uint16_t want = uint16_t(recv[bodyLen]) | uint16_t(uint16_t(recv[bodyLen + 1]) << 8);
				uint16_t got = CRC16_Modbus(recv.data(), bodyLen);
				if (got != want) {
					Raise("CRC mismatch: got {:04x}, expected {:04x}", got, want);
				}
			}
			Bytes payload;
			if (config.compression) {
				payload = wire::Uncompress(*config.compression, Bytes(recv.data(), bodyLen));
			}
			DefaultArena alloc;
			auto frame = config.compression
				? string_view(reinterpret_cast<char const*>(payload.data()), payload.size())
				: string_view(reinterpret_cast<char const*>(recv.data()), bodyLen);
			result.push_back(fromProto(L, alloc, frame));
		}
		catch (std::exception& e) {
			w->Error("Error receiving msgpack: {}", e.what());
		}
		recv.clear();
		buffer.erase(buffer.begin(), buffer.begin() + long(at) + 1);
	}
	return result;
}

static Value parseMsgpackProto(lua_State* L, Arena& alloc, string_view frame) {
	auto res = jv::ParseMsgPackInPlace(frame, alloc);
	if (res.consumed != frame.size()) {
		Raise("Not whole msgpack consumed");
	}
	return FromJson(L, res.result);
}

static Value parseTextProto(lua_State* L, Arena&, string_view frame) {
	return Value::From(L, frame);
}

static constexpr size_t MAX_LINE_BYTES = 4096;

static vector<Value> parseLineFrames(Worker* w, vector<uint8_t>& buffer, ProtoParser fromProto, BinaryConfig const&) {
	vector<Value> result;
	auto* L = w->LuaState();
	while (true) {
		auto end = std::find(buffer.begin(), buffer.end(), uint8_t('\n'));
		if (end == buffer.end()) {
			if (buffer.size() > MAX_LINE_BYTES) {
				// No terminator in sight: the sender is misconfigured or the
				// stream is out of sync, and a growing buffer cannot recover.
				w->Error("Dropping {} bytes without a line terminator", buffer.size());
				buffer.clear();
			}
			return result;
		}
		auto at = size_t(end - buffer.begin());
		auto len = at;
		if (len > 0 && buffer[len - 1] == '\r') {
			len--;
		}
		DefaultArena alloc;
		auto line = string_view(reinterpret_cast<char const*>(buffer.data()), len);
		result.push_back(fromProto(L, alloc, line));
		buffer.erase(buffer.begin(), buffer.begin() + long(at) + 1);
	}
}

static Bytes dumpMsgpackProto(Value const& msg) {
	jv::DefaultArena alloc;
	auto json = ToJson(msg, alloc);
	membuff::StringOut<std::vector<uint8_t>> buff;
	DumpMsgPackInto(buff, json);
	return Bytes(buff.Consume());
}

static Bytes dumpTextProto(Value const& msg) {
	if (!msg.IsString()) {
		Raise("protocol \"text\" sends strings only, got {}", msg.TypeName());
	}
	return Bytes(msg.get<string_view>());
}

static uint16_t CRC16_Modbus (const uint8_t *nData, size_t wLength)
{
    static const unsigned wCRCTable[] = {
        0X0000, 0XC0C1, 0XC181, 0X0140, 0XC301, 0X03C0, 0X0280, 0XC241,
        0XC601, 0X06C0, 0X0780, 0XC741, 0X0500, 0XC5C1, 0XC481, 0X0440,
        0XCC01, 0X0CC0, 0X0D80, 0XCD41, 0X0F00, 0XCFC1, 0XCE81, 0X0E40,
        0X0A00, 0XCAC1, 0XCB81, 0X0B40, 0XC901, 0X09C0, 0X0880, 0XC841,
        0XD801, 0X18C0, 0X1980, 0XD941, 0X1B00, 0XDBC1, 0XDA81, 0X1A40,
        0X1E00, 0XDEC1, 0XDF81, 0X1F40, 0XDD01, 0X1DC0, 0X1C80, 0XDC41,
        0X1400, 0XD4C1, 0XD581, 0X1540, 0XD701, 0X17C0, 0X1680, 0XD641,
        0XD201, 0X12C0, 0X1380, 0XD341, 0X1100, 0XD1C1, 0XD081, 0X1040,
        0XF001, 0X30C0, 0X3180, 0XF141, 0X3300, 0XF3C1, 0XF281, 0X3240,
        0X3600, 0XF6C1, 0XF781, 0X3740, 0XF501, 0X35C0, 0X3480, 0XF441,
        0X3C00, 0XFCC1, 0XFD81, 0X3D40, 0XFF01, 0X3FC0, 0X3E80, 0XFE41,
        0XFA01, 0X3AC0, 0X3B80, 0XFB41, 0X3900, 0XF9C1, 0XF881, 0X3840,
        0X2800, 0XE8C1, 0XE981, 0X2940, 0XEB01, 0X2BC0, 0X2A80, 0XEA41,
        0XEE01, 0X2EC0, 0X2F80, 0XEF41, 0X2D00, 0XEDC1, 0XEC81, 0X2C40,
        0XE401, 0X24C0, 0X2580, 0XE541, 0X2700, 0XE7C1, 0XE681, 0X2640,
        0X2200, 0XE2C1, 0XE381, 0X2340, 0XE101, 0X21C0, 0X2080, 0XE041,
        0XA001, 0X60C0, 0X6180, 0XA141, 0X6300, 0XA3C1, 0XA281, 0X6240,
        0X6600, 0XA6C1, 0XA781, 0X6740, 0XA501, 0X65C0, 0X6480, 0XA441,
        0X6C00, 0XACC1, 0XAD81, 0X6D40, 0XAF01, 0X6FC0, 0X6E80, 0XAE41,
        0XAA01, 0X6AC0, 0X6B80, 0XAB41, 0X6900, 0XA9C1, 0XA881, 0X6840,
        0X7800, 0XB8C1, 0XB981, 0X7940, 0XBB01, 0X7BC0, 0X7A80, 0XBA41,
        0XBE01, 0X7EC0, 0X7F80, 0XBF41, 0X7D00, 0XBDC1, 0XBC81, 0X7C40,
        0XB401, 0X74C0, 0X7580, 0XB541, 0X7700, 0XB7C1, 0XB681, 0X7640,
        0X7200, 0XB2C1, 0XB381, 0X7340, 0XB101, 0X71C0, 0X7080, 0XB041,
        0X5000, 0X90C1, 0X9181, 0X5140, 0X9301, 0X53C0, 0X5280, 0X9241,
        0X9601, 0X56C0, 0X5780, 0X9741, 0X5500, 0X95C1, 0X9481, 0X5440,
        0X9C01, 0X5CC0, 0X5D80, 0X9D41, 0X5F00, 0X9FC1, 0X9E81, 0X5E40,
        0X5A00, 0X9AC1, 0X9B81, 0X5B40, 0X9901, 0X59C0, 0X5880, 0X9841,
        0X8801, 0X48C0, 0X4980, 0X8941, 0X4B00, 0X8BC1, 0X8A81, 0X4A40,
        0X4E00, 0X8EC1, 0X8F81, 0X4F40, 0X8D01, 0X4DC0, 0X4C80, 0X8C41,
        0X4400, 0X84C1, 0X8581, 0X4540, 0X8701, 0X47C0, 0X4680, 0X8641,
        0X8201, 0X42C0, 0X4380, 0X8341, 0X4100, 0X81C1, 0X8081, 0X4040
    };

    unsigned nTemp;
    unsigned wCRCWord = 0xFFFF;

    while (wLength--)
    {
        nTemp = (unsigned(*nData++) ^ wCRCWord) & 0xFF;
        wCRCWord >>= 8;
        wCRCWord ^= wCRCTable[nTemp];
    }
    return uint16_t(wCRCWord);

}

static Bytes dumpSlipFrames(Value const& msg, ProtoDumper intoProto, BinaryConfig const& config) {
    auto wrapped = intoProto(msg).bytes;
    if (config.compression) {
        auto sv = string_view(reinterpret_cast<char const*>(wrapped.data()), wrapped.size());
        wrapped = wire::Compress(*config.compression, sv, config.compression_level.value).bytes;
    }
    if (auto crc = config.crc) {
        switch (*crc) {
        case BinaryCrc::modbus: {
            auto c = CRC16_Modbus(wrapped.data(), wrapped.size());
            wrapped.push_back(uint8_t(c & 0xff));
            wrapped.push_back(uint8_t(c >> 8));
            break;
        }
        }
    }
    std::vector<uint8_t> buffer;
    auto src = string_view(reinterpret_cast<char const*>(wrapped.data()), wrapped.size());
    slipa::Write(src, [&](string_view part) {
        buffer.insert(buffer.end(), part.begin(), part.end());
    });
    buffer.push_back(uint8_t(slipa::END));
    return Bytes(std::move(buffer));
}

static Bytes dumpLineFrames(Value const& msg, ProtoDumper intoProto, BinaryConfig const&) {
    auto wrapped = intoProto(msg).bytes;
    if (std::find(wrapped.begin(), wrapped.end(), uint8_t('\n')) != wrapped.end()) {
        // A line frame cannot carry a newline: the receiver would split it.
        Raise("line framing cannot send a payload with a newline in it");
    }
    wrapped.push_back(uint8_t('\n'));
    return Bytes(std::move(wrapped));
}

struct radapter::BinaryWorker::Impl {
	FramesParser framesParser;
	ProtoParser protoParser;

	FramesDumper framesDumper;
	ProtoDumper protoDumper;

    BinaryConfig config;
};

radapter::BinaryWorker::BinaryWorker(BinaryConfig const& config, Instance* parent, const char* category) :
	Worker(parent, config, category),
	d(new Impl)
{
    d->config = config;
    if (config.framing == BinaryFraming::line && (config.compression || config.crc)) {
        // a compressed payload may contain '\n', and a CRC trailer would become part of the line
        Raise("compression and crc require slip framing");
    }
	switch (config.framing)
	{
    case BinaryFraming::slip: {
		d->framesDumper = dumpSlipFrames;
		d->framesParser = parseSlipFrames;
		break;
	}
    case BinaryFraming::line: {
		d->framesDumper = dumpLineFrames;
		d->framesParser = parseLineFrames;
		break;
	}
	}
	switch (config.protocol)
	{
    case BinaryProtocol::msgpack: {
		d->protoDumper = dumpMsgpackProto;
		d->protoParser = parseMsgpackProto;
		break;
	}
    case BinaryProtocol::text: {
		d->protoDumper = dumpTextProto;
		d->protoParser = parseTextProto;
		break;
	}
	}
}

radapter::BinaryWorker::~BinaryWorker()
{
}

void radapter::BinaryWorker::ReceiveBinary(vector<uint8_t>& buffer)
{
	auto msgs = d->framesParser(this, buffer, d->protoParser, d->config);
	for (auto& m : msgs) {
		SendMsg(m);
	}
}

void radapter::BinaryWorker::OnMsg(Value const& msg)
{
    auto frame = d->framesDumper(msg, d->protoDumper, d->config);
    SendBinary(string_view(reinterpret_cast<char const*>(frame.data()), frame.size()));
}

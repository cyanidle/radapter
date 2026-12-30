#pragma once
#include "radapter/radapter.hpp"
#include "../wire.hpp"
#include <mosquitto.h>

namespace radapter::mqtt {

void RegisterMqttServer(Instance* inst);

enum PayloadFormat {
    fmt_json,
    fmt_text,
    fmt_bytes,
};

RAD_DESCRIBE(PayloadFormat) {
    MEMBER("json", fmt_json);
    MEMBER("text", fmt_text);
    MEMBER("bytes", fmt_bytes);
}

struct PubConfig {
    WithDefault<int> qos = 0;
    WithDefault<bool> retain = false;
    optional<PayloadFormat> format;
};

RAD_DESCRIBE(PubConfig) {
    RAD_MEMBER(qos);
    RAD_MEMBER(retain);
    RAD_MEMBER(format);
}

inline bool qosValid(int qos) {
    return qos >= 0 && qos <= 2;
}

struct PublishCall {
    string topic;
    Value payload;
    optional<int> qos;
    optional<bool> retain;
    optional<PayloadFormat> format;
    optional<LuaFunction> callback;
};

inline PublishCall parsePublishCall(vector<Value> const& args) {
    if (args.size() < 2) {
        Raise("Publish(topic, payload[, opts][, callback]): expected at least 2 arguments");
    }
    PublishCall call;
    call.topic = args[0].get<string>();
    if (mosquitto_pub_topic_check(call.topic.c_str()) != MOSQ_ERR_SUCCESS) {
        Raise("invalid publish topic '{}'", call.topic);
    }
    call.payload = args[1];
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i].IsFunction()) {
            call.callback = LuaFunction(args[i]);
        } else if (args[i].IsMap()) {
            for (auto const& opt: args[i].Fields()) {
                if (opt.first == "qos") {
                    call.qos = opt.second.get<int>();
                } else if (opt.first == "retain") {
                    call.retain = opt.second.get<bool>();
                } else if (opt.first == "format") {
                    call.format = ParseAs<PayloadFormat>(opt.second);
                } else {
                    Raise("Publish(...): unknown option '{}'", opt.first);
                }
            }
        } else {
            Raise("Publish(...): opts (arg #{}) must be a table or a function", i + 1);
        }
    }
    return call;
}

inline vector<uint8_t> encodePayload(PayloadFormat format, Value const& v) {
    switch (format) {
    case fmt_json:
        return wire::Encode(wire::json, std::nullopt, v);
    case fmt_text: {
        if (!v.IsString()) {
            Raise("payload must be a string for format 'text', got a {}", v.TypeName());
        }
        auto sv = v.get<string_view>();
        return vector<uint8_t>(sv.begin(), sv.end());
    }
    case fmt_bytes: {
        if (v.IsBytes()) {
            return v.get<Bytes>().bytes;
        }
        if (v.IsString()) {
            auto sv = v.get<string_view>();
            return vector<uint8_t>(sv.begin(), sv.end());
        }
        Raise("payload must be bytes or a string for format 'bytes', got a {}", v.TypeName());
    }
    }
    Raise("unknown payload format");
}

inline std::optional<Value> decodePayload(lua_State* L, PayloadFormat format, string const& data, string& err) {
    switch (format) {
    case fmt_json: {
        vector<uint8_t> bytes(data.begin(), data.end());
        return wire::Decode(L, wire::json, std::nullopt, bytes,
                            [&err](string_view e) { err = string(e); });
    }
    case fmt_text:
        return Value::From(L, string_view(data));
    case fmt_bytes:
        return Value::From(L, Bytes(data.data(), data.size()));
    }
    Raise("unknown payload format");
}

}

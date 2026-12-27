#ifndef RADAPTER_QT_BRIDGE_HPP
#define RADAPTER_QT_BRIDGE_HPP

#include "radapter/radapter.hpp"
#include <QString>
#include <QStringList>
#include <QVariant>

Q_DECLARE_METATYPE(radapter::Worker*)

namespace glua {
void Push(lua_State* L, QVariant const& val);
}

template<> struct fmt::formatter<QString> : fmt::formatter<const char*> {
    template<typename Ctx>
    auto format(QString const& s, Ctx& ctx) const {
        return fmt::formatter<const char*>::format(s.toUtf8().constData(), ctx);
    }
};

namespace radapter {

class Value;
QVariant RADAPTER_API ToQVariant(Value const& v);
Value RADAPTER_API FromQVariant(lua_State* L, QVariant const& v);

// QString <-> UTF-8 string_view helpers that stay on Qt's own (libstdc++-free)
// API side: a Qt library built against libstdc++ has no std::__1 symbols.
inline QString QStringFromUtf8(string_view s) {
    return QString::fromUtf8(s.data(), qsizetype(s.size()));
}

inline string QStringToStd(QString const& s) {
    auto u8 = s.toUtf8();
    return string(u8.constData(), size_t(u8.size()));
}

inline void Parse(QString& out, Value const& conf, TraceFrame const& frame = {}) {
    if (!conf.IsString()) {
        Raise("{}: Could not convert to 'string' from '{}'", frame, TypeNameOf(conf));
    }
    auto s = conf.get<string_view>();
    out = QString::fromUtf8(s.data(), int(s.size()));
}

inline void Parse(QVariant& out, Value const& conf, TraceFrame const&) {
    out = ToQVariant(conf);
}

inline void Parse(QVariantList& out, Value const& conf, TraceFrame const&) {
    out = ToQVariant(conf).toList();
}

inline void Parse(QVariantMap& out, Value const& conf, TraceFrame const&) {
    out = ToQVariant(conf).toMap();
}

inline void Dump(const QString& in, Value& out) {
    auto u8 = in.toUtf8();
    out = Value::From(out.Lua(), string_view(u8.data(), size_t(u8.size())));
}

inline void Dump(const QStringList& in, Value& out) {
    auto L = out.Lua();
    out = Value::List(L);
    for (auto const& s: in) {
        auto u8 = s.toUtf8();
        out.Append(Value::From(L, string_view(u8.data(), size_t(u8.size()))));
    }
}

inline void Dump(const QVariant& in, Value& out) {
    out = FromQVariant(out.Lua(), in);
}

inline void Dump(const QVariantList& in, Value& out) {
    out = FromQVariant(out.Lua(), in);
}

inline void Dump(const QVariantMap& in, Value& out) {
    out = FromQVariant(out.Lua(), in);
}

inline void PopulateSchema(QString&, Value& schema) {
    schema = Value::From(schema.Lua(), string_view("string"));
}

}

#endif //RADAPTER_QT_BRIDGE_HPP

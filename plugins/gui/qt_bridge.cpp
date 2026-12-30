#include "radapter/radapter.hpp"
#include "bridge.hpp"
#include "qt_bridge.hpp"
#include "qt_compat.hpp"
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringDecoder>
#else
#include <QTextCodec>
#endif

using namespace radapter;

static QVariant toQVar(Value const& v);

static bool decodeUtf8(string_view s, QString* out) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QStringDecoder utf8("UTF-8");
    *out = utf8(QByteArrayView(s.data(), static_cast<qsizetype>(s.size())));
    return !utf8.hasError();
#else
    QTextCodec* codec = QTextCodec::codecForName("UTF-8");
    QTextCodec::ConverterState state;
    *out = codec->toUnicode(s.data(), int(s.size()), &state);
    return state.invalidChars == 0;
#endif
}

static QString decodeUtf8(string_view s) {
    QString res;
    if (decodeUtf8(s, &res)) {
        return res;
    }
    return QString::fromLatin1(s.data(), int(s.size()));
}

static QVariant toQVar(Value const& v) {
    switch (v.GetType()) {
    case Value::Type::Table: {
        if (v.IsList()) {
            QVariantList arr;
            for (auto const& item: v.Items()) {
                arr.push_back(toQVar(item));
            }
            return arr;
        }
        QVariantMap map;
        for (auto const& [key, item]: v.Fields()) {
            map.insert(decodeUtf8(key), toQVar(item));
        }
        return map;
    }
    case Value::Type::String: {
        auto s = v.get<string_view>();
        QString res;
        if (decodeUtf8(s, &res)) {
            return res;
        }
        return QByteArray(s.data(), int(s.size()));
    }
    case Value::Type::Bool:
        return v.get<bool>();
    case Value::Type::Number:
        if (v.IsInteger()) {
            return qlonglong(v.get<int64_t>());
        }
        return v.get<double>();
    case Value::Type::Function:
        // the callable stays on the instance thread: QML gets a token it turns into
        // a JS function returning a promise (see gui::MaterializeForQml)
        return QVariant::fromValue(radapter::gui::RegisterLuaCall(v));
    case Value::Type::Bytes: {
        auto b = v.get<Bytes>();
        return QByteArray(reinterpret_cast<char const*>(b.data()), static_cast<int>(b.size()));
    }
    case Value::Type::UserData:
        if (auto* w = WorkerFromLua(v)) {
            return QVariant::fromValue(w);
        }
        Raise("Cannot pass Lua userdata to QML: values crossing to the Qt thread must be plain data");
    default:
        return {};
    }
}

QVariant radapter::ToQVariant(Value const& v) {
    if (!v.IsValid() || v.IsNil()) {
        return {};
    }
    return toQVar(v);
}

static string toUtf8(QString const& s) {
    auto u8 = s.toUtf8();
    return string(u8.constData(), size_t(u8.size()));
}

static Value toLua(lua_State* L, QVariant const& v) {
    switch (gui::VariantTypeId(v)) {
    case QMetaType::QVariantMap: {
        auto out = Value::Map(L);
        auto map = v.toMap();
        for (auto it = map.keyValueBegin(); it != map.keyValueEnd(); ++it) {
            out.Set(toUtf8((*it).first), toLua(L, (*it).second));
        }
        return out;
    }
    case QMetaType::QVariantList: {
        auto out = Value::List(L);
        for (auto const& item: v.toList()) {
            out.Append(toLua(L, item));
        }
        return out;
    }
    case QMetaType::Bool:
        return Value::From(L, v.toBool());
    case QMetaType::QChar:
        return Value::From(L, string_view(toUtf8(QString(v.toChar()))));
    case QMetaType::SChar:
    case QMetaType::Short:
    case QMetaType::Int:
        return Value::From(L, int64_t(v.toInt()));
    case QMetaType::UChar:
    case QMetaType::UShort:
    case QMetaType::UInt:
        return Value::From(L, int64_t(v.toUInt()));
    case QMetaType::LongLong:
        return Value::From(L, int64_t(v.toLongLong()));
    case QMetaType::ULongLong: {
        auto u = v.toULongLong();
        if (u > uint64_t(std::numeric_limits<int64_t>::max())) {
            return Value::From(L, double(u));
        }
        return Value::From(L, int64_t(u));
    }
    case QMetaType::Float:
        return Value::From(L, double(v.toFloat()));
    case QMetaType::Double:
        return Value::From(L, v.toDouble());
    case QMetaType::QString:
        return Value::From(L, string_view(toUtf8(v.toString())));
    case QMetaType::QByteArray: {
        auto ba = v.toByteArray();
        return Value::From(L, Bytes(ba.constData(), size_t(ba.size())));
    }
    case QMetaType::QStringList: {
        auto out = Value::List(L);
        for (auto const& s: v.toStringList()) {
            out.Append(Value::From(L, string_view(toUtf8(s))));
        }
        return out;
    }
    default:
        if (gui::VariantIs<gui::JsFnToken>(v)) {
            // a JS callable becomes a Lua callable returning a promise
            return gui::MakeQtCallable(L, v.value<gui::JsFnToken>().id);
        }
        if (auto w = v.value<Worker*>()) {
            return WorkerToLua(L, w);
        }
        return Value{L};
    }
}

Value radapter::FromQVariant(lua_State* L, QVariant const& v) {
    return toLua(L, v);
}

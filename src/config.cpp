#include "radapter/config.hpp"
#include "builtin.hpp"
#include "worker_impl.hpp"
#include <quuid.h>

using namespace radapter;

string radapter::TypeNameOf(Value const& conf)
{
    return conf.TypeName();
}

string radapter::NumericTypeName(int size, bool isSigned, bool isFloat)
{
    if (isFloat) {
        return size > 4 ? "double" : "float";
    }
    switch (size) {
    case 1: return isSigned ? "qint8" : "uchar";
    case 2: return isSigned ? "short" : "ushort";
    case 4: return isSigned ? "int" : "uint";
    default: return isSigned ? "qlonglong" : "ulong";
    }
}

void radapter::Parse(bool &out, Value const &conf, TraceFrame const& frame) {
    if (!conf.IsBool()) {
        Raise("{}: Could not convert to 'bool' from '{}'", frame, TypeNameOf(conf));
    }
    out = conf.get<bool>();
}

void radapter::Parse(string &out, Value const &conf, TraceFrame const& frame) {
    if (!conf.IsString()) {
        Raise("{}: Could not convert to 'string' from '{}'", frame, TypeNameOf(conf));
    }
    out = conf.get<string>();
}

void radapter::Parse(Bytes &out, Value const &conf, TraceFrame const& frame) {
    if (!conf.IsBytes()) {
        Raise("{}: Could not convert to 'bytes' from '{}'", frame, TypeNameOf(conf));
    }
    out = conf.get<Bytes>();
}

void radapter::Parse(Value &out, Value const &conf, const TraceFrame &)
{
    out = conf;
}

void radapter::Parse(vector<Value> &out, Value const &conf, const TraceFrame &frame)
{
    if (!conf.IsList() && !conf.IsEmptyTable()) {
        Raise("{}: Non-array config passed ({})", frame, TypeNameOf(conf));
    }
    out = conf.Items();
}

void radapter::Parse(QObject *&out, Value const &conf, const TraceFrame &frame)
{
    if (conf.IsNil()) {
        out = nullptr;
        return;
    }
    out = builtin::help::ToQObject(conf);
    if (!out) {
        Raise("{}: Could not convert to object from '{}'", frame, TypeNameOf(conf));
    }
}

void radapter::Parse(LuaFunction &out, Value const &conf, const TraceFrame &frame)
{
    if (!conf.IsFunction()) {
        Raise("{}: Could not convert to 'function' from '{}'", frame, TypeNameOf(conf));
    }
    out = LuaFunction(conf);
}

void radapter::Parse(QUuid &out, Value const &conf, const TraceFrame &frame) {
    if (!conf.IsString()) {
        Raise("{}: Could not convert to 'uuid' from '{}'", frame, TypeNameOf(conf));
    }
    out = QUuid::fromString(QString::fromStdString(conf.get<string>()));
    if (out.isNull()) {
        Raise("{}: Invalid uuid: {}", frame, conf.get<string_view>());
    }
}

void radapter::Dump(const bool& in, Value& out)
{
    out = Value::From(out.Lua(), in);
}

void radapter::Dump(const string& in, Value& out)
{
    out = Value::From(out.Lua(), string_view(in));
}

void radapter::Dump(const Bytes& in, Value& out)
{
    out = Value::From(out.Lua(), in);
}

void radapter::Dump(const Value& in, Value& out)
{
    out = Value::From(out.Lua(), in);
}

void radapter::Dump(const vector<Value>& in, Value& out)
{
    auto L = out.Lua();
    out = Value::List(L);
    for (auto const& item: in) {
        out.Append(item);
    }
}

void radapter::Dump(QObject* in, Value& out)
{
    out = builtin::help::FromQObject(out.Lua(), in);
}

void radapter::Dump(const LuaFunction& in, Value& out)
{
    out = Value::From(out.Lua(), in);
}

void radapter::Dump(const QUuid& in, Value& out)
{
    out = Value::From(out.Lua(), string_view(in.toString(QUuid::WithoutBraces).toStdString()));
}

void radapter::PopulateSchema(bool &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("bool"));
}

void radapter::PopulateSchema(string &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("string"));
}

void radapter::PopulateSchema(Bytes &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("bytes"));
}

void radapter::PopulateSchema(Value &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("any"));
}

void radapter::PopulateSchema(vector<Value> &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("any_list"));
}

void radapter::PopulateSchema(QObject *&, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("custom_object"));
}

void radapter::PopulateSchema(LuaFunction &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("function"));
}

void radapter::PopulateSchema(QUuid &, Value &schema) {
    schema = Value::From(schema.Lua(), string_view("uuid"));
}

#ifndef RADAPTER_HTTP_HANDLER_HPP
#define RADAPTER_HTTP_HANDLER_HPP

#include <QHttpServerRequest>
#include <QHttpServerResponse>

namespace radapter::http
{

//! A native HTTP handler HttpServer can mount on a route in place of a Lua
//! function: one request in, one response out. Handlers derive from QObject so
//! Lua can hold them as ordinary worker objects and their lifetime follows the
//! owner's.
class RADAPTER_API Handler
{
public:
    virtual ~Handler() = default;
    virtual QHttpServerResponse handle(QHttpServerRequest const& request) = 0;
};

}

#endif // RADAPTER_HTTP_HANDLER_HPP

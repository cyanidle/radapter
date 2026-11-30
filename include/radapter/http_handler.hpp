#ifndef RADAPTER_HTTP_HANDLER_HPP
#define RADAPTER_HTTP_HANDLER_HPP

#include <QByteArray>
#include <QList>
#include <QUrl>
#include <QVariantMap>

namespace radapter::http
{

//! One parsed request: what a Lua route receives as a table and what a native
//! handler is called with. Header names are lower-case.
struct RADAPTER_API Request {
    QByteArray method;      //!< "GET", "POST", …
    QByteArray target;      //!< the raw request target ("/path?query")
    QString path;           //!< percent-decoded path, no query
    QUrl url;               //!< the target parsed as a URL
    QVariantMap query;
    QVariantMap headers;
    QByteArray body;
};

//! One response: the status, a content type, extra headers and the body. The
//! server owns framing (Content-Length, Connection, HEAD), so a handler never
//! writes bytes for those.
struct RADAPTER_API Response {
    int status = 200;
    QByteArray contentType{"text/plain; charset=utf-8"};
    QList<QPair<QByteArray, QByteArray>> headers;
    QByteArray body;

    static Response text(QByteArray body, int status = 200)
    {
        Response r;
        r.status = status;
        r.body = std::move(body);
        return r;
    }
};

//! A native handler HttpServer can mount on a route in place of a Lua function:
//! one request in, one response out. Handlers derive from QObject so Lua can
//! hold them as ordinary worker objects and their lifetime follows the owner's.
class RADAPTER_API Handler
{
public:
    virtual ~Handler() = default;
    virtual Response handle(Request const& request) = 0;
};

}

#endif // RADAPTER_HTTP_HANDLER_HPP

#ifndef RADAPTER_HTTP_HANDLER_HPP
#define RADAPTER_HTTP_HANDLER_HPP

#include "radapter/common.hpp"
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct lua_State;

namespace radapter {
class Value;
}

namespace radapter::http
{

//! One parsed request: what a Lua route receives as a table and what a native
//! handler is called with. Header names are lower-case.
struct RADAPTER_API Request {
    std::string method;     //!< "GET", "POST", …
    std::string target;     //!< the raw request target ("/path?query")
    std::string path;       //!< percent-decoded path, no query
    std::string url;        //!< the target as sent
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;
    std::string body;
};

//! One response: the status, a content type, extra headers and the body. The
//! server owns framing (Content-Length, Connection, HEAD), so a handler never
//! writes bytes for those.
struct RADAPTER_API Response {
    int status = 200;
    std::string contentType{"text/plain; charset=utf-8"};
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    static Response text(std::string body, int status = 200)
    {
        Response r;
        r.status = status;
        r.body = std::move(body);
        return r;
    }
};

//! A native handler HttpServer can mount on a route in place of a Lua function:
//! one request in, one response out. Box it for Lua with LuaHandler().
class RADAPTER_API Handler
{
public:
    virtual ~Handler() = default;
    virtual Response handle(Request const& request) = 0;
};

//! Box a native handler as a Lua value; Route() unwraps it and keeps it alive.
Value RADAPTER_API LuaHandler(lua_State* L, std::shared_ptr<Handler> handler);
std::shared_ptr<Handler> RADAPTER_API ToLuaHandler(Value const& v);

}

#endif // RADAPTER_HTTP_HANDLER_HPP

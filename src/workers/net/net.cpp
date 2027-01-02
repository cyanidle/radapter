#include "net.hpp"
#include "builtin.hpp"
#include "../../uv.hpp"
#include <cstring>
#include <memory>

namespace radapter::net {

struct ResolveReq {
    uv_getaddrinfo_t req{};
    std::shared_ptr<fut::Promise<std::pair<vector<SockAddr>, string>>> prom;
};

static void onResolved(uv_getaddrinfo_t* req, int status, addrinfo* res) {
    auto* r = static_cast<ResolveReq*>(req->data);
    auto prom = std::move(r->prom);
    delete r;
    std::pair<vector<SockAddr>, string> out;
    if (status < 0) {
        out.second = uv_strerror(status);
        (*prom)(std::move(out));
        return;
    }
    for (auto* ai = res; ai; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) {
            continue;
        }
        SockAddr a;
        a.len = int(ai->ai_addrlen);
        std::memcpy(&a.ss, ai->ai_addr, size_t(a.len));
        out.first.push_back(a);
    }
    uv_freeaddrinfo(res);
    if (out.first.empty()) {
        out.second = "no IPv4 or IPv6 address";
    }
    (*prom)(std::move(out));
}

vector<SockAddr> Resolve(Loop* loop, string const& host, unsigned port, int socktype, bool passive, string* error) {
    string node = host;
    if (node.size() > 1 && node.front() == '[' && node.back() == ']') {
        node = node.substr(1, node.size() - 2);
    }
    if (node.empty()) {
        if (!passive) {
            if (error) {
                *error = "empty host";
            }
            return {};
        }
    } else {
        SockAddr a;
        a.len = sizeof(sockaddr_in);
        if (uv_ip4_addr(node.c_str(), int(port), reinterpret_cast<sockaddr_in*>(&a.ss)) == 0) {
            return {a};
        }
        a = {};
        a.len = sizeof(sockaddr_in6);
        if (uv_ip6_addr(node.c_str(), int(port), reinterpret_cast<sockaddr_in6*>(&a.ss)) == 0) {
            return {a};
        }
    }
    auto prom = std::make_shared<fut::Promise<std::pair<vector<SockAddr>, string>>>();
    auto future = prom->GetFuture();
    auto* r = new ResolveReq;
    r->prom = prom;
    r->req.data = r;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = socktype;
    hints.ai_flags = passive ? AI_PASSIVE : 0;
    auto portStr = std::to_string(port);
    int rc = uv_getaddrinfo(UvLoop(loop), &r->req, &onResolved,
                            node.empty() ? nullptr : node.c_str(), portStr.c_str(), &hints);
    if (rc < 0) {
        delete r;
        if (error) {
            *error = uv_strerror(rc);
        }
        return {};
    }
    auto out = Await(std::move(future));
    if (out.first.empty() && error) {
        *error = out.second;
    }
    return out.first;
}

string FormatAddr(sockaddr const* sa) {
    char ip[INET6_ADDRSTRLEN + 1]{};
    if (sa->sa_family == AF_INET) {
        auto const* a = reinterpret_cast<sockaddr_in const*>(sa);
        uv_ip4_name(a, ip, sizeof(ip));
        return fmt::format("{}:{}", ip, ntohs(a->sin_port));
    }
    if (sa->sa_family == AF_INET6) {
        auto const* a = reinterpret_cast<sockaddr_in6 const*>(sa);
        uv_ip6_name(a, ip, sizeof(ip));
        return fmt::format("[{}]:{}", ip, ntohs(a->sin6_port));
    }
    return "?";
}

}

void radapter::builtin::workers::net(radapter::Instance* inst) {
    net::RegisterTcp(inst);
    net::RegisterUdp(inst);
}

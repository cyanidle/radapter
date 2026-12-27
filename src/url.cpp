#include "radapter/utils.hpp"
#include "radapter/logs.hpp"
#include <boost/url.hpp>
#include <boost/url/parse.hpp>

namespace radapter {

namespace {

namespace urls = boost::urls;

urls::url_view parseAbsolute(string_view url) {
    auto res = urls::parse_uri(url);
    if (!res) {
        Raise("invalid url '{}': {}", url, res.error().message());
    }
    return *res;
}

}

struct Url::Impl {
    urls::url url;
};

Url::Url() : impl(std::make_unique<Impl>()) {}

Url::Url(string_view url) : impl(std::make_unique<Impl>()) {
    impl->url = parseAbsolute(url);
}

Url::Url(Url const& other) : impl(std::make_unique<Impl>(*other.impl)) {}

Url::Url(Url&& other) noexcept = default;

Url& Url::operator=(Url const& other) {
    if (this != &other) {
        impl = other.impl ? std::make_unique<Impl>(*other.impl) : std::make_unique<Impl>();
    }
    return *this;
}

Url& Url::operator=(Url&& other) noexcept = default;

Url::~Url() = default;

bool Url::Valid() const {
    return impl->url.has_scheme();
}

string Url::Scheme() const {
    return string(impl->url.scheme());
}

bool Url::Secure() const {
    return impl->url.scheme_id() == urls::scheme::https || impl->url.scheme_id() == urls::scheme::wss;
}

string Url::Host() const {
    return string(impl->url.host_address());
}

string Url::HostHeader() const {
    string out(impl->url.encoded_host());
    if (Port() != urls::default_port(impl->url.scheme_id())) {
        out += ":" + std::to_string(Port());
    }
    return out;
}

uint16_t Url::Port() const {
    if (impl->url.has_port()) {
        return impl->url.port_number();
    }
    return urls::default_port(impl->url.scheme_id());
}

string Url::Target() const {
    auto target = impl->url.encoded_target();
    if (target.empty()) {
        return "/";
    }
    return string(target);
}

string Url::String() const {
    return string(impl->url.buffer());
}

Url Url::Resolve(Url const& base, string_view ref) {
    if (!base.Valid()) {
        Raise("cannot resolve '{}': base url is empty", ref);
    }
    auto refView = urls::parse_uri_reference(ref);
    if (!refView) {
        Raise("invalid url '{}': {}", ref, refView.error().message());
    }
    Url out;
    auto res = urls::resolve(base.impl->url, *refView, out.impl->url);
    if (!res) {
        Raise("cannot resolve '{}' against '{}': {}", ref, base.String(), res.error().message());
    }
    return out;
}

}

#pragma once
#include "radapter/common.hpp"
#include <memory>

namespace radapter {

class Url {
public:
    Url();
    explicit Url(string_view url);

    Url(Url const& other);
    Url(Url&& other) noexcept;
    Url& operator=(Url const& other);
    Url& operator=(Url&& other) noexcept;
    ~Url();

    bool Valid() const;
    string Scheme() const;
    bool Secure() const;
    string Host() const;
    string HostHeader() const;
    uint16_t Port() const;
    string Target() const;
    string String() const;

    static Url Resolve(Url const& base, string_view ref);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}

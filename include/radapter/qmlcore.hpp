#ifndef RADAPTER_QMLCORE_HPP
#define RADAPTER_QMLCORE_HPP

#include "radapter/common.hpp"

//! A QML-to-JS compiler and runtime for the engine's own pages.
//!
//! The architecture is inspired by pureqml/qmlcore (/home/alexej/repos/gaz_cart/web
//! used its Python toolchain for the browser GUI): a component file compiles into a
//! JS factory, a small runtime instantiates it against the DOM, and the model comes
//! from the engine. This implementation is C++ inside the engine and covers only the
//! subset the shared panels use, so the Python toolchain is not needed at all — the
//! engine compiles and serves the page itself.
namespace radapter::qmlcore
{

//! Compile one QML component of the shared subset into a JS factory module:
//!   __qc.def("<name>", function(__qc, node) { ... return node; });
//! Raises with "name:line: message" on a syntax error.
string RADAPTER_API Compile(string const& source, string const& name);

//! Compile a page: the entry file plus every component reachable through its
//! `import "<dir>"` lines (recursively), each file compiled into its own
//! factory named after the file. That is what lets a page reuse the shared
//! `ui/` sources — the same files the desktop windows import.
string RADAPTER_API CompilePage(string const& path);

//! The JS runtime the compiled modules need: the component registry, node
//! properties, bindings, signals and the radapter view bridge (`qmlcore/runtime.js`
//! in Qt resources). Served next to the compiled module.
string RADAPTER_API RuntimeSource();

}

#endif // RADAPTER_QMLCORE_HPP

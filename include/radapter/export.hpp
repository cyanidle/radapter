#pragma once

#include "radapter_info.hpp"

#if !defined(RADAPTER_API)
#  if defined(_WIN32)
#    if defined(RADAPTER_STATIC)
#      define RADAPTER_API
#    elif defined(RADAPTER_BUILDING)
#      define RADAPTER_API __declspec(dllexport)
#    else
#      define RADAPTER_API __declspec(dllimport)
#    endif
#  else
#    define RADAPTER_API __attribute__((visibility("default")))
#  endif
#endif

// Entry points defined by a plugin itself (never imported): dllimport on a
// definition is an error, so this is unconditionally an export.
#if defined(_WIN32)
#  define RADAPTER_PLUGIN_EXPORT __declspec(dllexport)
#else
#  define RADAPTER_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

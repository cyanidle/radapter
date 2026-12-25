#pragma once

#if !defined(RADAPTER_API)
#  if defined(RADAPTER_STATIC)
#    define RADAPTER_API
#  elif defined(_WIN32)
#    ifdef RADAPTER_BUILDING
#      define RADAPTER_API __declspec(dllexport)
#    else
#      define RADAPTER_API __declspec(dllimport)
#    endif
#  else
#    define RADAPTER_API __attribute__((visibility("default")))
#  endif
#endif

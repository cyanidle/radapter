#include "radapter/worker.hpp"

extern "C" void radapter_zz_dep();

RADAPTER_PLUGIN_CATEGORY(radapter_zz_bad, "radapter_zz_bad", "gui") {
    radapter_zz_dep();
}

#pragma once

namespace radapter {

// Registers the executable's SDK symbols with solo's static provider registry,
// the provider behind the libradapter-sdk.so soname for solo-loaded plugins.
void RegisterExeSymbols();

}

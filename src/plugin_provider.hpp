#pragma once

namespace radapter {

// Registers the executable's exported symbols with solo's static provider
// registry so loaded plugin DSOs can resolve the SDK and libc symbols that are
// statically linked into the executable.
void RegisterExeSymbols();

}

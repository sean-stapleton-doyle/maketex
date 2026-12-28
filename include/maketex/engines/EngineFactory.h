#pragma once

#include "maketex/EngineArguments.h"
#include "maketex/EngineBase.h"
#include "maketex/engines/EngineKind.h"

#include <memory>

namespace maketex {

// Constructs the engine for kind. Total: every EngineKind yields an engine.
// The engine runs through runner (empty: spawn directly).
std::unique_ptr<EngineBase> createEngine(EngineKind kind,
    EngineArguments arguments = { }, ProcessRunner runner = { });

} // namespace maketex

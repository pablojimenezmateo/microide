#pragma once

#include <string_view>

#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

inline constexpr std::string_view kWidestKindLetter = "m";

std::string_view CompletionKindLetter(CompletionKind kind);
std::string_view SymbolKindLetter(std::string_view symbol_kind);

}

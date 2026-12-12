#include "workspace/render/KindLetter.h"

#include <array>
#include <utility>

namespace microide::workspace {

namespace {

CompletionKind SymbolKindToCompletionKind(std::string_view symbol_kind) {
  static constexpr std::array<std::pair<std::string_view, CompletionKind>, 19> kKinds{{
      {"method", CompletionKind::Method},       {"constructor", CompletionKind::Method},
      {"operator", CompletionKind::Method},     {"function", CompletionKind::Function},
      {"variable", CompletionKind::Variable},   {"constant", CompletionKind::Variable},
      {"field", CompletionKind::Variable},      {"property", CompletionKind::Variable},
      {"enum-member", CompletionKind::Variable}, {"event", CompletionKind::Variable},
      {"key", CompletionKind::Variable},        {"class", CompletionKind::Type},
      {"struct", CompletionKind::Type},         {"interface", CompletionKind::Type},
      {"enum", CompletionKind::Type},           {"type-parameter", CompletionKind::Type},
      {"namespace", CompletionKind::Type},      {"module", CompletionKind::Type},
      {"package", CompletionKind::Type},
  }};
  for (const auto& [name, kind] : kKinds) {
    if (name == symbol_kind) {
      return kind;
    }
  }
  return CompletionKind::Other;
}

}

std::string_view CompletionKindLetter(CompletionKind kind) {
  switch (kind) {
    case CompletionKind::Method:
      return "m";
    case CompletionKind::Function:
      return "f";
    case CompletionKind::Variable:
      return "v";
    case CompletionKind::Type:
      return "t";
    case CompletionKind::Keyword:
      return "k";
    case CompletionKind::Snippet:
      return "s";
    case CompletionKind::Other:
      break;
  }
  return "·";
}

std::string_view SymbolKindLetter(std::string_view symbol_kind) {
  return symbol_kind.empty() ? std::string_view{} : CompletionKindLetter(SymbolKindToCompletionKind(symbol_kind));
}

}

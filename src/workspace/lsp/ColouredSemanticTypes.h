#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include "editor/SyntaxHighlighter.h"

namespace microide::workspace {

struct ColouredSemanticType {
  std::string_view name;
  editor::SyntaxTokenKind kind;
};

inline constexpr std::array kColouredSemanticTypes = {
    ColouredSemanticType{"keyword", editor::SyntaxTokenKind::Keyword},
    ColouredSemanticType{"modifier", editor::SyntaxTokenKind::Keyword},
    ColouredSemanticType{"type", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"class", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"struct", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"interface", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"enum", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"typeParameter", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"namespace", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"concept", editor::SyntaxTokenKind::Type},
    ColouredSemanticType{"string", editor::SyntaxTokenKind::String},
    ColouredSemanticType{"comment", editor::SyntaxTokenKind::Comment},
    ColouredSemanticType{"number", editor::SyntaxTokenKind::Number},
    ColouredSemanticType{"macro", editor::SyntaxTokenKind::Preprocessor},
    ColouredSemanticType{"operator", editor::SyntaxTokenKind::Operator},
    ColouredSemanticType{"enumMember", editor::SyntaxTokenKind::Constant},
};

inline editor::SyntaxTokenKind SyntaxKindForSemanticType(std::string_view name) {
  const auto type = std::ranges::find(kColouredSemanticTypes, name, &ColouredSemanticType::name);
  return type == kColouredSemanticTypes.end() ? editor::SyntaxTokenKind::Plain : type->kind;
}

}

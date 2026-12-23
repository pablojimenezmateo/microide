#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <system_error>

#include "project/FileWriteGate.h"

namespace microide::mobile {

struct NoteRewrite {
  enum class Outcome : std::uint8_t { Saved, Declined, Unreadable, Failed };
  Outcome outcome = Outcome::Failed;
  std::string text;
  std::error_code error;
};

using NoteEdit = std::function<std::optional<std::string>(const std::optional<std::string>& current)>;

[[nodiscard]] NoteRewrite RewriteNote(project::FileWriteGate& gate, const std::filesystem::path& note,
                                      const NoteEdit& edit);

}

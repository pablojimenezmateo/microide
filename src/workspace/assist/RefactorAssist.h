#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "editor/EditTypes.h"
#include "workspace/assist/AssistHost.h"

namespace microide::workspace {

struct CaretSymbol {
  std::string name;
  editor::SelectionRange range;
};

struct RenameReach {
  std::size_t references = 0;
  std::size_t files = 0;
};

std::string RenameReachText(RenameReach reach);

class RefactorAssist {
 public:
  explicit RefactorAssist(AssistHost& host) : host_(host) {}

  bool FormatActiveDocument(std::string* error_message = nullptr);
  void PrepareRenameForCursor(std::function<void(bool, std::string)> prepared,
                              std::function<void(RenameReach)> reached);
  CaretSymbol SymbolAtCursor() const;
  bool RenameSymbol(const std::string& new_name, std::string* error_message = nullptr);

 private:
  void ApplyFormattingResult(const std::filesystem::path& request_path, std::uint64_t revision,
                             LspResult<std::vector<LspClient::TextEdit>> edits);
  void ApplyRenameResult(const std::filesystem::path& request_path, const std::string& new_name,
                         const LspClient& client, std::uint64_t revision,
                         LspResult<LspClient::WorkspaceEdit> edit);
  void RequestRenameReach(LspClient& client, const std::filesystem::path& request_path, LspClient::Position position,
                          std::uint64_t prompt,
                          std::function<void(RenameReach)> reached);

  AssistHost& host_;
  std::uint64_t rename_prompts_ = 0;
};

}

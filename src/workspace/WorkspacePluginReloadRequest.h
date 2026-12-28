#pragma once

#include <filesystem>

namespace microide::workspace {

struct PluginReloadRequest {
  bool syntax_definitions = true;
  bool open_lsp_documents = false;
  bool announce = false;
};

class OwedPluginReload {
 public:
  PluginReloadRequest Join(const std::filesystem::path& project_root, const PluginReloadRequest& request) {
    if (project_root != project_root_) {
      project_root_ = project_root;
      owed_ = kNothing;
    }
    owed_.syntax_definitions = owed_.syntax_definitions || request.syntax_definitions;
    owed_.open_lsp_documents = owed_.open_lsp_documents || request.open_lsp_documents;
    owed_.announce = owed_.announce || request.announce;
    return owed_;
  }

  void Settle() { owed_ = kNothing; }

 private:
  static constexpr PluginReloadRequest kNothing{
      .syntax_definitions = false, .open_lsp_documents = false, .announce = false};

  std::filesystem::path project_root_;
  PluginReloadRequest owed_ = kNothing;
};

}

#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestSupport.h"
#include "plugin/PluginHost.h"

namespace microide::tests {

inline bool SnapshotSidebar(plugin::PluginHost& host, std::string_view id,
                            std::vector<plugin::PluginHost::SidebarItem>* items, std::string* error) {
  bool delivered = false;
  bool ok = false;
  host.SnapshotSidebarAsync(std::string(id),
                            [&](bool answered, std::vector<plugin::PluginHost::SidebarItem> rows, std::string why) {
                              delivered = true;
                              ok = answered;
                              *items = std::move(rows);
                              *error = std::move(why);
                            });
  Expect(delivered, "a host without a worker answers at once");
  return ok;
}

inline bool RunSidebarAction(plugin::PluginHost& host, plugin::PluginHost::SidebarAction action, std::string_view id,
                             const plugin::PluginHost::SidebarItem& item, std::string* error) {
  bool delivered = false;
  bool done = false;
  host.RunSidebarActionAsync(action, std::string(id), item, [&](bool ok, std::string why) {
    delivered = true;
    done = ok;
    *error = std::move(why);
  });
  Expect(delivered, "a host without a worker answers at once");
  return done;
}

inline bool QueryHover(plugin::PluginHost& host, const std::filesystem::path& path, std::size_t line,
                       std::size_t column, plugin::PluginHost::HoverResult* result) {
  bool delivered = false;
  bool ok = false;
  host.QueryHoverAsync(path, line, column, [&](bool answered, plugin::PluginHost::HoverResult hover) {
    delivered = true;
    ok = answered;
    *result = std::move(hover);
  });
  Expect(delivered, "a host without a worker answers at once");
  return ok;
}

inline std::vector<plugin::PluginHost::CompletionCandidate> QueryCompletions(
    plugin::PluginHost& host, std::string_view language_id, const std::filesystem::path& path, std::size_t line,
    std::size_t column, std::string_view trigger_character, std::string* error) {
  bool delivered = false;
  std::vector<plugin::PluginHost::CompletionCandidate> result;
  host.QueryCompletionsAsync(
      std::string(language_id), path, line, column, std::string(trigger_character),
      [&](std::vector<plugin::PluginHost::CompletionCandidate> items, std::string why) {
        delivered = true;
        result = std::move(items);
        *error = std::move(why);
      });
  Expect(delivered, "a host without a worker answers at once");
  return result;
}

inline std::vector<plugin::PluginHost::CodeActionCandidate> QueryCodeActions(
    plugin::PluginHost& host, std::string_view language_id, const std::filesystem::path& path,
    std::size_t start_line, std::size_t start_column, std::size_t end_line, std::size_t end_column,
    std::string* error) {
  bool delivered = false;
  std::vector<plugin::PluginHost::CodeActionCandidate> result;
  host.QueryCodeActionsAsync(
      std::string(language_id), path, start_line, start_column, end_line, end_column,
      [&](std::vector<plugin::PluginHost::CodeActionCandidate> items, std::string why) {
        delivered = true;
        result = std::move(items);
        *error = std::move(why);
      });
  Expect(delivered, "a host without a worker answers at once");
  return result;
}

inline bool QuerySignatureHelp(plugin::PluginHost& host, std::string_view language_id,
                               const std::filesystem::path& path, std::size_t line, std::size_t column,
                               plugin::PluginHost::SignatureHelpResult* result, std::string* error) {
  bool delivered = false;
  bool ok = false;
  host.QuerySignatureHelpAsync(
      std::string(language_id), path, line, column,
      [&](bool answered, plugin::PluginHost::SignatureHelpResult help, std::string why) {
        delivered = true;
        ok = answered;
        *result = std::move(help);
        *error = std::move(why);
      });
  Expect(delivered, "a host without a worker answers at once");
  return ok;
}

inline std::vector<plugin::PluginHost::DocumentSymbolNode> QueryDocumentSymbols(
    plugin::PluginHost& host, std::string_view language_id, const std::filesystem::path& path, std::string* error) {
  bool delivered = false;
  std::vector<plugin::PluginHost::DocumentSymbolNode> result;
  host.QueryDocumentSymbolsAsync(
      std::string(language_id), path, "test",
      [&](std::vector<plugin::PluginHost::DocumentSymbolNode> items, std::string why) {
        delivered = true;
        result = std::move(items);
        *error = std::move(why);
      });
  Expect(delivered, "a host without a worker answers at once");
  return result;
}

}

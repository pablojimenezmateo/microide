#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <utility>
#include <memory>
#include <string>
#include <vector>

#include "workspace/assist/AssistHost.h"
#include "workspace/assist/AssistProviderMerge.h"
#include "workspace/assist/ReferenceListing.h"

namespace microide::workspace {

struct AssistServiceTestAccess;

class NavigationAssist {
 public:
  struct Port {
    std::function<bool(const std::filesystem::path&)> open_file_in_new_tab;
    std::function<bool(const std::filesystem::path&, std::function<void()> then)> open_file_then;
    std::function<void(std::string_view channel_id)> show_listing;
    std::function<void(reference_listing::Request request,
                       std::function<void(std::vector<std::string>)> deliver)>
        render_listing;
  };

  explicit NavigationAssist(AssistHost& host) : host_(host) {}
  void Configure(Port port) { port_ = std::move(port); }

  bool GoToDefinition(std::string* error_message = nullptr);
  bool GoToTypeDefinition(std::string* error_message = nullptr);
  bool GoToImplementation(std::string* error_message = nullptr);
  bool GoToDeclaration(std::string* error_message = nullptr);
  bool FindReferences(std::string* error_message = nullptr);

  struct WorkspaceSymbolHit {
    std::string name;
    std::string container;
    std::filesystem::path path;
    std::size_t line = 0;
    int character = 0;
  };
  using WorkspaceSymbolsReady = std::function<void(std::vector<WorkspaceSymbolHit>)>;
  bool QueryWorkspaceSymbols(const std::string& query, WorkspaceSymbolsReady deliver,
                             std::string* error_message = nullptr);
  void OpenWorkspaceSymbol(const std::filesystem::path& path, std::size_t line, int character);

  bool ShowCallHierarchy(bool incoming, std::string* error_message = nullptr);

  friend struct AssistServiceTestAccess;

 private:
  struct Merge {
    assist_merge::TwoSourceState sources;
    lsp_encoding::PositionEncoding lsp_encoding = lsp_encoding::PositionEncoding::Utf8;
    std::vector<plugin::PluginHost::LocationResult> plugin_locations;
    std::vector<LspClient::Location> lsp_locations;
    std::string language_id;
    std::string symbol;
    bool acted = false;
    std::uint64_t generation = 0;
  };

  enum class LocationQuery { Definition, References };
  bool QueryLocations(LocationQuery query, std::string* error_message);
  void ResolveDefinition(const std::shared_ptr<Merge>& merge,
                         const std::filesystem::path& request_path);
  void PublishReferences(const std::shared_ptr<Merge>& merge,
                         const std::filesystem::path& request_path);

  enum class LspNavigationKind { TypeDefinition, Implementation, Declaration };
  bool GoToLspNavigation(LspNavigationKind kind, std::string* error_message);

  void OpenThen(const std::filesystem::path& path, std::function<void()> then);
  void NavigateToPluginLocation(const plugin::PluginHost::LocationResult& location);
  void NavigateToLspLocation(const LspClient::Location& location,
                             lsp_encoding::PositionEncoding encoding);

  reference_listing::Entry ReferenceEntry(const std::filesystem::path& path, std::size_t line,
                                          reference_listing::Column column,
                                          bool separator_after) const;
  void PublishListing(const char* channel_id, const char* channel_title,
                      reference_listing::Request request,
                      std::function<bool()> still_current);

  AssistHost& host_;
  Port port_;
  std::uint64_t navigation_generation_ = 0;
  std::uint64_t references_generation_ = 0;
  std::uint64_t workspace_symbol_generation_ = 0;
  lsp_encoding::PositionEncoding workspace_symbol_encoding_ = lsp_encoding::PositionEncoding::Utf16;
  std::uint64_t call_hierarchy_generation_ = 0;
};

}

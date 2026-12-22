#include "workspace/assist/SignatureHelpAssist.h"

#include <optional>
#include <utility>

#include "workspace/FileUri.h"
#include "workspace/SettingFlags.h"
#include "workspace/lsp/LspFeatureFlags.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "util/ErrorOut.h"

namespace microide::workspace {

namespace {

std::string ComposeSignatureDocumentation(std::string_view parameter_label,
                                          std::string_view parameter_documentation,
                                          std::string_view signature_documentation) {
  std::string documentation(parameter_label);
  if (!parameter_documentation.empty()) {
    if (!documentation.empty()) {
      documentation += " — ";
    }
    documentation += parameter_documentation;
  }
  if (!signature_documentation.empty()) {
    if (!documentation.empty()) {
      documentation += "\n";
    }
    documentation += signature_documentation;
  }
  return documentation;
}

std::size_t ActiveIndex(int index, std::size_t count) {
  return index >= 0 && static_cast<std::size_t>(index) < count ? static_cast<std::size_t>(index)
                                                                : 0;
}

template <typename Parameters>
void LocateActiveParameter(SignatureHelpView& view, const Parameters& parameters, std::size_t active) {
  const std::size_t paren = view.label.find('(');
  std::size_t from = paren == std::string::npos ? 0 : paren + 1;
  for (std::size_t i = 0; i <= active; ++i) {
    const std::string& name = parameters[i].label;
    const std::size_t at = name.empty() ? std::string::npos : view.label.find(name, from);
    if (at == std::string::npos) {
      return;
    }
    from = at + name.size();
    if (i == active) {
      view.active_begin = at;
      view.active_end = from;
    }
  }
}

template <typename Signatures>
std::optional<SignatureHelpView> LowerSignature(const Signatures& signatures, int active_signature,
                                                int fallback_active_parameter) {
  if (signatures.empty()) {
    return std::nullopt;
  }
  const std::size_t index = ActiveIndex(active_signature, signatures.size());
  const auto& signature = signatures[index];
  SignatureHelpView view;
  view.label = signature.label;
  if (signatures.size() > 1) {
    view.position = std::to_string(index + 1) + " of " + std::to_string(signatures.size());
  }
  const int active_parameter =
      signature.active_parameter >= 0 ? signature.active_parameter : fallback_active_parameter;
  if (active_parameter >= 0 && static_cast<std::size_t>(active_parameter) < signature.parameters.size()) {
    const auto& parameter = signature.parameters[static_cast<std::size_t>(active_parameter)];
    LocateActiveParameter(view, signature.parameters, static_cast<std::size_t>(active_parameter));
    view.documentation =
        ComposeSignatureDocumentation(parameter.label, parameter.documentation, signature.documentation);
  } else {
    view.documentation = ComposeSignatureDocumentation({}, {}, signature.documentation);
  }
  return view;
}

std::optional<SignatureHelpView> LowerPluginSignature(const plugin::PluginHost::SignatureHelpResult& result) {
  return LowerSignature(result.signatures, result.active_signature, -1);
}

std::optional<SignatureHelpView> LowerLspSignature(const LspClient::SignatureHelp& help) {
  return LowerSignature(help.signatures, help.active_signature, help.active_parameter);
}

}

bool SignatureHelpAssist::Show(std::string* error_message) {
  util::ClearError(error_message);
  editor::TextViewport* viewport = host_.RequireActiveEditableViewport(error_message);
  if (viewport == nullptr) {
    return false;
  }
  Request(*viewport, false);
  return true;
}

bool SignatureHelpAssist::IsTrigger(editor::TextViewport& viewport, char c) const {
  const AssistHost::Operations& ops = host_.ops();
  if (LspFeatureEnabled(ops.get_setting_value, "lsp.signature_help.enabled")) {
    if (LspClient* client = ops.lsp_client_for_viewport(viewport, nullptr);
        client != nullptr && client->IsSignatureHelpTriggerCharacter(c)) {
      return true;
    }
  }
  const plugin::PluginHost::ContributedLanguageProvider* provider =
      host_.plugins().Host().FindLanguageProvider(
          plugin::PluginHost::ContributedLanguageProvider::Kind::SignatureHelp,
          viewport.language_id());
  return provider != nullptr && provider->trigger_characters.find(c) != std::string::npos;
}

void SignatureHelpAssist::AfterTyping(std::string_view typed) {
  const AssistHost::Operations& ops = host_.ops();
  editor::TextViewport* viewport = ops.active_editable_viewport();
  if (typed.size() != 1 || viewport == nullptr || viewport->path().empty() ||
      viewport->has_multiple_carets() ||
      !SettingFlagEnabled(ops.get_setting_value("editor.parameterHints"),
                          true)) {
    return;
  }
  const bool showing = port_.signature_help_showing && port_.signature_help_showing();
  if (!showing && !IsTrigger(*viewport, typed.front())) {
    return;
  }
  if (showing && typed.front() == ')' && ops.lsp_client_for_viewport(*viewport, nullptr) == nullptr) {
    port_.show_signature_help({});
    return;
  }
  if (showing && port_.anchor_signature_help_at_caret) {
    port_.anchor_signature_help_at_caret();
  }
  Request(*viewport, showing);
}

void SignatureHelpAssist::Request(editor::TextViewport& viewport, bool follows_open_hints) {
  const std::string language_id = viewport.language_id();
  const std::filesystem::path request_path = viewport.path();
  const std::size_t request_line = viewport.cursor_line();
  const std::size_t request_column = viewport.cursor_column();

  auto merge = std::make_shared<Merge>();
  merge->generation = ++request_generation_;
  merge->follows_open_hints = follows_open_hints;

  const AssistHost::Operations& ops = host_.ops();
  LspClient* client = ops.lsp_client_for_viewport(viewport, nullptr);
  merge->sources.lsp_authoritative = client != nullptr;
  if (client != nullptr) {
    ops.ensure_lsp_document_open(viewport, *client, language_id);
    ops.begin_tracked_lsp_request();
    const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
    client->RequestSignatureHelpAsync(
        FileUriForPath(request_path),
        ByteColumnToLspPosition(viewport, request_line, request_column, encoding),
        [this, request_path, merge](LspResult<LspClient::SignatureHelp> help) {
          host_.ops().finish_tracked_lsp_request();
          merge->sources.lsp_pending = false;
          if (help.has_value()) {
            if (auto lowered = LowerLspSignature(*help)) {
              merge->lsp_has = true;
              merge->lsp = std::move(*lowered);
            }
          }
          Resolve(merge, request_path);
        });
  } else {
    merge->sources.lsp_pending = false;
  }

  host_.plugins().Host().QuerySignatureHelpAsync(
      language_id, request_path, request_line + 1, request_column + 1,
      [this, request_path, merge](bool resolved, plugin::PluginHost::SignatureHelpResult result,
                                  std::string ) {
        merge->sources.plugin_pending = false;
        if (resolved) {
          if (auto lowered = LowerPluginSignature(result)) {
            merge->plugin_has = true;
            merge->plugin = std::move(*lowered);
          }
        }
        Resolve(merge, request_path);
      });
}

void SignatureHelpAssist::Resolve(const std::shared_ptr<Merge>& merge,
                                  const std::filesystem::path& request_path) {
  if (merge->acted) {
    return;
  }
  if (merge->generation != request_generation_ || host_.IsStale(request_path)) {
    return;
  }
  const assist_merge::NavChoice choice = assist_merge::ChooseNavigation(
      merge->sources.lsp_authoritative, merge->sources.lsp_pending, merge->lsp_has,
      merge->sources.plugin_pending, merge->plugin_has);
  if (choice == assist_merge::NavChoice::Pending) {
    return;
  }
  merge->acted = true;
  const auto& show = port_.show_signature_help;
  const bool closed_meanwhile =
      merge->follows_open_hints && port_.signature_help_showing && !port_.signature_help_showing();
  if (!show || closed_meanwhile) {
    return;
  }
  switch (choice) {
    case assist_merge::NavChoice::Pending:
      return;
    case assist_merge::NavChoice::None:
      if (merge->follows_open_hints) {
        show({});
      }
      return;
    case assist_merge::NavChoice::UsePlugin:
      show(std::move(merge->plugin));
      return;
    case assist_merge::NavChoice::UseLsp:
      show(std::move(merge->lsp));
      return;
  }
}

}

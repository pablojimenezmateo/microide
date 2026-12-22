#include "workspace/actions/ActionHandler.h"

#include <optional>
#include <string>
#include <string_view>

#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/services/AssistService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

constexpr std::string_view kGotoExpects =
    "Go to Line expects a positive 1-based line[:col], such as 12 or 12:5";

Outcome Complete(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.assist().completion().ShowCompletionOverlay(error); },
             "No completions available");
}

Outcome InsertSnippet(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.assist().completion().ShowInsertSnippetOverlay(error); },
             "No snippets available");
}

Outcome ShowCodeActions(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.assist().code_actions().ShowOverlay(error); },
             "No code actions available");
}

Outcome ShowSignatureHelp(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.assist().signature_help().Show(error); },
             "No signature help available");
}

Outcome ShowHover(const ActionCall& call) {
  return Outcome::HandledIf(call.context.ShowHoverAtCaret(), "No hover at the caret");
}

Outcome FormatDocument(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.assist().refactor().FormatActiveDocument(error); },
             "Formatting unavailable");
}

Outcome RenameSymbol(const ActionCall& call) {
  if (call.args.empty()) {
    call.context.OpenRenameSymbolPrompt();
    return Outcome::Handled();
  }
  return Try(
      [&](std::string* error) {
        return call.context.assist().refactor().RenameSymbol(JoinCommandArguments(call.args, 0), error);
      },
      "Rename unavailable");
}

Outcome GoToSymbolTarget(const ActionCall& call) {
  auto& navigation = call.context.assist().navigation();
  switch (call.id) {
    case ActionId::GoToTypeDefinition:
      return Try([&](std::string* error) { return navigation.GoToTypeDefinition(error); },
                 "Type definition unavailable");
    case ActionId::GoToImplementation:
      return Try([&](std::string* error) { return navigation.GoToImplementation(error); },
                 "Implementation unavailable");
    case ActionId::GoToDeclaration:
      return Try([&](std::string* error) { return navigation.GoToDeclaration(error); }, "Declaration unavailable");
    default:
      return Try([&](std::string* error) { return navigation.GoToDefinition(error); }, "Definition unavailable");
  }
}

Outcome FindReferences(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.FindLspReferences(error); }, "References unavailable");
}

Outcome ShowCallHierarchy(const ActionCall& call) {
  const bool outgoing = !call.args.empty() && call.args[0] == "outgoing";
  if (!call.args.empty() && !outgoing && call.args[0] != "incoming") {
    return Outcome::Rejected("Usage: call-hierarchy [incoming|outgoing]");
  }
  return Try([&](std::string* error) { return call.context.ShowCallHierarchy(!outgoing, error); },
             "Call hierarchy unavailable");
}

Outcome StepDiagnostic(const ActionCall& call) {
  return Try([&](std::string* error) {
    return call.context.StepDiagnostic(call.id == Id::GoToNextDiagnostic ? 1 : -1, error);
  });
}

Outcome StepProblemInFiles(const ActionCall& call) {
  const std::optional<editor::PublishedDiagnostic> target =
      call.context.ProblemInFiles(call.id == Id::GoToNextProblemInFiles ? 1 : -1);
  if (!target.has_value()) {
    return Outcome::Rejected("No problems");
  }
  Outcome revealed = call.RevealAt(target->path, target->range.start.line, target->range.start.column);
  if (revealed.handled()) {
    call.context.NotifyDiagnostic(*target);
  }
  return revealed;
}

Outcome ChangeLanguage(const ActionCall& call) {
  if (call.context.ActiveNavigableViewport() == nullptr) {
    return Outcome::Rejected("Change Language Mode needs an open editor");
  }
  return Try(
      [&](std::string* error) { return call.context.ChangeLanguageMode(JoinCommandArguments(call.args, 0), error); },
      "Cannot change the language");
}

Outcome PickSymbolInFile(const ActionCall& call) {
  const editor::TextViewport* viewport = call.context.ActiveNavigableViewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return Outcome::Rejected("Go to Symbol needs an open file");
  }
  call.context.OpenDocumentSymbolPicker(JoinCommandArguments(call.args, 0));
  return Outcome::Handled();
}

Outcome PickSymbolInProject(const ActionCall& call) {
  call.context.OpenWorkspaceSymbolPicker(JoinCommandArguments(call.args, 0));
  return Outcome::Handled();
}

template <ActionHandler handler>
Outcome OutsideCompareAndMerge(const ActionCall& call) {
  return call.context.ActiveTabIsCompare() || call.context.ActiveTabIsMerge() ? Outcome::Handled() : handler(call);
}

Outcome GoToLine(const ActionCall& call) {
  if (call.args.empty()) {
    return Outcome::HandledIf(call.context.OpenGoToLinePicker({}), "Go to Line needs an open editor");
  }
  const std::optional<LineNavigationRequest> request = BuildLineNavigationRequest(call.args, false);
  if (!request.has_value() || request->requested_line <= 0) {
    return Outcome::Rejected(std::string(kGotoExpects));
  }
  call.context.ExecuteLineNavigation(*request, false);
  return Outcome::Handled();
}

Outcome JumpLines(const ActionCall& call) {
  const std::optional<LineNavigationRequest> request = BuildLineNavigationRequest(call.args, true);
  if (!request.has_value()) {
    return Outcome::Rejected("jump expects a signed line[:col], such as +3 or -2:1");
  }
  call.context.ExecuteLineNavigation(*request, true);
  return Outcome::Handled();
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(Complete, {Id::Completion});
  table.Assign(InsertSnippet, {Id::InsertSnippet});
  table.Assign(ShowCodeActions, {Id::CodeActions});
  table.Assign(ShowSignatureHelp, {Id::SignatureHelp});
  table.Assign(ShowHover, {Id::ShowHover});
  table.Assign(FormatDocument, {Id::FormatDocument});
  table.Assign(RenameSymbol, {Id::RenameSymbol});
  table.Assign(GoToSymbolTarget,
               {Id::GoToDefinition, Id::GoToTypeDefinition, Id::GoToImplementation, Id::GoToDeclaration});
  table.Assign(FindReferences, {Id::FindReferences});
  table.Assign(ShowCallHierarchy, {Id::CallHierarchy});
  table.Assign(StepDiagnostic, {Id::GoToNextDiagnostic, Id::GoToPreviousDiagnostic});
  table.Assign(StepProblemInFiles, {Id::GoToNextProblemInFiles, Id::GoToPreviousProblemInFiles});
  table.Assign(ChangeLanguage, {Id::LanguageMode});
  table.Assign(PickSymbolInFile, {Id::GoToSymbolInEditor});
  table.Assign(PickSymbolInProject, {Id::WorkspaceSymbol});
  table.Assign(OutsideCompareAndMerge<GoToLine>, {Id::Goto});
  table.Assign(OutsideCompareAndMerge<JumpLines>, {Id::Jump});
  return table;
}();

}

ActionHandler LanguageActionHandler(ActionId id) { return kHandlers[id]; }

}

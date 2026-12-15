#pragma once

#include "architecture/ArchitectureRuleHelpers.h"

#include <filesystem>
#include <span>
#include <string_view>

namespace microide::tests::architecture {

RuleResult CheckViewModelBackReferences(const std::filesystem::path& repo_root);
RuleResult CheckCompareRenderStructuralGate(const std::filesystem::path& repo_root);
RuleResult CheckBuildEditorViewModelUsesIncrementalVectorWrites(const std::filesystem::path& repo_root);
RuleResult CheckSidebarSurfaceFallbackUsesStringView(const std::filesystem::path& repo_root);
RuleResult CheckMenuItemTextResolutionIsAllocationFree(const std::filesystem::path& repo_root);
RuleResult CheckRenderViewModelsOwnProjectState(const std::filesystem::path& repo_root);
RuleResult CheckEditorViewModelStickyAndOccurrenceAreSpans(const std::filesystem::path& repo_root);
RuleResult CheckHintSegmentsUseTheSharedSeparator(const std::filesystem::path& repo_root);
RuleResult CheckSideNamesAreLocalAndRemote(const std::filesystem::path& repo_root);
RuleResult CheckDerivedSurfacePaintReadsOnlyItsSnapshot(const std::filesystem::path& repo_root);
RuleResult CheckBetweenFrameReadsHoldNoBorrowedText(const std::filesystem::path& repo_root);
RuleResult CheckEditorRowDrawReadsOnlyItsRecord(const std::filesystem::path& repo_root);
RuleResult CheckDrawPrimitivesConsultTheDrawRecorder(const std::filesystem::path& repo_root);
RuleResult CheckWorkspaceDrawingTusPaintInElements(const std::filesystem::path& repo_root);
std::span<const std::string_view> ElementFreeDrawingTus();
void RunDrawingTusPaintInElementsRuleFixtures();

}

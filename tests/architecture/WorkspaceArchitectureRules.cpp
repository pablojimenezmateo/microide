#include "architecture/WorkspaceArchitectureRules.h"

#include "architecture/WorkspaceCoordinatorArchitectureRules.h"
#include "architecture/WorkspaceFileSizeArchitectureRules.h"
#include "architecture/WorkspaceServiceArchitectureRules.h"
#include "architecture/WorkspaceShellArchitectureRules.h"
#include "architecture/WorkspaceViewModelArchitectureRules.h"

#include <vector>

namespace microide::tests::architecture {

const std::vector<NamedRule>& WorkspaceArchitectureRuleList() {
  static const std::vector<NamedRule> rules = {
      {"CheckWorkspaceFriends", CheckWorkspaceFriends},
      {"CheckCoordinatorShellConstructors", CheckCoordinatorShellConstructors},
      {"CheckThrowingStoParsers", CheckThrowingStoParsers},
      {"CheckSdlDrawCallsStayInTheAllowlist", CheckSdlDrawCallsStayInTheAllowlist},
      {"CheckWorkspaceDrawingTusPaintInElements", CheckWorkspaceDrawingTusPaintInElements},
      {"CheckEveryActionIdIsReachable", CheckEveryActionIdIsReachable},
      {"CheckDapTransportUsesCheckedResponseSeqNarrowing",
       CheckDapTransportUsesCheckedResponseSeqNarrowing},
      {"CheckPerfScenariosUseNonThrowingFilesystemProbes",
       CheckPerfScenariosUseNonThrowingFilesystemProbes},
      {"CheckOneShotWakeProducersCheckPushResultOrHaveBackstop",
       CheckOneShotWakeProducersCheckPushResultOrHaveBackstop},
      {"CheckPublicScriptsUseRunChecksForCtest", CheckPublicScriptsUseRunChecksForCtest},
      {"CheckPerfMeasureBodiesDoNotBuildTheirOwnInput",
       CheckPerfMeasureBodiesDoNotBuildTheirOwnInput},
      {"CheckPerfMeasureBodiesDoNotWaitOnWallClock",
       CheckPerfMeasureBodiesDoNotWaitOnWallClock},
      {"CheckFactoryResultsAreNotCapturedByValue",
       CheckFactoryResultsAreNotCapturedByValue},
      {"CheckShellGlueIsBoundByReference", CheckShellGlueIsBoundByReference},
      {"CheckPerfHarnessIsolatesBeforeConstructingTheShell",
       CheckPerfHarnessIsolatesBeforeConstructingTheShell},
      {"CheckRenderSurfaceStateAccess", CheckRenderSurfaceStateAccess},
      {"CheckRenderSurfaceGeometryAccess", CheckRenderSurfaceGeometryAccess},
      {"CheckWorkspaceShellCompanionTuCount", CheckWorkspaceShellCompanionTuCount},
      {"CheckCoordinatorTuSize", CheckCoordinatorTuSize},
      {"CheckDebugTuSize", CheckDebugTuSize},
      {"CheckSplitPendingFilesRatchetDown", CheckSplitPendingFilesRatchetDown},
      {"CheckViewModelBackReferences", CheckViewModelBackReferences},
      {"CheckCompareRenderStructuralGate", CheckCompareRenderStructuralGate},
      {"CheckPerClipRenderPathDoesNotRunFramePrep", CheckPerClipRenderPathDoesNotRunFramePrep},
      {"CheckPersistenceFileIoBoundary", CheckPersistenceFileIoBoundary},
      {"CheckNoSynchronousSubprocessWaitInWorkspace", CheckNoSynchronousSubprocessWaitInWorkspace},
      {"CheckLspDidOpenIsNonBlocking", CheckLspDidOpenIsNonBlocking},
      {"CheckTextViewportNoCombinedLayoutRevision", CheckTextViewportNoCombinedLayoutRevision},
      {"CheckTextViewportSpecialMembersAreDefaulted",
       CheckTextViewportSpecialMembersAreDefaulted},
      {"CheckSerializeLinesDoesNotMaterializeSnapshot",
       CheckSerializeLinesDoesNotMaterializeSnapshot},
      {"CheckNoLegacyPersistenceSymbols", CheckNoLegacyPersistenceSymbols},
      {"CheckNoExecutorPostThenFutureGetInWorkspace", CheckNoExecutorPostThenFutureGetInWorkspace},
      {"CheckNoSynchronousSubprocessInWorkspace", CheckNoSynchronousSubprocessInWorkspace},
      {"CheckNoDirectGitRepositoryInWorkspace", CheckNoDirectGitRepositoryInWorkspace},
      {"CheckOverlayDismissalIsCentralized", CheckOverlayDismissalIsCentralized},
      {"CheckOnlyUserActionsRevealOutput", CheckOnlyUserActionsRevealOutput},
      {"CheckNotesFileOperationsGoThroughNotesService", CheckNotesFileOperationsGoThroughNotesService},
      {"CheckMarkdownViewParsesOffTheShellThread", CheckMarkdownViewParsesOffTheShellThread},
      {"CheckEditorGroupsMutateWithTheSplitTree", CheckEditorGroupsMutateWithTheSplitTree},
      {"CheckReactivationDoesNotReloadPlugins", CheckReactivationDoesNotReloadPlugins},
      {"CheckNoFallbackEditorViewportSymbols", CheckNoFallbackEditorViewportSymbols},
      {"CheckCoordinatorOperationsAreCalled", CheckCoordinatorOperationsAreCalled},
      {"CheckRedrawHooksAreRequestFrame", CheckRedrawHooksAreRequestFrame},
      {"CheckGitGathersRunOnTheGatherWorker", CheckGitGathersRunOnTheGatherWorker},
      {"CheckReadWorkerStepsOwnWhatTheyTouch", CheckReadWorkerStepsOwnWhatTheyTouch},
      {"CheckFactoryHooksDoNotForwardToServices", CheckFactoryHooksDoNotForwardToServices},
      {"CheckWorkspaceGitCallsRatchetDown", CheckWorkspaceGitCallsRatchetDown},
      {"CheckRenderTuDoesNotMaterializeStrings", CheckRenderTuDoesNotMaterializeStrings},
      {"CheckRenderTuDoesNotCallToStringOrFormat", CheckRenderTuDoesNotCallToStringOrFormat},
      {"CheckTextViewportNoFullDocCopy", CheckTextViewportNoFullDocCopy},
      {"CheckTextViewportApplyPipelineNoFullDocumentLineSnapshot",
       CheckTextViewportApplyPipelineNoFullDocumentLineSnapshot},
      {"CheckBuildEditorViewModelUsesIncrementalVectorWrites",
       CheckBuildEditorViewModelUsesIncrementalVectorWrites},
      {"CheckRenderTuEditorEssentialsAvoidEphemeralLabelStrings",
       CheckRenderTuEditorEssentialsAvoidEphemeralLabelStrings},
      {"CheckWorkspaceShellRenderFrameAvoidsEphemeralEditorViewModelStrings",
       CheckWorkspaceShellRenderFrameAvoidsEphemeralEditorViewModelStrings},
      {"CheckSdlTtfBackendNoPerGlyphLoop", CheckSdlTtfBackendNoPerGlyphLoop},
      {"CheckDecoratedTextGridRendererBatchesFills", CheckDecoratedTextGridRendererBatchesFills},
      {"CheckEditorViewRendererUsesScratchRows", CheckEditorViewRendererUsesScratchRows},
      {"CheckCompareMergeRenderUsesScratchRows", CheckCompareMergeRenderUsesScratchRows},
      {"CheckApplicationCoalescesResize", CheckApplicationCoalescesResize},
      {"CheckMouseWheelUsesFractionalAccumulator", CheckMouseWheelUsesFractionalAccumulator},
      {"CheckBottomPanelTerminalRectCache", CheckBottomPanelTerminalRectCache},
      {"CheckNoStdStoInRenderOrBuilderTus", CheckNoStdStoInRenderOrBuilderTus},
      {"CheckStatusBarRefreshIsAsyncOnly", CheckStatusBarRefreshIsAsyncOnly},
      {"CheckSidebarSurfaceFallbackUsesStringView", CheckSidebarSurfaceFallbackUsesStringView},
      {"CheckHintSegmentsUseTheSharedSeparator", CheckHintSegmentsUseTheSharedSeparator},
      {"CheckSideNamesAreLocalAndRemote", CheckSideNamesAreLocalAndRemote},
      {"CheckDerivedSurfacePaintReadsOnlyItsSnapshot", CheckDerivedSurfacePaintReadsOnlyItsSnapshot},
      {"CheckBetweenFrameReadsHoldNoBorrowedText", CheckBetweenFrameReadsHoldNoBorrowedText},
      {"CheckEditorRowDrawReadsOnlyItsRecord", CheckEditorRowDrawReadsOnlyItsRecord},
      {"CheckDrawPrimitivesConsultTheDrawRecorder", CheckDrawPrimitivesConsultTheDrawRecorder},
      {"CheckMenuItemTextResolutionIsAllocationFree",
       CheckMenuItemTextResolutionIsAllocationFree},
      {"CheckRenderViewModelsOwnProjectState", CheckRenderViewModelsOwnProjectState},
      {"CheckRenderTuDoesNotMaterializeSingleCharOrPrefixStrings",
       CheckRenderTuDoesNotMaterializeSingleCharOrPrefixStrings},
      {"CheckEditorViewModelStickyAndOccurrenceAreSpans",
       CheckEditorViewModelStickyAndOccurrenceAreSpans},
      {"CheckPaintedScrollbarsAreGrabbable", CheckPaintedScrollbarsAreGrabbable},
      {"CheckWheelHandlersDoNotMoveFocus", CheckWheelHandlersDoNotMoveFocus},
      {"CheckPointerHandlersReadQueuedModifiers", CheckPointerHandlersReadQueuedModifiers},
      {"CheckDebugSubsystemThreadingBehindDapClient", CheckDebugSubsystemThreadingBehindDapClient},
      {"CheckEveryPerfCounterHasAProducer", CheckEveryPerfCounterHasAProducer},
      {"CheckViewportFiletypeGoesThroughTheViewportMemo",
       CheckViewportFiletypeGoesThroughTheViewportMemo},
  };
  return rules;
}

std::vector<RuleResult> RunWorkspaceArchitectureRules(const std::filesystem::path& repo_root) {
  const std::vector<NamedRule>& rules = WorkspaceArchitectureRuleList();
  std::vector<RuleResult> results;
  results.reserve(rules.size());
  for (const NamedRule& rule : rules) {
    results.push_back(rule.fn(repo_root));
  }
  return results;
}

}

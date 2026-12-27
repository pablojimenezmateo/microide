#include "TestRunner.h"
#include "TestSupport.h"

#include <vector>

namespace microide::tests {

void RegisterAppDirectoriesTests(std::vector<TestCase>& tests);
void RegisterMobileHostsTests(std::vector<TestCase>& tests);
void RegisterMobileKeyFilesTests(std::vector<TestCase>& tests);
void RegisterTestSupportTests(std::vector<TestCase>& tests);
void RegisterCompareModelPropertyTests(std::vector<TestCase>& tests);
void RegisterCompareModelTests(std::vector<TestCase>& tests);
void RegisterStructuralDiffTests(std::vector<TestCase>& tests);
void RegisterDirectoryTreeTests(std::vector<TestCase>& tests);
void RegisterDirectoryWalkTests(std::vector<TestCase>& tests);
void RegisterFilesystemTests(std::vector<TestCase>& tests);
void RegisterGlobMatchTests(std::vector<TestCase>& tests);
void RegisterGitBranchOperationsTests(std::vector<TestCase>& tests);
void RegisterIgnoreMatcherTests(std::vector<TestCase>& tests);
void RegisterProjectTraversalFilterTests(std::vector<TestCase>& tests);
void RegisterCompileCommandsLocatorTests(std::vector<TestCase>& tests);
void RegisterFileFinderTests(std::vector<TestCase>& tests);
void RegisterNotesLibraryTests(std::vector<TestCase>& tests);
void RegisterNoteRemindersTests(std::vector<TestCase>& tests);
void RegisterWallClockAlarmTests(std::vector<TestCase>& tests);
void RegisterFileIndexTests(std::vector<TestCase>& tests);
void RegisterFileTreeOpsTests(std::vector<TestCase>& tests);
void RegisterGitBlameServiceTests(std::vector<TestCase>& tests);
void RegisterLineEditSpanTests(std::vector<TestCase>& tests);
void RegisterGitPorcelainDifferentialTests(std::vector<TestCase>& tests);
void RegisterGitRepositoryStateTests(std::vector<TestCase>& tests);
void RegisterEditorConfigTests(std::vector<TestCase>& tests);
void RegisterMergeModelPropertyTests(std::vector<TestCase>& tests);
void RegisterPluginThreadTests(std::vector<TestCase>& tests);
void RegisterProjectSearchServiceTests(std::vector<TestCase>& tests);
void RegisterProjectChangeTests(std::vector<TestCase>& tests);
void RegisterRegexUtilTests(std::vector<TestCase>& tests);
void RegisterRuntimePathsTests(std::vector<TestCase>& tests);
void RegisterStringUtilTests(std::vector<TestCase>& tests);
void RegisterContentHashTests(std::vector<TestCase>& tests);
void RegisterZstdTests(std::vector<TestCase>& tests);
void RegisterSha256Tests(std::vector<TestCase>& tests);
void RegisterSubprocessTests(std::vector<TestCase>& tests);
void RegisterTaskExecutorTests(std::vector<TestCase>& tests);
void RegisterSerialWorkQueueTests(std::vector<TestCase>& tests);
void RegisterWakePipeTests(std::vector<TestCase>& tests);
void RegisterGenerationTests(std::vector<TestCase>& tests);
void RegisterProjectBackgroundExecutorTests(std::vector<TestCase>& tests);
void RegisterTerminalBackendTests(std::vector<TestCase>& tests);
void RegisterTerminalInvariantSweepTests(std::vector<TestCase>& tests);
void RegisterTerminalSessionTests(std::vector<TestCase>& tests);
void RegisterTerminalSearchTests(std::vector<TestCase>& tests);
void RegisterTerminalHoverAffordanceTests(std::vector<TestCase>& tests);
void RegisterWindowPresentationTests(std::vector<TestCase>& tests);
void RegisterAsyncBufferWorkTests(std::vector<TestCase>& tests);
void RegisterBackgroundGatherServiceTests(std::vector<TestCase>& tests);
void RegisterFileReadServiceTests(std::vector<TestCase>& tests);
void RegisterFileWriteServiceTests(std::vector<TestCase>& tests);
void RegisterPhase3Tests(std::vector<TestCase>& tests);
void RegisterInlineVectorTests(std::vector<TestCase>& tests);
void RegisterMemoTests(std::vector<TestCase>& tests);
void RegisterSmallVectorTests(std::vector<TestCase>& tests);
void RegisterFlatDedupSetTests(std::vector<TestCase>& tests);
void RegisterLargeBlockPoolTests(std::vector<TestCase>& tests);
void RegisterParseTests(std::vector<TestCase>& tests);
void RegisterRevisionTests(std::vector<TestCase>& tests);
void RegisterJsonValueTests(std::vector<TestCase>& tests);
void RegisterJsonFormatTests(std::vector<TestCase>& tests);
void RegisterProjectFileScannerTests(std::vector<TestCase>& tests);
void RegisterTextFileIOTests(std::vector<TestCase>& tests);
void RegisterControlSocketServerTests(std::vector<TestCase>& tests);
void RegisterPersistedRecordIoTests(std::vector<TestCase>& tests);
void RegisterPersistedRecordLogTests(std::vector<TestCase>& tests);
void RegisterCommandLineTests(std::vector<TestCase>& tests);
void RegisterFileIndexWatcherTests(std::vector<TestCase>& tests);
void RegisterOpenFileWatcherTests(std::vector<TestCase>& tests);
void RegisterFileIndexWatcherContractTests(std::vector<TestCase>& tests);
void RegisterTerminalLifecycleStressTests(std::vector<TestCase>& tests);
void RegisterEditBatchOrderTests(std::vector<TestCase>& tests);
void RegisterTestRunnerCliTests(std::vector<TestCase>& tests);
void RegisterRemoteFrameTests(std::vector<TestCase>& tests);
void RegisterRemoteManifestTests(std::vector<TestCase>& tests);
void RegisterWorkspaceTreeTests(std::vector<TestCase>& tests);
void RegisterTerminalWordSelectionTests(std::vector<TestCase>& tests);
void RegisterTerminalRowPlanTests(std::vector<TestCase>& tests);
void RegisterTerminalKeyEncodingTests(std::vector<TestCase>& tests);
void RegisterTerminalRowSpaceTests(std::vector<TestCase>& tests);
void RegisterTreeFilesTests(std::vector<TestCase>& tests);
void RegisterFileVersionHistoryTests(std::vector<TestCase>& tests);
void RegisterMirrorStoreTests(std::vector<TestCase>& tests);
void RegisterHostRemovalsTests(std::vector<TestCase>& tests);
void RegisterServerResourceLimitTests(std::vector<TestCase>& tests);
void RegisterMirrorPullScheduleTests(std::vector<TestCase>& tests);
void RegisterMirrorReconcileTests(std::vector<TestCase>& tests);
void RegisterNoteChangesTests(std::vector<TestCase>& tests);
void RegisterRecentlyDeletedTests(std::vector<TestCase>& tests);
void RegisterMirrorSyncEngineTests(std::vector<TestCase>& tests);
void RegisterNotesHubTests(std::vector<TestCase>& tests);
void RegisterNotesSyncLinkTests(std::vector<TestCase>& tests);
void RegisterNotesSyncPolicyTests(std::vector<TestCase>& tests);
void RegisterNotesSyncTests(std::vector<TestCase>& tests);
void RegisterMirrorSyncMatrixTests(std::vector<TestCase>& tests);
void RegisterMirrorFaultMatrixTests(std::vector<TestCase>& tests);
void RegisterLocalWriteFaultMatrixTests(std::vector<TestCase>& tests);
void RegisterRemoteProjectTests(std::vector<TestCase>& tests);
void RegisterProjectIdTests(std::vector<TestCase>& tests);
void RegisterRemoteWorkspaceTests(std::vector<TestCase>& tests);
void RegisterTerminalHostTests(std::vector<TestCase>& tests);
void RegisterProgramStatusTests(std::vector<TestCase>& tests);
void RegisterRemoteTerminalTests(std::vector<TestCase>& tests);
void RegisterRemoteHostSessionTests(std::vector<TestCase>& tests);
void RegisterRemoteStreamLinkTests(std::vector<TestCase>& tests);
void RegisterRemoteFrameTransportTests(std::vector<TestCase>& tests);
void RegisterRemotePeerTests(std::vector<TestCase>& tests);
void RegisterRemotePortBaselineTests(std::vector<TestCase>& tests);
void RegisterRemoteServerTests(std::vector<TestCase>& tests);
void RegisterMobileProfileTests(std::vector<TestCase>& tests);
void RegisterRemoteBackgroundScopeTests(std::vector<TestCase>& tests);
void RegisterRemoteProcessTests(std::vector<TestCase>& tests);
void RegisterRemoteHostActivityTests(std::vector<TestCase>& tests);
void RegisterRemoteLauncherTests(std::vector<TestCase>& tests);

namespace {

void RegisterKernelTests(std::vector<TestCase>& tests) {
  RegisterRemoteFrameTests(tests);
  RegisterRemoteManifestTests(tests);
  RegisterWorkspaceTreeTests(tests);
  RegisterTerminalWordSelectionTests(tests);
  RegisterTerminalRowPlanTests(tests);
  RegisterTerminalKeyEncodingTests(tests);
  RegisterTerminalRowSpaceTests(tests);
  RegisterTreeFilesTests(tests);
  RegisterFileVersionHistoryTests(tests);
  RegisterMirrorStoreTests(tests);
  RegisterHostRemovalsTests(tests);
  RegisterServerResourceLimitTests(tests);
  RegisterMirrorPullScheduleTests(tests);
  RegisterMirrorReconcileTests(tests);
  RegisterNoteChangesTests(tests);
  RegisterRecentlyDeletedTests(tests);
  RegisterMirrorSyncEngineTests(tests);
  RegisterNotesHubTests(tests);
  RegisterNotesSyncLinkTests(tests);
  RegisterNotesSyncPolicyTests(tests);
  RegisterNotesSyncTests(tests);
  RegisterMirrorSyncMatrixTests(tests);
  RegisterMirrorFaultMatrixTests(tests);
  RegisterLocalWriteFaultMatrixTests(tests);
  RegisterRemoteProjectTests(tests);
  RegisterProjectIdTests(tests);
  RegisterRemoteWorkspaceTests(tests);
  RegisterTerminalHostTests(tests);
  RegisterProgramStatusTests(tests);
  RegisterRemoteTerminalTests(tests);
  RegisterRemoteHostSessionTests(tests);
  RegisterRemoteStreamLinkTests(tests);
  RegisterRemoteFrameTransportTests(tests);
  RegisterRemotePeerTests(tests);
  RegisterRemotePortBaselineTests(tests);
  RegisterRemoteServerTests(tests);
  RegisterMobileProfileTests(tests);
  RegisterRemoteBackgroundScopeTests(tests);
  RegisterRemoteProcessTests(tests);
  RegisterRemoteHostActivityTests(tests);
  RegisterRemoteLauncherTests(tests);
  RegisterTestRunnerCliTests(tests);
  RegisterAppDirectoriesTests(tests);
  RegisterTestSupportTests(tests);
  RegisterCompareModelPropertyTests(tests);
  RegisterCompareModelTests(tests);
  RegisterStructuralDiffTests(tests);
  RegisterDirectoryTreeTests(tests);
  RegisterDirectoryWalkTests(tests);
  RegisterFilesystemTests(tests);
  RegisterGlobMatchTests(tests);
  RegisterGitBranchOperationsTests(tests);
  RegisterIgnoreMatcherTests(tests);
  RegisterProjectTraversalFilterTests(tests);
  RegisterCompileCommandsLocatorTests(tests);
  RegisterFileFinderTests(tests);
  RegisterNotesLibraryTests(tests);
  RegisterNoteRemindersTests(tests);
  RegisterWallClockAlarmTests(tests);
  RegisterFileIndexTests(tests);
  RegisterAsyncBufferWorkTests(tests);
  RegisterBackgroundGatherServiceTests(tests);
  RegisterFileReadServiceTests(tests);
  RegisterFileWriteServiceTests(tests);
  RegisterPluginThreadTests(tests);
  RegisterInlineVectorTests(tests);
  RegisterMemoTests(tests);
  RegisterSmallVectorTests(tests);
  RegisterFlatDedupSetTests(tests);
  RegisterLargeBlockPoolTests(tests);
  RegisterParseTests(tests);
  RegisterRevisionTests(tests);
  RegisterJsonValueTests(tests);
  RegisterJsonFormatTests(tests);
  RegisterProjectFileScannerTests(tests);
  RegisterTextFileIOTests(tests);
  RegisterControlSocketServerTests(tests);
  RegisterPersistedRecordIoTests(tests);
  RegisterPersistedRecordLogTests(tests);
  RegisterProjectSearchServiceTests(tests);
  RegisterGitBlameServiceTests(tests);
  RegisterTerminalBackendTests(tests);
  RegisterTerminalLifecycleStressTests(tests);
  RegisterTerminalInvariantSweepTests(tests);
  RegisterTerminalSessionTests(tests);
  RegisterTerminalSearchTests(tests);
  RegisterTerminalHoverAffordanceTests(tests);
  RegisterRegexUtilTests(tests);
  RegisterRuntimePathsTests(tests);
  RegisterStringUtilTests(tests);
  RegisterContentHashTests(tests);
  RegisterZstdTests(tests);
  RegisterSha256Tests(tests);
  RegisterSubprocessTests(tests);
  RegisterTaskExecutorTests(tests);
  RegisterSerialWorkQueueTests(tests);
  RegisterWakePipeTests(tests);
  RegisterGenerationTests(tests);
  RegisterProjectBackgroundExecutorTests(tests);
  RegisterWindowPresentationTests(tests);
  RegisterLineEditSpanTests(tests);
  RegisterGitPorcelainDifferentialTests(tests);
  RegisterGitRepositoryStateTests(tests);
  RegisterEditorConfigTests(tests);
  RegisterMergeModelPropertyTests(tests);
  RegisterFileTreeOpsTests(tests);
  RegisterPhase3Tests(tests);
  RegisterCommandLineTests(tests);
  RegisterFileIndexWatcherTests(tests);
  RegisterOpenFileWatcherTests(tests);
  RegisterFileIndexWatcherContractTests(tests);
  RegisterProjectChangeTests(tests);
  RegisterEditBatchOrderTests(tests);
  RegisterMobileHostsTests(tests);
  RegisterMobileKeyFilesTests(tests);
}

}

}

namespace microide::tests {
bool IsMirrorFaultClient(int argc, char** argv);
int RunMirrorFaultClient(int argc, char** argv);
bool IsLocalWriteFaultClient(int argc, char** argv);
int RunLocalWriteFaultClient(int argc, char** argv);
}

int main(int argc, char** argv) {
  if (microide::tests::IsMirrorFaultClient(argc, argv)) {
    return microide::tests::RunMirrorFaultClient(argc, argv);
  }
  if (microide::tests::IsLocalWriteFaultClient(argc, argv)) {
    return microide::tests::RunLocalWriteFaultClient(argc, argv);
  }
  microide::tests::TestSuiteConfig config;
  config.binary_name = "microide_kernel_tests";
  config.register_tests = &microide::tests::RegisterKernelTests;
  return microide::tests::RunTestSuite(argc, argv, config);
}

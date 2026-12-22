#pragma once

#include <string_view>

namespace microide::workspace {

namespace reason {
inline constexpr std::string_view kRuns;
inline constexpr std::string_view kOpenAFolder = "open a folder first";
inline constexpr std::string_view kOpenAFile = "open a file first";
inline constexpr std::string_view kReadOnlyView = "this view cannot be edited";
inline constexpr std::string_view kSaveTheFileFirst = "save the file first";
inline constexpr std::string_view kTurnedOff = "turned off in Settings";
inline constexpr std::string_view kNoLanguageServer = "the language server does not offer it here";
inline constexpr std::string_view kDebuggerOff = "turn the debugger on first";
inline constexpr std::string_view kNoSession = "start a debug session first";
inline constexpr std::string_view kProgramRunning = "pause the program first";
inline constexpr std::string_view kProgramPaused = "the program is already paused";
inline constexpr std::string_view kNoStepBack = "the debugger cannot step back";
inline constexpr std::string_view kOneSession = "only one debug session";
inline constexpr std::string_view kNoValueSelected = "select a value first";
inline constexpr std::string_view kNoTabs = "no tab is open";
inline constexpr std::string_view kNoOtherTab = "no other tab";
inline constexpr std::string_view kNoTabToTheRight = "no tab to the right";
inline constexpr std::string_view kNoTabToTheLeft = "no tab to the left";
inline constexpr std::string_view kNothingUnsaved = "nothing unsaved";
inline constexpr std::string_view kSelectAFile = "select a file first";
inline constexpr std::string_view kSelectAFolder = "select a folder first";
inline constexpr std::string_view kSelectAFileOrFolder = "select a file or folder first";
inline constexpr std::string_view kSelectANote = "select a note first";
inline constexpr std::string_view kOpenANoteVersion = "open a version from Note History first";
inline constexpr std::string_view kSelectANoteOrFolder = "select a note or folder first";
inline constexpr std::string_view kNoReminder = "this note has no reminder";
inline constexpr std::string_view kNotesSyncOff = "notes sync is off: set notes.sync_host";
inline constexpr std::string_view kNothingCutOrCopied = "nothing cut or copied";
inline constexpr std::string_view kNothingSelectedForCompare = "select something for compare first";
inline constexpr std::string_view kNoDock = "no session to dock";
inline constexpr std::string_view kNothingToGoBackTo = "nothing to go back to";
inline constexpr std::string_view kNothingToGoForwardTo = "nothing to go forward to";
inline constexpr std::string_view kNothingToStage = "nothing to stage";
inline constexpr std::string_view kNothingToDiscard = "nothing to discard";
inline constexpr std::string_view kTreeCollapsed = "the tree is already collapsed";
inline constexpr std::string_view kConnectToAHost = "connect to a host first";
inline constexpr std::string_view kNoHostAwaitsSignIn = "no host is waiting for a sign-in";
inline constexpr std::string_view kNoPortForwarded = "no port is forwarded";
inline constexpr std::string_view kNotARemoteProject = "not a remote project";
inline constexpr std::string_view kNoClosedRemoteProject = "no closed remote project";
inline constexpr std::string_view kOneGroup = "only one editor group";
inline constexpr std::string_view kNoTerminal = "no terminal is open";
inline constexpr std::string_view kOneTerminal = "only one terminal";
inline constexpr std::string_view kNoAgentWaiting = "no agent is waiting";
inline constexpr std::string_view kNoTerminalAlert = "no terminal wants attention";
inline constexpr std::string_view kTerminalRunning = "the terminal is still running";
inline constexpr std::string_view kHostUnreachable = "the host is unreachable; the shell returns when it is back";
inline constexpr std::string_view kNoFinishedCommand = "no command has finished yet";
inline constexpr std::string_view kNothingSelected = "nothing selected";
inline constexpr std::string_view kNotAnEditor = "the active tab is not an editor";
inline constexpr std::string_view kNotMarkdown = "the reading view is for Markdown documents";
inline constexpr std::string_view kNoTaskOnTheLine = "no task item on the caret's line";
inline constexpr std::string_view kNoClosedEditor = "no closed editor";
inline constexpr std::string_view kMostGroupsOpen = "the most editor groups are open";
inline constexpr std::string_view kNoRoomToSplit = "no room for another group";
inline constexpr std::string_view kNothingToSave = "nothing to save here";
inline constexpr std::string_view kNoPath = "no file or folder here";
inline constexpr std::string_view kProjectRootItself = "this is the project root";
inline constexpr std::string_view kOneProject = "only one project is open";
inline constexpr std::string_view kNoTests = "no tests found";
inline constexpr std::string_view kOpenADiff = "open a diff first";
inline constexpr std::string_view kOpenAMerge = "open a merge first";
inline constexpr std::string_view kNoConflicts = "no conflicts";
inline constexpr std::string_view kResultIsCurrent = "the result is current";
inline constexpr std::string_view kOneReviewFile = "one file in this review";
inline constexpr std::string_view kNoChanges = "no changes";
inline constexpr std::string_view kNotAReview = "not a branch review";
inline constexpr std::string_view kNoReviewComments = "no unsent review comments";
inline constexpr std::string_view kNoConflictSelected = "no conflict selected";
inline constexpr std::string_view kSelectAChange = "select a change first";
inline constexpr std::string_view kFilesAreOnTheHost = "the files are on the host";
inline constexpr std::string_view kAlreadyARepository = "the folder is already a repository";
inline constexpr std::string_view kNotForThisChange = "not for this change";
}

}

#pragma once

#include <filesystem>

#include "editor/FoldingModel.h"
#include "editor/TextViewport.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

TabEntry::EditorTabState* GroupActiveEditorTab(EditorGroup& group);
const TabEntry::EditorTabState* GroupActiveEditorTab(const EditorGroup& group);
editor::TextViewport* GroupActiveViewport(EditorGroup& group);
const editor::TextViewport* GroupActiveViewport(const EditorGroup& group);
bool GroupShowsText(const EditorGroup& group);
editor::FoldingModel* GroupFoldingModelPtr(EditorGroup& group);

TabEntry::EditorTabState MakeEditorTabState(const editor::TextViewport& view);
void ReplaceRebuiltTab(TabEntry& shown, TabEntry rebuilt);
void RestoreMergeViewState(MergeTabState& rebuilt_merge, const MergeTabState& previous_merge);
std::filesystem::path EditorViewPath(const TabEntry::EditorTabState& editor_state);

}

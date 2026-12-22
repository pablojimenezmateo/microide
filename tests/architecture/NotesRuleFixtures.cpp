#include "architecture/WorkspaceServiceArchitectureRules.h"

#include "TestSupport.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

void RunNotesFileOperationRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::filesystem::path service = root / "src/workspace/services/NotesService.cpp";
  const std::string service_text =
      "Io LocalIo(){ return Io{.list_folder = [](const P& f){ return notes::ListFolder(f); },\n"
      "  .create_note = [](const P& n, E* e){ return notes::CreateNoteExclusive(n, e); }}; }\n";
  WriteFile(service, service_text);
  const std::filesystem::path probe = root / "src/workspace/shell/WorkspaceShellSidebar.cpp";

  const auto check_with = [&](const std::string& source) {
    WriteFile(probe, source);
    RuleResult result = CheckNotesFileOperationsGoThroughNotesService(root);
    std::filesystem::remove(probe);
    return result;
  };

  Expect(!check_with("void F(const P& p){ (void)project::notes::ListFolder(p); }\n").violations.empty(),
         "the notes rule must flag a directory listing outside NotesService");
  Expect(!check_with("bool F(const P& p){ return notes::CreateNoteExclusive(p, nullptr); }\n").violations.empty(),
         "the notes rule must flag a note created outside NotesService");
  Expect(!check_with("void F(const P& f, B b){ (void)StoreAttachment(f, b, \"x.png\"); }\n").violations.empty(),
         "the notes rule must flag an attachment stored outside NotesService");
  const RuleResult clean = check_with(
      "void F(WorkspaceShell& s){ s.MakeNotesService().CreateNote(scope, \"plan\"); }\n"
      "bool G(const P& p){ return project::notes::IsInNotes(p); }\n"
      "// notes::ListFolder(folder) was called here\n");
  Expect(clean.violations.empty() && clean.missing_targets.empty(),
         "the notes rule must pass a call into the service, a pure path query and a comment");
  WriteFile(root / "src/workspace/testaccess/WorkspaceShellTestAccessProbe.inc",
            "void T(const P& p){ (void)notes::ListFolder(p); }\n");
  Expect(check_with("int k = 0;\n").violations.empty(), "the notes rule must exempt the test access backdoor");

  WriteFile(service, "void Nothing(){}\n");
  Expect(!check_with("int k = 0;\n").violations.empty(),
         "the notes rule must report a service that no longer calls the library instead of going green");
  std::filesystem::remove(service);
  Expect(!check_with("int k = 0;\n").missing_targets.empty(),
         "the notes rule must report a moved NotesService instead of going green");
}

}

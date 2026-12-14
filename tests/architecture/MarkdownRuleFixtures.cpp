#include "architecture/WorkspaceServiceArchitectureRules.h"

#include "TestSupport.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

void RunMarkdownViewParsesOffTheShellThreadFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::filesystem::path job = root / "src/workspace/markdown/MarkdownViewJob.cpp";
  const std::filesystem::path service = root / "src/workspace/markdown/MarkdownViewService.cpp";
  const std::string job_text =
      "R RunMarkdownViewJob(J job){ MarkdownBlockParser parser; parser.Parse(t, d);\n"
      "  return R{.layout = LayOutMarkdown(d, job.metrics, {})}; }\n";
  const std::string service_text =
      "void S::Start(){ hooks_.post_job([job = std::move(job)]() mutable {\n"
      "  mailbox->Post([result = RunMarkdownViewJob(std::move(job))]{}); }); }\n";
  WriteFile(job, job_text);
  WriteFile(service, service_text);
  const std::filesystem::path probe = root / "src/workspace/render/WorkspaceShellRenderFrame.cpp";

  const auto check_with = [&](const std::string& source) {
    WriteFile(probe, source);
    RuleResult result = CheckMarkdownViewParsesOffTheShellThread(root);
    std::filesystem::remove(probe);
    return result;
  };

  Expect(!check_with("void F(){ MarkdownBlockParser parser; parser.Parse(text, doc); }\n").violations.empty(),
         "the reading-view rule must flag a parse in frame preparation");
  Expect(!check_with("void F(){ auto l = LayOutMarkdown(doc, metrics, {}); }\n").violations.empty(),
         "the reading-view rule must flag a layout in frame preparation");
  Expect(!check_with("void F(){ auto r = RunMarkdownViewJob(std::move(job)); }\n").violations.empty(),
         "the reading-view rule must flag the job run in place");
  Expect(!check_with("void F(){ queue.Post([&]{ Use(RunMarkdownViewJob(std::move(job))); }); }\n").violations.empty(),
         "the reading-view rule must flag the job posted anywhere but the view's executor hook");
  Expect(!check_with("void F(){ auto line = RunMarkdownHeadingJob(std::move(materialize), slug); }\n").violations.empty(),
         "the reading-view rule must flag the heading lookup run in place");
  Expect(check_with("void F(){ hooks_.post_job([&]{ Use(RunMarkdownHeadingJob(std::move(m), slug)); }); }\n")
             .violations.empty(),
         "the reading-view rule must pass the heading lookup posted through the view's executor hook");
  const RuleResult clean = check_with(
      "void F(MarkdownViewService& s){ s.Show(id, source, metrics, h); }\n"
      "void G(){ auto l = LayOutTooLargeMarkdown(metrics); }\n"
      "// LayOutMarkdown(doc, metrics, {}) used to run here\n"
      "const char* k = \"MarkdownBlockParser\";\n");
  Expect(clean.violations.empty() && clean.missing_targets.empty(),
         "the reading-view rule must pass a service call, the too-large row, a comment and a string");

  WriteFile(service, "void S::Start(){ auto r = RunMarkdownViewJob(std::move(job)); }\n");
  Expect(!check_with("int k = 0;\n").violations.empty(),
         "the reading-view rule must flag the service running its job on the shell thread");
  WriteFile(service, "void S::Start(){}\n");
  Expect(!check_with("int k = 0;\n").violations.empty(),
         "the reading-view rule must report a service that no longer posts the job instead of going green");
  WriteFile(service, service_text);
  WriteFile(job, "R RunMarkdownViewJob(J job){ return {}; }\n");
  Expect(!check_with("int k = 0;\n").violations.empty(),
         "the reading-view rule must report a job that no longer parses instead of going green");
  std::filesystem::remove(job);
  Expect(!check_with("int k = 0;\n").missing_targets.empty(),
         "the reading-view rule must report a moved job unit instead of going green");
}

}

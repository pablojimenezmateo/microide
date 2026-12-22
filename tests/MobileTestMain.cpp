#include "TestRunner.h"
#include "TestSupport.h"

#include <vector>

namespace microide::tests {

void RegisterMobileNotesTests(std::vector<TestCase>& tests);
void RegisterMobileSshTests(std::vector<TestCase>& tests);
void RegisterMobileTerminalTests(std::vector<TestCase>& tests);

namespace {

void RegisterMobileTests(std::vector<TestCase>& tests) {
  RegisterMobileNotesTests(tests);
  RegisterMobileSshTests(tests);
  RegisterMobileTerminalTests(tests);
}

}

}

int main(int argc, char** argv) {
  microide::tests::TestSuiteConfig config;
  config.binary_name = "microide_mobile_tests";
  config.register_tests = &microide::tests::RegisterMobileTests;
  return microide::tests::RunTestSuite(argc, argv, config);
}

#include "TestSupport.h"

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "mobile/KeyFiles.h"
#include "mobile/SecretBytes.h"

namespace microide::tests {

namespace {

using mobile::IsKeyKind;
using mobile::IsKeystoreKeyName;
using mobile::ReadKeyFile;
using mobile::ReadPublicKeys;
using mobile::SecretBytes;
using mobile::WriteKeyFile;

void TestOnlyTheTwoKindsAndPlainKeystoreNamesAreAccepted() {
  Expect(IsKeyKind("terminal") && IsKeyKind("background"), "the terminal and background kinds are keys");
  Expect(!IsKeyKind("") && !IsKeyKind("Terminal") && !IsKeyKind("../terminal"), "nothing else is");
  Expect(IsKeystoreKeyName("microide.terminal.300") && IsKeystoreKeyName("a_b-c.9"),
         "a keystore name of letters, digits, dot, underscore and dash is accepted");
  Expect(!IsKeystoreKeyName("") && !IsKeystoreKeyName("a/b") && !IsKeystoreKeyName("a\nb") &&
             !IsKeystoreKeyName(std::string(65, 'a')),
         "an empty name, a path, a newline or more than 64 characters is not");
  Expect(IsKeystoreKeyName(std::string(64, 'a')), "64 characters still is");
}

void TestAWrappedKeyRoundTripsWithItsKeystoreName() {
  TemporaryDirectory dir;
  const std::string keys = dir.path().string();
  std::error_code error;
  Expect(WriteKeyFile(keys, "terminal", "microide.terminal.300", SecretBytes(std::string("wrapped\nbytes\0x", 15)), &error),
         "the wrapped key is written");
  const std::optional<mobile::WrappedKey> read = ReadKeyFile(keys, "terminal");
  Expect(read.has_value() && read->keystore_key == "microide.terminal.300" &&
             read->wrapped == std::string("wrapped\nbytes\0x", 15),
         "and reads back whole, newlines and zero bytes included");
  Expect(!ReadKeyFile(keys, "background").has_value(), "a kind never written reads as absent");
}

void TestADamagedKeyFileReadsAsAbsent() {
  TemporaryDirectory dir;
  const std::string keys = dir.path().string();
  WriteFile(dir.path() / "terminal.key", "no newline at all");
  Expect(!ReadKeyFile(keys, "terminal").has_value(), "a file without the name line is not a key");
  WriteFile(dir.path() / "background.key", "bad/name\nwrapped");
  Expect(!ReadKeyFile(keys, "background").has_value(), "a file whose name line is not a keystore name is not a key");
}

void TestThePublicKeysAreReadOnlyAsAPair() {
  TemporaryDirectory dir;
  const std::string keys = dir.path().string();
  WriteFile(dir.path() / "terminal.pub", "ssh-ed25519 AAAA terminal");
  Expect(!ReadPublicKeys(keys).has_value(), "one public key alone is not enough");
  WriteFile(dir.path() / "background.pub", "ssh-ed25519 BBBB background");
  const std::optional<mobile::PublicKeys> pair = ReadPublicKeys(keys);
  Expect(pair.has_value() && pair->terminal == "ssh-ed25519 AAAA terminal" &&
             pair->background == "ssh-ed25519 BBBB background",
         "both are read, each from its own file");
}

}

void RegisterMobileKeyFilesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileKeyFiles/OnlyTheTwoKindsAndPlainKeystoreNamesAreAccepted",
          TestOnlyTheTwoKindsAndPlainKeystoreNamesAreAccepted);
  AddTest(tests, "MobileKeyFiles/AWrappedKeyRoundTripsWithItsKeystoreName", TestAWrappedKeyRoundTripsWithItsKeystoreName);
  AddTest(tests, "MobileKeyFiles/ADamagedKeyFileReadsAsAbsent", TestADamagedKeyFileReadsAsAbsent);
  AddTest(tests, "MobileKeyFiles/ThePublicKeysAreReadOnlyAsAPair", TestThePublicKeysAreReadOnlyAsAPair);
}

}

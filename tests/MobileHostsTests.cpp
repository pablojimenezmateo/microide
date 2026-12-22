#include "TestSupport.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "mobile/AuthorizedKeys.h"
#include "project/remote/RemoteServerCommand.h"
#include "mobile/HostsRecord.h"
#include "mobile/HostsStore.h"
#include "persistence/PersistedRecord.h"
#include "persistence/PersistedRecordWriter.h"
#include "platform/Subprocess.h"
#include "support/TestPaths.h"

namespace microide::tests {

namespace {

using mobile::Host;
using mobile::HostEndpoint;
using mobile::HostsList;
using mobile::Hop;

constexpr std::string_view kPinA = "ssh-ed25519 SHA256:aOfqPT+mHMrfDcG/ifwVW4NY3L6hOeUICZ8Y7LRpxms";
constexpr std::string_view kPinB = "ssh-ed25519 SHA256:PCXWlX5P9eRIoIqz6iZ/iIrN3ZJb8xidY9YVt+lcMy0";
constexpr std::string_view kTerminalKey =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIBCMvLfvNoLXZT6E2mLceopBSsL14yy3GRPymOHVlkTw";
constexpr std::string_view kBackgroundKey =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIPZ7FvqsQtquk3B0k+Dwn/8pE8SvkEESIVavoYj/0oul";

std::string IdOf(char digit) { return std::string(32, digit); }

Host MakeHost(char id_digit, std::string address) {
  return Host{.id = IdOf(id_digit),
              .name = "build box",
              .target = HostEndpoint{.address = std::move(address), .port = 22, .user = "pablo", .pinned_key = {}},
              .jump = std::nullopt,
              .notes_hub = false};
}

HostsList SampleList() {
  HostsList list;
  Host direct = MakeHost('1', "10.0.2.2");
  direct.target.pinned_key = std::string(kPinA);
  direct.notes_hub = true;
  Host behind = MakeHost('2', "build.internal");
  behind.target.port = 2222;
  behind.jump = HostEndpoint{.address = "bastion.example.org", .port = 22, .user = "jump", .pinned_key = std::string(kPinB)};
  behind.commands = {"make -j8 && ./build/run", "htop"};
  list.hosts = {direct, behind};
  return list;
}

std::vector<std::byte> Encoded(const HostsList& list) {
  std::vector<std::byte> body;
  Expect(mobile::EncodeHostsRecord(list, &body), "the list encodes");
  return body;
}

void AppendHostPayload(std::vector<std::byte>* body, const auto& write) {
  Expect(persistence::AppendTaggedRecordWith(2, body, [&] {
           persistence::PrimitiveWriter writer(body);
           return write(writer);
         }),
         "a hand-made host record appends");
}

bool WriteSampleHostFields(persistence::PrimitiveWriter& w, std::string_view id, std::string_view address,
                           std::string_view pin) {
  return w.WriteString(id) && w.WriteString("name") && w.WriteString(address) && w.WriteU16(22) &&
         w.WriteString("user") && w.WriteString(pin) && w.WriteBool(false) && w.WriteBool(false) && w.WriteU32(0);
}

void TestTheHostsRecordRoundTrips() {
  const HostsList list = SampleList();
  const std::optional<HostsList> decoded = mobile::DecodeHostsRecord(Encoded(list));
  Expect(decoded.has_value() && *decoded == list, "a list with a pinned host, a jump host and the notes hub reads back");
  Expect(mobile::DecodeHostsRecord(Encoded(HostsList{})) == HostsList{}, "an empty list reads back empty");
}

void TestTheFuzzSeedIsWhatTheEncoderWrites() {
  const std::string seed = ReadFile(TestRoot() / "fuzz" / "corpora" / "HostsRecordFuzz" / "seed_two_hosts");
  const std::vector<std::byte> encoded = Encoded(SampleList());
  Expect(std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()) == seed,
         "the fuzz corpus seeds from the record this app writes");
}

void TestTheHostsDecoderSkipsUnknownRecordsAndNewerFields() {
  std::vector<std::byte> body = Encoded(SampleList());
  Expect(persistence::AppendTaggedRecord(77, std::vector<std::byte>(5, std::byte{0x41}), &body),
         "an unknown record appends");
  AppendHostPayload(&body, [](persistence::PrimitiveWriter& w) {
    return WriteSampleHostFields(w, IdOf('3'), "later.example", "") && w.WriteString("a field from a newer app");
  });
  const std::optional<HostsList> decoded = mobile::DecodeHostsRecord(body);
  Expect(decoded.has_value() && decoded->hosts.size() == 3 && decoded->hosts[2].target.address == "later.example",
         "an unknown record is skipped and a host record with fields this app does not know is read");
}

void TestTheHostsDecoderRefusesWhatTheAppCouldNotHaveWritten() {
  const HostsList sample = SampleList();
  const std::vector<std::byte> good = Encoded(sample);
  std::size_t prefixes_read = 0;
  for (std::size_t cut = 1; cut < good.size(); ++cut) {
    const std::optional<HostsList> read = mobile::DecodeHostsRecord(std::span<const std::byte>(good.data(), cut));
    if (!read.has_value()) {
      continue;
    }
    ++prefixes_read;
    Expect(read->hosts.size() < sample.hosts.size() &&
               std::equal(read->hosts.begin(), read->hosts.end(), sample.hosts.begin()),
           "a body cut at byte " + std::to_string(cut) + " reads only as the whole hosts before the cut");
  }
  Expect(prefixes_read == sample.hosts.size(),
         "only a cut between records reads at all (the file's CRC refuses those), " + std::to_string(prefixes_read));
  const auto refused = [](std::string_view what, const auto& build) {
    std::vector<std::byte> body;
    build(&body);
    Expect(!mobile::DecodeHostsRecord(body).has_value(), std::string(what) + " is refused");
  };
  const auto schema = [](std::vector<std::byte>* body, std::uint32_t version) {
    Expect(persistence::AppendTaggedRecordWith(1, body, [&] {
             persistence::PrimitiveWriter writer(body);
             return writer.WriteU32(version);
           }),
           "a schema record appends");
  };
  const auto host = [](std::vector<std::byte>* body, std::string_view id, std::string_view address,
                       std::string_view pin) {
    AppendHostPayload(body, [&](persistence::PrimitiveWriter& w) { return WriteSampleHostFields(w, id, address, pin); });
  };
  refused("a record with no schema", [&](auto* body) { host(body, IdOf('1'), "a.example", ""); });
  refused("a newer schema", [&](auto* body) { schema(body, 2); });
  refused("two schema records", [&](auto* body) { schema(body, 1); schema(body, 1); });
  refused("a host before the schema", [&](auto* body) { host(body, IdOf('1'), "a.example", ""); schema(body, 1); });
  refused("two hosts with one id", [&](auto* body) {
    schema(body, 1);
    host(body, IdOf('1'), "a.example", "");
    host(body, IdOf('1'), "b.example", "");
  });
  refused("an id that is not 32 hex digits", [&](auto* body) { schema(body, 1); host(body, "../../etc", "a.example", ""); });
  refused("an address with a space", [&](auto* body) { schema(body, 1); host(body, IdOf('1'), "a.example -oProxyCommand=x", ""); });
  refused("an address that reads as an option", [&](auto* body) { schema(body, 1); host(body, IdOf('1'), "-oProxyCommand=x", ""); });
  refused("a pin that is not a fingerprint", [&](auto* body) { schema(body, 1); host(body, IdOf('1'), "a.example", "MD5:00"); });
  refused("two notes hubs", [&](auto* body) {
    schema(body, 1);
    for (const char digit : {'1', '2'}) {
      AppendHostPayload(body, [&](persistence::PrimitiveWriter& w) {
        return w.WriteString(IdOf(digit)) && w.WriteString("n") && w.WriteString("a.example") && w.WriteU16(22) &&
               w.WriteString("u") && w.WriteString("") && w.WriteBool(false) && w.WriteBool(true) && w.WriteU32(0);
      });
    }
  });
  refused("a saved command with a newline", [&](auto* body) {
    schema(body, 1);
    AppendHostPayload(body, [&](persistence::PrimitiveWriter& w) {
      return w.WriteString(IdOf('1')) && w.WriteString("n") && w.WriteString("a.example") && w.WriteU16(22) &&
             w.WriteString("u") && w.WriteString("") && w.WriteBool(false) && w.WriteBool(false) && w.WriteU32(1) &&
             w.WriteString("rm -rf build\nmake");
    });
  });
  refused("more hosts than the app keeps", [&](auto* body) {
    schema(body, 1);
    for (std::size_t i = 0; i <= mobile::kMaxHosts; ++i) {
      std::string id = IdOf('0');
      const std::string digits = std::to_string(i);
      id.replace(id.size() - digits.size(), digits.size(), digits);
      host(body, id, "a.example", "");
    }
  });
}

void TestAnEditedHostKeepsItsPinOnlyForTheSameMachine() {
  HostsList list = SampleList();
  Host renamed = list.hosts[0];
  renamed.name = "renamed";
  renamed.target.user = "other";
  renamed.target.pinned_key.clear();
  Expect(mobile::PutHost(list, renamed).empty(), "renaming a host and changing its user is accepted");
  Expect(list.hosts[0].target.pinned_key == kPinA, "and the pin stays: the machine is the same");

  Host moved = list.hosts[0];
  moved.target.port = 2200;
  Expect(mobile::PutHost(list, moved).empty() && list.hosts[0].target.pinned_key.empty(),
         "a new port is another machine as far as the pin goes: it is cleared");

  Host jump_moved = list.hosts[1];
  jump_moved.jump->address = "bastion2.example.org";
  Expect(mobile::PutHost(list, jump_moved).empty() && list.hosts[1].jump->pinned_key.empty(),
         "a new jump address clears the jump pin");

  Host smuggled = MakeHost('9', "new.example");
  smuggled.target.pinned_key = std::string(kPinA);
  Expect(mobile::PutHost(list, smuggled).empty() && mobile::FindHost(list, IdOf('9'))->target.pinned_key.empty(),
         "a new host starts unpinned whatever pin it is given: only a pin the user accepted counts");
}

void TestOnlyOneHostIsTheNotesHub() {
  HostsList list = SampleList();
  Host second = list.hosts[1];
  second.notes_hub = true;
  Expect(mobile::PutHost(list, second).empty(), "marking another host as the hub is accepted");
  Expect(!list.hosts[0].notes_hub && list.hosts[1].notes_hub, "and the first one is no longer the hub");
}

void TestAPinnedKeyIsReplacedOnlyAfterItIsForgotten() {
  HostsList list = SampleList();
  Expect(!mobile::PinHostKey(list, IdOf('1'), Hop::Target, kPinB).empty(),
         "a pinned host refuses another key: there is no one-tap way past a changed key");
  Expect(list.hosts[0].target.pinned_key == kPinA, "and keeps the old pin");
  Expect(mobile::ForgetHostKey(list, IdOf('1'), Hop::Target).empty(), "forgetting the key in the host's settings works");
  Expect(mobile::PinHostKey(list, IdOf('1'), Hop::Target, kPinB).empty() && list.hosts[0].target.pinned_key == kPinB,
         "after which the new key can be pinned");
  Expect(!mobile::PinHostKey(list, IdOf('1'), Hop::Jump, kPinB).empty(), "a host with no jump host has no jump pin");
  Expect(!mobile::PinHostKey(list, IdOf('7'), Hop::Target, kPinB).empty(), "an unknown host cannot be pinned");
  Expect(mobile::ForgetHostKey(list, IdOf('2'), Hop::Jump).empty() &&
             mobile::PinHostKey(list, IdOf('2'), Hop::Jump, "ssh-ed25519 SHA256:short").size() > 0,
         "a pin must be a SHA256 fingerprint");
  Expect(!mobile::PinHostKey(list, IdOf('2'), Hop::Jump, kPinA.substr(kPinA.find(' ') + 1)).empty(),
         "with the key's type in front of it: a bare fingerprint cannot say which key to ask for");
  Expect(!mobile::PinHostKey(list, IdOf('2'), Hop::Jump, "ssh-dss" + std::string(kPinA.substr(kPinA.find(' ')))).empty(),
         "and a type a host key can have");
  Expect(mobile::PinHostKey(list, IdOf('2'), Hop::Jump, "ecdsa-sha2-nistp256" + std::string(kPinA.substr(kPinA.find(' '))))
             .empty(),
         "an ECDSA host key is pinned with its curve");
}

void TestAHostIsCheckedBeforeItIsSaved() {
  HostsList list;
  const auto refused = [&](std::string_view what, Host host) {
    Expect(!mobile::PutHost(list, std::move(host)).empty(), std::string(what) + " is refused");
  };
  Host host = MakeHost('1', "a.example");
  host.target.user = "";
  refused("an empty user", host);
  host = MakeHost('1', "a.example");
  host.target.port = 0;
  refused("port 0", host);
  host = MakeHost('1', "");
  refused("an empty address", host);
  host = MakeHost('1', "a.example");
  host.name = std::string("bad\nname");
  refused("a name with a newline", host);
  host = MakeHost('1', "a.example");
  host.id = "";
  refused("a host with no id", host);
  host = MakeHost('1', "a.example");
  host.commands = {"make", "tail -f log\nrm -rf ~"};
  refused("a saved command with a newline", host);
  host.commands = {"make", ""};
  refused("an empty saved command", host);
  host.commands = {std::string(mobile::kMaxSavedCommandBytes + 1, 'x')};
  refused("a saved command longer than the cap", host);
  host.commands = {"make", "make"};
  refused("a command saved twice", host);
  host.commands.clear();
  for (std::size_t i = 0; i <= mobile::kMaxSavedCommands; ++i) {
    host.commands.push_back("echo " + std::to_string(i));
  }
  refused("more saved commands than a host keeps", host);
  Expect(list.hosts.empty(), "and nothing refused was added");
  host.commands.pop_back();
  host.commands.front() = std::string(mobile::kMaxSavedCommandBytes, 'x');
  Expect(mobile::PutHost(list, host).empty(), "the most commands a host keeps, one of the longest length, are accepted");
  Expect(mobile::RemoveHost(list, IdOf('1')), "and the host is removed again");
  Expect(mobile::PutHost(list, MakeHost('1', "fe80::1")).empty(), "an IPv6 address is accepted");
  Expect(mobile::RemoveHost(list, IdOf('1')) && list.hosts.empty() && !mobile::RemoveHost(list, IdOf('1')),
         "a host is removed once");
}

void TestTheHostsFileSavesLoadsAndSaysWhenItIsDamaged() {
  TemporaryDirectory temp;
  const std::filesystem::path path = temp.path() / "hosts";
  std::string error;
  const std::optional<HostsList> none = mobile::LoadHosts(path, &error);
  Expect(none.has_value() && none->hosts.empty() && error.empty(), "no file reads as no hosts");
  Expect(mobile::SaveHosts(path, SampleList(), &error), "the list saves: " + error);
  const std::optional<HostsList> loaded = mobile::LoadHosts(path, &error);
  Expect(loaded.has_value() && *loaded == SampleList(), "and reads back");
  std::error_code ignored;
  std::filesystem::remove(persistence::PersistedRecordWriter::BackupPathFor(path), ignored);
  WriteFile(path, "MIDE not a record");
  Expect(!mobile::LoadHosts(path, &error).has_value() && !error.empty(),
         "a damaged file is reported, not read as an empty list that the next save would write over");
}

void TestTheAuthorizedKeysBlockRestrictsTheBackgroundKey() {
  const std::string block = mobile::AuthorizedKeysBlock(kTerminalKey, kBackgroundKey, "Pixel 9 (Pablo)");
  const std::string expected_command =
      "sh -c 'c=\\\"$HOME/.local/share/microide/server/microide-server\\\"; [ -x \\\"$c\\\" ] || "
      "c=$(command -v microide-server) || exit 127; exec \\\"$c\\\" attach --scope background'";
  const std::string expected = std::string(kTerminalKey) + " microide-terminal@Pixel-9--Pablo-\n" +
                               "restrict,command=\"" + expected_command + "\" " + std::string(kBackgroundKey) +
                               " microide-background@Pixel-9--Pablo-\n";
  Expect(block == expected, "the block is one plain terminal line and one restricted background line:\n" + block);
  Expect(mobile::AuthorizedKeysBlock("ssh-rsa AAAA", kBackgroundKey, "x").empty(), "a key that is not ed25519 gives no block");
  Expect(mobile::AuthorizedKeysBlock(kTerminalKey, std::string(kBackgroundKey) + "\nssh-ed25519 X", "x").empty(),
         "a key with a second line in it gives no block");
}

void TestTheJumpHostBlockOnlyForwardsToTheHost() {
  const std::string options = "restrict,port-forwarding,permitopen=\"build.example:2222\",command=\"exit 1\" ";
  const std::string expected = options + std::string(kTerminalKey) + " microide-terminal@phone\n" + options +
                               std::string(kBackgroundKey) + " microide-background@phone\n";
  const std::string block = mobile::JumpAuthorizedKeysBlock(kTerminalKey, kBackgroundKey, "phone", "build.example", 2222);
  Expect(block == expected, "both keys may only forward to the one host, and run nothing:\n" + block);
  Expect(mobile::JumpAuthorizedKeysBlock(kTerminalKey, kBackgroundKey, "phone", "fd00::7", 22)
                 .find("permitopen=\"[fd00::7]:22\"") != std::string::npos,
         "an IPv6 host is bracketed, as sshd reads it");
  Expect(mobile::JumpAuthorizedKeysBlock(kTerminalKey, kBackgroundKey, "phone", "", 22).empty() &&
             mobile::JumpAuthorizedKeysBlock(kTerminalKey, kBackgroundKey, "phone", "h", 0).empty() &&
             mobile::JumpAuthorizedKeysBlock("ssh-rsa AAAA", kBackgroundKey, "phone", "h", 22).empty(),
         "no block without a host to forward to or with a key that is not ed25519");
}

void TestTheAttachCommandExits127WithNoServer() {
  TemporaryDirectory home;
  const platform::SubprocessResult result = platform::RunSubprocess(
      {"/bin/sh", "-c", project::remote::ServerChainCommand("attach")},
      platform::SubprocessOptions{.environment_overrides = {{"HOME", home.path().string()}, {"PATH", "/usr/bin:/bin"}}});
  Expect(result.exit_code == 127, "a host with no server answers the attach command with 127, got " +
                                      std::to_string(result.exit_code));
}

}

void RegisterMobileHostsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileHosts/TheHostsRecordRoundTrips", TestTheHostsRecordRoundTrips);
  AddTest(tests, "MobileHosts/TheFuzzSeedIsWhatTheEncoderWrites", TestTheFuzzSeedIsWhatTheEncoderWrites);
  AddTest(tests, "MobileHosts/TheHostsDecoderSkipsUnknownRecordsAndNewerFields",
          TestTheHostsDecoderSkipsUnknownRecordsAndNewerFields);
  AddTest(tests, "MobileHosts/TheHostsDecoderRefusesWhatTheAppCouldNotHaveWritten",
          TestTheHostsDecoderRefusesWhatTheAppCouldNotHaveWritten);
  AddTest(tests, "MobileHosts/AnEditedHostKeepsItsPinOnlyForTheSameMachine",
          TestAnEditedHostKeepsItsPinOnlyForTheSameMachine);
  AddTest(tests, "MobileHosts/OnlyOneHostIsTheNotesHub", TestOnlyOneHostIsTheNotesHub);
  AddTest(tests, "MobileHosts/APinnedKeyIsReplacedOnlyAfterItIsForgotten",
          TestAPinnedKeyIsReplacedOnlyAfterItIsForgotten);
  AddTest(tests, "MobileHosts/AHostIsCheckedBeforeItIsSaved", TestAHostIsCheckedBeforeItIsSaved);
  AddTest(tests, "MobileHosts/TheHostsFileSavesLoadsAndSaysWhenItIsDamaged",
          TestTheHostsFileSavesLoadsAndSaysWhenItIsDamaged);
  AddTest(tests, "MobileHosts/TheJumpHostBlockOnlyForwardsToTheHost", TestTheJumpHostBlockOnlyForwardsToTheHost);
  AddTest(tests, "MobileHosts/TheAuthorizedKeysBlockRestrictsTheBackgroundKey",
          TestTheAuthorizedKeysBlockRestrictsTheBackgroundKey);
  AddTest(tests, "MobileHosts/TheAttachCommandExits127WithNoServer", TestTheAttachCommandExits127WithNoServer);
}

}

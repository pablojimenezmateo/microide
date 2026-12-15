#include "TestSupport.h"

#include "project/remote/PortBaseline.h"
#include "project/remote/RemoteServerClient.h"

#include <cstdint>
#include <map>
#include <vector>

namespace microide::tests {
namespace {

namespace remote = microide::project::remote;
using HostPorts = remote::RemoteServerClient::HostPorts;

HostPorts Listening(std::map<std::uint16_t, std::vector<std::uint64_t>> listeners) {
  HostPorts ports;
  for (const auto& [port, inodes] : listeners) {
    ports.ports.push_back(port);
    if (!inodes.empty()) {
      ports.listeners[port] = inodes;
    }
  }
  return ports;
}

void TestANewPortIsDecidedAndAKnownOneIsNot() {
  remote::PortBaseline baseline;
  Expect(!baseline.taken() && !baseline.TakesTheForwardingDecision(3000, Listening({{3000, {11}}})),
         "nothing is decided before the baseline");
  baseline.Take(Listening({{3000, {11}}}));
  Expect(baseline.taken(), "the first sample is the baseline");
  const HostPorts later = Listening({{3000, {11}}, {4000, {21}}});
  Expect(!baseline.TakesTheForwardingDecision(3000, later), "a port listening at connect is not decided");
  Expect(baseline.TakesTheForwardingDecision(4000, later), "a port that starts listening is");
  Expect(!baseline.TakesTheForwardingDecision(4000, later), "once");
}

void TestAReplacedListenerOnABaselinePortIsDecidedOnce() {
  remote::PortBaseline baseline;
  baseline.Take(Listening({{3000, {11}}}));
  Expect(baseline.TakesTheForwardingDecision(3000, Listening({{3000, {12}}})),
         "a listener that replaced the one at connect goes through the decision");
  Expect(!baseline.TakesTheForwardingDecision(3000, Listening({{3000, {13}}})),
         "a second restart does not ask again");
  Expect(!baseline.TakesTheForwardingDecision(3000, Listening({{3000, {13, 14}}})),
         "nor does a second socket on the decided port");
}

void TestAReplacedListenerOnADecidedPortIsNotDecidedAgain() {
  remote::PortBaseline baseline;
  baseline.Take(Listening({}));
  Expect(baseline.TakesTheForwardingDecision(5000, Listening({{5000, {31}}})), "a new port is decided");
  Expect(!baseline.TakesTheForwardingDecision(5000, Listening({{5000, {32}}})),
         "its restart keeps what was decided, silently");
}

void TestASocketClosingIsNoReplacement() {
  remote::PortBaseline baseline;
  baseline.Take(Listening({{3000, {11, 12}}}));
  Expect(!baseline.TakesTheForwardingDecision(3000, Listening({{3000, {11}}})),
         "the IPv6 socket of a dual listener closing is no new listener");
}

void TestAnOldServerSendsNoIdentityAndNothingIsReplaced() {
  remote::PortBaseline baseline;
  baseline.Take(Listening({{3000, {}}}));
  Expect(!baseline.TakesTheForwardingDecision(3000, Listening({{3000, {}}})),
         "a server that sends no listener identity is handled by number, as before");
  Expect(!baseline.TakesTheForwardingDecision(3000, Listening({{3000, {41}}})),
         "nor does a port known without an identity count as replaced once one arrives");
  Expect(baseline.TakesTheForwardingDecision(6000, Listening({{3000, {}}, {6000, {}}})),
         "a new port is still decided without one");
}

void TestAPortThatGoesAndComesBackIsNewAgain() {
  remote::PortBaseline baseline;
  baseline.Take(Listening({{3000, {11}}}));
  Expect(baseline.TakesTheForwardingDecision(3000, Listening({{3000, {12}}})), "decided once");
  const std::vector<std::uint16_t> gone = baseline.ForgetGone(Listening({}));
  Expect(gone == std::vector<std::uint16_t>{3000}, "the port that stopped listening is reported gone");
  Expect(baseline.TakesTheForwardingDecision(3000, Listening({{3000, {13}}})),
         "a port that stopped listening and starts again is new, as before");
}

}

void RegisterRemotePortBaselineTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemotePortBaseline/ANewPortIsDecidedAndAKnownOneIsNot", TestANewPortIsDecidedAndAKnownOneIsNot);
  AddTest(tests, "RemotePortBaseline/AReplacedListenerOnABaselinePortIsDecidedOnce",
          TestAReplacedListenerOnABaselinePortIsDecidedOnce);
  AddTest(tests, "RemotePortBaseline/AReplacedListenerOnADecidedPortIsNotDecidedAgain",
          TestAReplacedListenerOnADecidedPortIsNotDecidedAgain);
  AddTest(tests, "RemotePortBaseline/ASocketClosingIsNoReplacement", TestASocketClosingIsNoReplacement);
  AddTest(tests, "RemotePortBaseline/AnOldServerSendsNoIdentityAndNothingIsReplaced",
          TestAnOldServerSendsNoIdentityAndNothingIsReplaced);
  AddTest(tests, "RemotePortBaseline/APortThatGoesAndComesBackIsNewAgain", TestAPortThatGoesAndComesBackIsNewAgain);
}

}

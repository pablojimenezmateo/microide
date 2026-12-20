#include "TestRunner.h"
#include "TestSupport.h"
#include "TerminalSessionTestAccess.h"
#include "support/TerminalHostMirror.h"

#include "perf/AllocationCounter.h"
#include "terminal/TerminalRowSpace.h"
#include "terminal/TerminalSession.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using terminal::TerminalRowSpace;
using terminal::TerminalRowSpaceChange;

class ObserveAllocations {
 public:
  TerminalRowSpaceChange Observe(TerminalRowSpace& space, const terminal::TerminalSession& session) {
#if MICROIDE_PERF_HARNESS_BUILD
    const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
    const TerminalRowSpaceChange change = space.Observe(session);
#if MICROIDE_PERF_HARNESS_BUILD
    allocations_ += perf::Allocations::DeltaSince(before).allocations;
#endif
    return change;
  }

  std::size_t allocations() const { return allocations_; }

 private:
  std::size_t allocations_ = 0;
};

std::optional<std::size_t> GapRule(const terminal::TerminalSession& session) {
  const std::vector<terminal::TerminalLine> lines = session.SnapshotLines();
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (LineText(lines[i]).find("lines not received yet") != std::string::npos) {
      return i;
    }
  }
  return std::nullopt;
}

void TestObservingGapFillsTrimsAndScreenSwitchesAllocatesNothing() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(100000);
  mirror.client.SetMaxScrollbackLines(100000);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  ObserveAllocations counter;
  TerminalRowSpace space;
  std::size_t shifts = 0;
  for (int round = 0; round < 4; ++round) {
    for (int i = 0; i < 700; ++i) {
      mirror.Write("flood " + std::to_string(i) + "\r\n");
    }
    Expect(mirror.Sync(0), "the flood is withheld");
    mirror.Write("after\r\n");
    Expect(mirror.Sync(), "the line below the gap arrives");
    (void)counter.Observe(space, mirror.client);
    while (const std::optional<std::size_t> rule = GapRule(mirror.client)) {
      mirror.client.RequestHostGapFill(*rule, 3);
      shifts += counter.Observe(space, mirror.client).shifts.size();
    }
  }
  Expect(shifts >= 8, "the gap fills were observed as shifts: " + std::to_string(shifts));

  terminal::TerminalSession local;
  TerminalSessionTestAccess::Reset(local, 5, 20);
  local.SetMaxScrollbackLines(200);
  TerminalRowSpace local_space;
  std::size_t trimmed = 0;
  std::size_t switches = 0;
  for (int round = 0; round < 8; ++round) {
    for (int i = 0; i < 120; ++i) {
      TerminalSessionTestAccess::AppendOutput(local, "line " + std::to_string(i) + "\r\n");
    }
    trimmed += counter.Observe(local_space, local).rows_trimmed;
    TerminalSessionTestAccess::AppendOutput(local, round % 2 == 0 ? "\x1b[?1049h" : "\x1b[?1049l");
    switches += counter.Observe(local_space, local).screen_switched ? 1 : 0;
  }
  Expect(trimmed > 0 && switches == 8, "trims and switches were observed");
#if MICROIDE_PERF_HARNESS_BUILD
  Expect(counter.allocations() == 0,
         "observing the row space allocates nothing, got " + std::to_string(counter.allocations()));
#endif
}

}

void RegisterTerminalRowSpaceAllocationTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalRowSpace/ObservingGapFillsTrimsAndScreenSwitchesAllocatesNothing",
          TestObservingGapFillsTrimsAndScreenSwitchesAllocatesNothing);
}

}

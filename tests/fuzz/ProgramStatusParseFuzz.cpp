#include "terminal/ProgramStatus.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <variant>

namespace {

microide::terminal::ProgramStatusTable& Table() {
  static microide::terminal::ProgramStatusTable table;
  return table;
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  using namespace microide::terminal;
  if (data == nullptr) {
    return 0;
  }
  const std::string_view payload(reinterpret_cast<const char*>(data), size);
  ProgramStatusCommand command = ParseProgramStatus(payload);
  ProgramStatusTable& table = Table();
  if (ProgramStatusRecord* record = std::get_if<ProgramStatusRecord>(&command); record != nullptr) {
    if (!IsValidProgramStatusRecord(*record)) {
      std::abort();
    }
    table.Report(std::move(*record));
  } else if (const ProgramStatusClear* clear = std::get_if<ProgramStatusClear>(&command); clear != nullptr) {
    (void)table.Clear(clear->id);
  }
  if (size > 0 && data[0] == '!') {
    (void)table.DropTransient();
  }
  if (!ProgramStatusTableFault(table.records()).empty()) {
    std::abort();
  }
  for (std::size_t i = 0; i < table.records().size(); ++i) {
    (void)EffectiveProgramApp(table.records(), i);
  }
  return 0;
}

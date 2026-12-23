#pragma once

#include <cstdint>
#include <filesystem>
#include <system_error>
#include <vector>

#include "util/TextFileIO.h"

namespace microide::project {

class WriteExpectation {
 public:
  [[nodiscard]] static WriteExpectation Anything() { return WriteExpectation(Kind::Anything); }
  [[nodiscard]] static WriteExpectation NoFile() { return WriteExpectation(Kind::NoFile); }
  [[nodiscard]] static WriteExpectation Seen(std::vector<util::FileSignature> seen);

  [[nodiscard]] util::WriteTarget target() const {
    return kind_ == Kind::NoFile ? util::WriteTarget::CreateNew : util::WriteTarget::Replace;
  }
  [[nodiscard]] std::error_code Check(const std::filesystem::path& path) const;

 private:
  enum class Kind : std::uint8_t { Anything, NoFile, Seen };
  explicit WriteExpectation(Kind kind) : kind_(kind) {}

  Kind kind_;
  std::vector<util::FileSignature> seen_;
};

[[nodiscard]] std::error_code ChangedUnseenError();

}

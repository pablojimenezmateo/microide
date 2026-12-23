#include "project/FileWriteGate.h"

#include "project/LocalTreeOps.h"

#include <algorithm>
#include <system_error>
#include <utility>

#include <cerrno>
#include <unistd.h>

namespace microide::project {

namespace {

class LocalGate final : public FileWriteGate {
 public:
  Result WriteText(const std::filesystem::path& path,
                   std::string_view text,
                   const WriteExpectation& expect,
                   Signature signature) override {
    return WriteTextLocally(path, text, expect, signature, {});
  }

  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return ApplyLocalTreeOps(ops);
  }

  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    for (const std::filesystem::path& path : staged) {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  }
};

class ChangedUnseenCategory final : public std::error_category {
 public:
  const char* name() const noexcept override { return "microide.write"; }
  std::string message(int) const override { return "it changed on disk meanwhile; it was left as it is"; }
};

}

std::error_code ChangedUnseenError() {
  static const ChangedUnseenCategory category;
  return {1, category};
}

WriteExpectation WriteExpectation::Seen(std::vector<util::FileSignature> seen) {
  WriteExpectation expect(Kind::Seen);
  expect.seen_ = std::move(seen);
  return expect;
}

std::error_code WriteExpectation::Check(const std::filesystem::path& path) const {
  if (kind_ != Kind::Seen) {
    return {};
  }
  const util::FileSignature current = util::StatFileSignature(path);
  if (!current.exists && !current.error) {
    return {};
  }
  const bool known = !current.error && std::ranges::any_of(seen_, [&](const util::FileSignature& seen) {
    return util::DiskHoldsSeenContent(path, current, seen);
  });
  return known ? std::error_code{} : ChangedUnseenError();
}

FileWriteGate::Result WriteTextLocally(const std::filesystem::path& path, std::string_view text,
                                       const WriteExpectation& expect, FileWriteGate::Signature signature,
                                       const std::filesystem::path& staging) {
  FileWriteGate::Result result;
  result.error = expect.Check(path);
  if (result.error) {
    return result;
  }
  result.ok = util::WriteTextFileAtomically(path, text, &result.error, expect.target(), staging);
  if (result.ok && signature == FileWriteGate::Signature::Capture) {
    result.signature = util::SignatureForKnownContent(path, text);
  }
  return result;
}

bool FileWriteGate::IsReadOnly(const std::filesystem::path& path) const {
  std::error_code error;
  const std::filesystem::file_status status = std::filesystem::status(path, error);
  if (error || !std::filesystem::is_regular_file(status)) {
    return false;
  }
  return ::access(path.c_str(), W_OK) != 0 && errno == EACCES;
}

bool FileWriteGate::MakeWritable(const std::filesystem::path& path) {
  std::error_code error;
  std::filesystem::permissions(path, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add, error);
  return !error && !IsReadOnly(path);
}

FileWriteGate& LocalFileWriteGate() {
  static LocalGate gate;
  return gate;
}

}

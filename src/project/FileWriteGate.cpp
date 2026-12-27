#include "project/FileWriteGate.h"

#include "platform/Trash.h"
#include "project/LocalTreeOps.h"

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

}

FileWriteGate::TreeOp MoveToTrash(std::filesystem::path path) {
  return FileWriteGate::TreeOp{.kind = FileWriteGate::TreeOp::Kind::Trash,
                               .path = std::move(path),
                               .new_path = {},
                               .overwrite = false,
                               .recursive = false,
                               .trash = platform::SystemTrashFolder()};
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

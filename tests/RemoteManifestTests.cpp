#include "TestSupport.h"

#include "project/remote/RemoteManifest.h"
#include "util/ByteCodec.h"

#include <string>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

using project::remote::DecodeManifestRows;
using project::remote::EncodeManifestRows;
using project::remote::IsSafeRelativePath;
using project::remote::ManifestEntryKind;
using project::remote::ManifestRow;

ManifestRow FileRow(std::string path, std::string_view content) {
  ManifestRow row;
  row.path = std::move(path);
  row.size = content.size();
  row.mode = 0644;
  row.mtime_ns = 1'700'000'000'123'456'789;
  row.hash = util::HashContent(content);
  return row;
}

void TestRemoteManifestRoundTrip() {
  std::vector<ManifestRow> rows = {
      FileRow("src/a.cpp", "a"),
      FileRow("src/a.h", "b"),
      FileRow("src/sub/deep/name.txt", "c"),
      FileRow("tools/run.sh", "#!/bin/sh\n"),
  };
  rows[3].mode = 0755;
  ManifestRow link;
  link.path = "tools/latest";
  link.kind = ManifestEntryKind::Symlink;
  link.link_target = "run.sh";
  rows.push_back(link);
  ManifestRow module;
  module.path = "vendor/lib";
  module.kind = ManifestEntryKind::Submodule;
  module.mtime_ns = -5;
  rows.push_back(module);
  ManifestRow unreadable;
  unreadable.path = "z/secret";
  unreadable.kind = ManifestEntryKind::Unreadable;
  unreadable.size = 7;
  unreadable.mode = 0600;
  unreadable.mtime_ns = 42;
  rows.push_back(unreadable);

  std::string bytes;
  EncodeManifestRows(rows, bytes);
  std::vector<ManifestRow> decoded;
  Expect(DecodeManifestRows(bytes, decoded), "a well-formed chunk decodes");
  Expect(decoded == rows, "every row survives the trip, kinds, modes and hashes included");

  std::size_t path_bytes = 0;
  for (const ManifestRow& row : rows) {
    path_bytes += row.path.size();
  }
  Expect(bytes.size() < path_bytes + rows.size() * 48, "paths are prefix-compressed");

  Expect(DecodeManifestRows(bytes, decoded) && decoded.size() == rows.size() * 2,
         "chunks append");
}

void TestRemoteManifestRejectsUnsafePaths() {
  for (const char* path : {"", "/etc/passwd", "../x", "a/../b", "a//b", "a/./b", "a/", "./a",
                           "a\\b"}) {
    Expect(!IsSafeRelativePath(path), std::string("unsafe: '") + path + "'");
  }
  Expect(!IsSafeRelativePath(std::string("a\0b", 3)), "an embedded NUL is unsafe");
  Expect(!IsSafeRelativePath(std::string(256, 'x')), "a component over 255 bytes is unsafe");
  for (const char* path : {"a", "a/b", ".hidden/x", "a..b", "..a/b"}) {
    Expect(IsSafeRelativePath(path), std::string("safe: '") + path + "'");
  }

  std::vector<ManifestRow> rows = {FileRow("ok", "x")};
  std::string bytes;
  EncodeManifestRows(rows, bytes);
  std::string forged;
  util::PutVarint(forged, 1);
  util::PutVarint(forged, 0);
  util::PutBytes(forged, "../../.bashrc");
  forged.push_back('\0');
  util::PutVarint(forged, 1);
  util::PutVarint(forged, 0644);
  util::PutVarint(forged, 0);
  forged.append(32, 'h');
  std::vector<ManifestRow> decoded;
  Expect(DecodeManifestRows(bytes, decoded) && decoded.size() == 1, "the good chunk decodes");
  Expect(!DecodeManifestRows(forged, decoded), "a path escaping the root is refused");
  Expect(decoded.size() == 1, "a refused chunk leaves nothing behind");
}

ManifestRow LinkRow(std::string path, std::string target) {
  ManifestRow row;
  row.path = std::move(path);
  row.kind = ManifestEntryKind::Symlink;
  row.mode = 0777;
  row.link_target = std::move(target);
  return row;
}

void TestRemoteManifestRejectsLinksOutOfTheRoot() {
  const auto decodes = [](const ManifestRow& row, bool* outside) {
    std::string bytes;
    EncodeManifestRows(&row, 1, bytes);
    std::vector<ManifestRow> decoded;
    return DecodeManifestRows(bytes, decoded, outside);
  };
  for (const auto& [path, target] : std::vector<std::pair<std::string, std::string>>{
           {"x", "/home/me/.ssh/id_rsa"},
           {"x", "../outside"},
           {"a/b/x", "../../../outside"},
           {"x", "a/up/../outside"},
           {"a/x", "../b/../../outside"}}) {
    bool outside = false;
    Expect(!decodes(LinkRow(path, target), &outside) && outside,
           "a link the host names out of the project is refused as a path outside it: " + path + " -> " + target);
  }
  for (const auto& [path, target] : std::vector<std::pair<std::string, std::string>>{
           {"x", "a.txt"}, {"d/loop", "."}, {"d/up", ".."}, {"a/b/x", "../../c/d"}, {"x", "./a//b/"}, {"x", "..a"}}) {
    bool outside = false;
    Expect(decodes(LinkRow(path, target), &outside) && !outside,
           "a link inside the project is taken: " + path + " -> " + target);
  }
}

void TestRemoteManifestRejectsMalformedBytes() {
  std::vector<ManifestRow> rows = {FileRow("a", "1"), FileRow("ab", "2")};
  std::string bytes;
  EncodeManifestRows(rows, bytes);
  std::vector<ManifestRow> decoded;
  for (std::size_t cut = 0; cut < bytes.size(); ++cut) {
    Expect(!DecodeManifestRows(std::string_view(bytes).substr(0, cut), decoded) &&
               decoded.empty(),
           "a truncated chunk is refused whole");
  }
  Expect(!DecodeManifestRows(bytes + "x", decoded), "trailing bytes are refused");
  std::string huge_count;
  util::PutVarint(huge_count, 1ull << 40);
  Expect(!DecodeManifestRows(huge_count, decoded), "a count the payload cannot hold is refused");
  ManifestRow unreadable;
  unreadable.path = "a";
  unreadable.kind = ManifestEntryKind::Unreadable;
  std::string unknown_kind;
  EncodeManifestRows(&unreadable, 1, unknown_kind);
  const std::size_t kind_at = unknown_kind.find('\x03');
  Expect(kind_at != std::string::npos, "the kind byte is found");
  unknown_kind[kind_at] = '\x04';
  Expect(!DecodeManifestRows(unknown_kind, decoded) && decoded.empty(), "a kind past the last one is refused");
}

void TestRemoteManifestForgedCountReservesNoMoreThanAChunk() {
  std::string forged;
  util::PutVarint(forged, 200'000);
  forged.append(1u << 20, '\xff');
  std::vector<ManifestRow> rows;
  Expect(!DecodeManifestRows(forged, rows), "the forged chunk is refused");
  Expect(rows.empty(), "and leaves no row behind");
  Expect(rows.capacity() <= (1u << 16),
         "having reserved at most a chunk: " + std::to_string(rows.capacity()) + " rows");
}

}

void RegisterRemoteManifestTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteManifest/RoundTrip", TestRemoteManifestRoundTrip);
  AddTest(tests, "RemoteManifest/RejectsUnsafePaths", TestRemoteManifestRejectsUnsafePaths);
  AddTest(tests, "RemoteManifest/RejectsLinksOutOfTheRoot", TestRemoteManifestRejectsLinksOutOfTheRoot);
  AddTest(tests, "RemoteManifest/RejectsMalformedBytes", TestRemoteManifestRejectsMalformedBytes);
  AddTest(tests, "RemoteManifest/ForgedCountReservesNoMoreThanAChunk",
          TestRemoteManifestForgedCountReservesNoMoreThanAChunk);
}

}

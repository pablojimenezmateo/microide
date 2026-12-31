#include "editor/TextViewport.h"

#include "project/FileWriteGate.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "editor/SaveNormalization.h"
#include "editor/TextLayout.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "util/Log.h"
#include "util/Sha256.h"
#include "util/TraceFlags.h"

namespace microide::editor {
namespace {

struct LineEndingMetadata {
  util::LineEnding line_ending = util::LineEnding::LF;
  bool mixed_line_endings = false;
  bool has_cr = false;
};

LineEndingMetadata AnalyzeLineEndings(std::string_view content) {
  const std::size_t first_cr = content.find('\r');
  if (first_cr == std::string_view::npos) {
    return LineEndingMetadata{};
  }

  std::size_t crlf = 0;
  std::size_t lf = std::count(content.begin(), content.begin() + first_cr, '\n');
  std::size_t cr = 0;
  for (std::size_t i = first_cr; i < content.size(); ++i) {
    if (content[i] == '\r') {
      if (i + 1 < content.size() && content[i + 1] == '\n') {
        ++crlf;
        ++i;
      } else {
        ++cr;
      }
    } else if (content[i] == '\n') {
      ++lf;
    }
  }

  LineEndingMetadata metadata;
  metadata.has_cr = crlf > 0 || cr > 0;
  const std::size_t present_styles =
      (crlf > 0 ? 1 : 0) + (lf > 0 ? 1 : 0) + (cr > 0 ? 1 : 0);
  metadata.mixed_line_endings = present_styles > 1;
  if (crlf >= lf && crlf >= cr && crlf > 0) {
    metadata.line_ending = util::LineEnding::CRLF;
  } else if (lf >= cr && lf > 0) {
    metadata.line_ending = util::LineEnding::LF;
  } else if (cr > 0) {
    metadata.line_ending = util::LineEnding::CR;
  }
  return metadata;
}

template <typename Bytes>
void CanonicalizeLineEndingsInPlace(Bytes& bytes) {
  char* const data = bytes.data();
  const char* const end = data + bytes.size();
  char* out = static_cast<char*>(std::memchr(data, '\r', bytes.size()));
  if (out == nullptr) {
    return;
  }
  const char* in = out;
  while (in < end) {
    *out++ = '\n';
    ++in;
    if (in < end && *in == '\n') {
      ++in;
    }
    const void* const next = std::memchr(in, '\r', static_cast<std::size_t>(end - in));
    const char* const stop = next != nullptr ? static_cast<const char*>(next) : end;
    std::memmove(out, in, static_cast<std::size_t>(stop - in));
    out += stop - in;
    in = stop;
  }
  bytes.resize(static_cast<std::size_t>(out - data));
}

template <typename Bytes>
Bytes CanonicalLfCopy(std::string_view content, const LineEndingMetadata& metadata) {
  Bytes canonical(content.begin(), content.end());
  if (metadata.has_cr) {
    CanonicalizeLineEndingsInPlace(canonical);
  }
  return canonical;
}

std::vector<std::string> SplitOnLineFeedOnly(std::string_view content) {
  std::vector<std::string> lines;
  std::size_t start = 0;
  for (std::size_t i = 0; i < content.size(); ++i) {
    if (content[i] == '\n') {
      lines.emplace_back(content.substr(start, i - start));
      start = i + 1;
    }
  }
  lines.emplace_back(content.substr(start));
  return lines;
}

}

bool TextViewport::OpenFile(const std::filesystem::path& path) {
  util::PerformanceTrace::ScopeLabel perf_label("TextViewport::OpenFile");
  perf_label.Field("path", path);
  util::PerformanceTrace::Scope perf_scope(perf_label.View());
  const util::FileSignature before_the_read = util::StatFileSignature(path);
  std::optional<std::string> content;
  {
    util::PerformanceTrace::Scope scope("TextViewport::OpenFile::ReadTextFile");
    content = util::ReadTextFile(path);
  }
  if (!content.has_value()) {
    return false;
  }
  if (!AdoptFileContent(path, std::move(*content))) {
    return false;
  }
  RecordReadAs(before_the_read);
  TraceBufferIo("read");
  return true;
}

template <typename Bytes>
TextViewport::ClassifiedContent TextViewport::ClassifyBytes(Bytes bytes) {
  ClassifiedContent classified;
  const auto view = [&bytes] { return std::string_view(bytes.data(), bytes.size()); };
  classified.raw_content_hash = util::QuickContentHash(view());
  classified.raw_size = bytes.size();

  LineEndingMetadata metadata;
  {
    util::PerformanceTrace::Scope scope("TextViewport::ClassifyContent::Classify");
    classified.encoding = DetectEncoding(view());
    if (classified.encoding != TextEncoding::Bytes && util::HasUtf8Bom(view())) {
      bytes.erase(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(util::kUtf8Bom.size()));
      classified.encoding = DetectEncoding(view());
      classified.utf8_bom = true;
    }
    metadata = AnalyzeLineEndings(view());
  }
  classified.line_ending = metadata.line_ending;
  classified.mixed_line_endings = metadata.mixed_line_endings;
  if (classified.encoding == TextEncoding::Bytes) {
    classified.text = util::OwnedText(std::move(bytes));
    classified.line_ending = LineEnding::LF;
    classified.mixed_line_endings = false;
    return classified;
  }
  {
    util::PerformanceTrace::Scope scope("TextViewport::ClassifyContent::CanonicalizeLineEndings");
    if (metadata.has_cr) {
      CanonicalizeLineEndingsInPlace(bytes);
    }
    classified.text = util::OwnedText(std::move(bytes));
  }
  return classified;
}

TextViewport::ClassifiedContent TextViewport::ClassifyContent(std::string bytes) {
  return ClassifyBytes(std::move(bytes));
}

TextViewport::ClassifiedContent TextViewport::ClassifyContent(util::LargeVector<char> bytes) {
  return ClassifyBytes(std::move(bytes));
}

bool TextViewport::AdoptClassifiedContent(const std::filesystem::path& path,
                                          ClassifiedContent content) {
  EnsureDocument();
  if (content.encoding == TextEncoding::Bytes) {
    ResetState(SplitOnLineFeedOnly(content.text), path, LineEnding::LF,
               false, content.encoding, false,
               false);
    RecordOpenedContentHash(content.raw_content_hash, content.raw_size);
    return true;
  }
  {
    util::PerformanceTrace::Scope scope("TextViewport::AdoptClassifiedContent::ResetStateFromText");
    ResetStateFromText(std::move(content.text), path, content.line_ending,
                       content.mixed_line_endings, content.encoding, false, false);
  }
  document_->utf8_bom = content.utf8_bom;
  RecordOpenedContentHash(content.raw_content_hash, content.raw_size);
  return true;
}

void TextViewport::RecordOpenedContentHash(std::size_t raw_content_hash, std::size_t raw_size) {
  if (!document_->disk_signature.exists || document_->disk_signature.error) {
    return;
  }
  document_->disk_signature.has_content_hash = true;
  document_->disk_signature.content_hash = raw_content_hash;
  if (document_->disk_signature.size != raw_size) {
    document_->disk_signature.size = raw_size;
    document_->disk_signature.racy = true;
  }
}

namespace {

bool BufferIoTraceEnabled() { return util::trace_flags::kBufferIo; }

void TraceSaveWriting(const TextViewport::PreparedSave& prepared, const TextViewport::WrittenSave& written) {
  if (!BufferIoTraceEnabled()) {
    return;
  }
  const util::FileSignature& disk = prepared.disk_signature;
  util::Log(std::format(
      "microide buffer-io: writing path={} doc={} rev={} dirty={} bytes={} sha={} "
      "disk_exists={} disk_size={} disk_mtime={} disk_racy={} eol={} trim={} final_newline={}",
      prepared.path.string(), prepared.document, prepared.content_revision, prepared.dirty ? 1 : 0,
      written.bytes, written.digest, disk.exists ? 1 : 0, disk.size, disk.mtime_ticks, disk.racy ? 1 : 0,
      util::LineEndingLabel(prepared.line_ending), prepared.trim_trailing_whitespace ? 1 : 0,
      prepared.ensure_final_newline ? 1 : 0));
}


std::string BufferIoDigest(std::string_view bytes) {
  if (!BufferIoTraceEnabled()) {
    return {};
  }
  util::Sha256 sha;
  sha.Update(bytes);
  return sha.FinishHex().substr(0, 12);
}

}

void TextViewport::TraceBufferIo(std::string_view event) const {
  if (!BufferIoTraceEnabled() || document_ == nullptr) {
    return;
  }
  util::Log(BufferIoTraceLine(event));
}

void TextViewport::TraceBufferIo(std::string_view event, std::string_view bytes) const {
  if (!BufferIoTraceEnabled() || document_ == nullptr) {
    return;
  }
  TraceBufferIo(event, bytes.size(), BufferIoDigest(bytes));
}

void TextViewport::TraceBufferIo(std::string_view event, std::size_t size, std::string_view sha) const {
  if (!BufferIoTraceEnabled() || document_ == nullptr) {
    return;
  }
  util::Log(BufferIoTraceLine(event, size, sha));
}

std::string TextViewport::BufferIoTraceLine(std::string_view event) const {
  if (document_ == nullptr) {
    return {};
  }
  if (document_->lines.ByteSize() > kBufferIoDigestBudgetBytes) {
    return BufferIoTraceLine(event, document_->lines.ByteSize(), "unhashed");
  }
  const std::string bytes = SerializeDocumentText();
  util::Sha256 sha;
  sha.Update(bytes);
  return BufferIoTraceLine(event, bytes.size(), sha.FinishHex().substr(0, 12));
}

std::string TextViewport::BufferIoTraceLine(std::string_view event, std::size_t size,
                                            std::string_view sha) const {
  const util::FileSignature& disk = document_->disk_signature;
  return std::format(
      "microide buffer-io: {} path={} doc={} rev={} dirty={} bytes={} sha={} "
      "disk_exists={} disk_size={} disk_mtime={} disk_racy={} eol={}",
      event, document_->path.string(), static_cast<const void*>(document_.get()),
      content_revision(), document_->dirty ? 1 : 0, size, sha,
      disk.exists ? 1 : 0, disk.size, disk.mtime_ticks, disk.racy ? 1 : 0,
      util::LineEndingLabel(document_->line_ending));
}

bool TextViewport::Save(project::FileWriteGate& gate, std::error_code* error, SaveTransforms transforms) {
  std::optional<PreparedSave> prepared = PrepareSave(transforms);
  if (!prepared.has_value()) {
    return false;
  }
  return ApplyWrittenSave(*prepared, WritePreparedSave(*prepared, gate), error);
}

std::optional<TextViewport::PreparedSave> TextViewport::PrepareSave(SaveTransforms transforms) {
  EnsureDocument();
  if (document_->path.empty() || read_only_) {
    return std::nullopt;
  }
  FlushActiveUndoGroup();
  const bool opaque = document_->encoding == TextEncoding::Bytes;
  const bool wants_transform = transforms == SaveTransforms::Apply && !opaque;
  return PreparedSave{
      .document = document_.get(),
      .load_generation = document_->load_generation,
      .path = document_->path,
      .snapshot = document_->lines.SnapshotDocument(),
      .line_ending = wants_transform ? save_line_ending_override_.value_or(document_->line_ending)
                                     : document_->line_ending,
      .buffer_line_ending = document_->line_ending,
      .utf8_bom = document_->utf8_bom,
      .trim_trailing_whitespace = wants_transform && save_trim_trailing_whitespace_,
      .ensure_final_newline = wants_transform && save_ensure_final_newline_,
      .content_revision = content_revision(),
      .save_point = document_->undo_history.CaptureSavePoint(),
      .dirty = document_->dirty,
      .disk_signature = document_->disk_signature,
      .own_write = document_->own_write,
  };
}

std::string TextViewport::SavedText(const PreparedSave& prepared, const WrittenSave& written) {
  return written.normalized.has_value() ? util::SerializeLines(*written.normalized, prepared.line_ending)
                                        : TextSnapshot{.lines = prepared.snapshot, .line_ending = prepared.line_ending}.Serialize();
}

void TextViewport::LastOwnWrite::Note(const std::filesystem::path& path, const util::FileSignature& signature) {
  std::lock_guard lock(mutex_);
  path_ = path;
  signature_ = signature;
}

std::optional<util::FileSignature> TextViewport::LastOwnWrite::To(const std::filesystem::path& path) const {
  std::lock_guard lock(mutex_);
  return signature_.exists && path_ == path ? std::optional(signature_) : std::nullopt;
}

project::WriteExpectation TextViewport::ExpectationOf(const PreparedSave& prepared) {
  std::vector<util::FileSignature> seen;
  if (prepared.disk_signature.exists) {
    seen.push_back(prepared.disk_signature);
  }
  if (const std::optional<util::FileSignature> own = prepared.own_write->To(prepared.path)) {
    seen.push_back(*own);
  }
  return seen.empty() ? project::WriteExpectation::NoFile() : project::WriteExpectation::Seen(std::move(seen));
}

TextViewport::WrittenSave TextViewport::WritePreparedSave(const PreparedSave& prepared,
                                                         project::FileWriteGate& gate) {
  WrittenSave written;
  if (prepared.trim_trailing_whitespace || prepared.ensure_final_newline) {
    std::vector<std::string> normalized = prepared.snapshot.ToLines();
    bool changed = prepared.trim_trailing_whitespace && TrimTrailingWhitespace(normalized);
    if (prepared.ensure_final_newline && EnsureSingleFinalNewline(normalized)) {
      changed = true;
    }
    if (changed) {
      written.normalized = std::move(normalized);
    }
  }
  std::string text = SavedText(prepared, written);
  if (prepared.utf8_bom) {
    text.insert(0, util::kUtf8Bom);
  }
  written.bytes = text.size();
  written.digest = BufferIoDigest(text);
  TraceSaveWriting(prepared, written);
  written.result =
      gate.WriteText(prepared.path, text, ExpectationOf(prepared), project::FileWriteGate::Signature::Capture);
  if (written.result.ok) {
    prepared.own_write->Note(prepared.path, written.result.signature);
  }
  return written;
}

std::vector<TextViewport::ChangedLines> TextViewport::LinesThatDifferFrom(std::span<const std::string> wanted) const {
  const std::size_t held = document_->lines.size();
  const std::size_t in_both = std::min(held, wanted.size());
  std::vector<ChangedLines> parts;
  const auto part_at = [&parts](std::size_t line) -> ChangedLines& {
    if (parts.empty() || parts.back().start_line + parts.back().before_lines.size() != line) {
      parts.push_back(ChangedLines{.start_line = line});
    }
    return parts.back();
  };
  for (std::size_t line = 0; line < in_both; ++line) {
    if (const std::string_view now = document_->lines.LineView(line); now != wanted[line]) {
      ChangedLines& part = part_at(line);
      part.before_lines.push_back(now);
      part.after_lines.push_back(wanted[line]);
    }
  }
  for (std::size_t line = in_both; line < held; ++line) {
    part_at(line).before_lines.push_back(document_->lines.LineView(line));
  }
  if (in_both < wanted.size()) {
    LineBlob& added = part_at(in_both).after_lines;
    for (const std::string& line : wanted.subspan(in_both)) {
      added.push_back(line);
    }
  }
  return parts;
}

bool TextViewport::ApplyWrittenSave(const PreparedSave& prepared, WrittenSave written, std::error_code* error) {
  if (!IsDocumentOf(prepared)) {
    return false;
  }
  document_->last_write_failed = !written.result.ok && written.result.error != project::ChangedUnseenError();
  if (!written.result.ok) {
    if (error != nullptr) {
      *error = written.result.error;
    }
    return false;
  }
  const bool unchanged = content_revision() == prepared.content_revision;
  const bool converts_endings = prepared.buffer_line_ending != prepared.line_ending;
  const bool history_holds_endings = !converts_endings || (unchanged && SetLineEnding(prepared.line_ending));
  document_->line_ending = prepared.line_ending;
  if (unchanged && written.normalized.has_value()) {
    RetireRowInsets();
    const ViewState pre_normalize_view = CaptureViewState();
    (void)CommitChangedLines(LinesThatDifferFrom(*written.normalized), pre_normalize_view, {});
    RestoreViewState(pre_normalize_view);
    ScrollToPlace(pre_normalize_view.top);
    ClampCaretSetToDocument();
    PruneCoincidentSecondaryCarets();
    ClampScrollState();
  }
  if (unchanged) {
    document_->mixed_line_endings = false;
    document_->dirty = false;
    if (history_holds_endings) {
      document_->undo_history.MarkSaved();
    } else {
      document_->undo_history.MarkNoPositionSaved();
    }
  } else if (written.normalized.has_value() || !history_holds_endings) {
    document_->undo_history.MarkNoPositionSaved();
  } else {
    document_->undo_history.MarkSavedAt(prepared.save_point);
    document_->dirty = !document_->undo_history.IsAtSavePoint(prepared.save_point);
  }
  document_->disk_signature = written.result.signature;
  TraceBufferIo("write", written.bytes, written.digest);
  return true;
}

TextViewport::DiskConflict TextViewport::DetectDiskConflict() const {
  if (!document_->disk_signature.exists || document_->path.empty()) {
    return DiskConflict::None;
  }
  const util::FileSignature current = util::StatFileSignature(document_->path);
  if (current.error) {
    return DiskConflict::StatError;
  }
  if (!current.exists) {
    return DiskConflict::Vanished;
  }
  return DiskContentUnchanged(current) ? DiskConflict::None : DiskConflict::Changed;
}

bool TextViewport::DiskContentUnchanged(const util::FileSignature& current) const {
  const bool reads = !current.SameContentAs(document_->disk_signature) && CouldConfirmDiskContent(current);
  if (reads) {
    util::AddPerformanceCounter(util::PerfCounterId::ExternalChangeConfirmInlineReads);
  }
  if (!util::DiskHoldsSeenContent(document_->path, current, document_->disk_signature)) {
    return false;
  }
  return !reads || ConfirmDiskContentUnchanged(current, document_->disk_signature.content_hash);
}

bool TextViewport::CouldConfirmDiskContent(const util::FileSignature& current) const {
  return current.ContentCouldConfirm(document_->disk_signature);
}

bool TextViewport::ConfirmDiskContentUnchanged(const util::FileSignature& current,
                                               std::uint64_t disk_content_hash) const {
  if (disk_content_hash != document_->disk_signature.content_hash) {
    return false;
  }
  document_->disk_signature.mtime_ticks = current.mtime_ticks;
  document_->disk_signature.racy = current.racy;
  return true;
}

bool TextViewport::HoldsSameFileContentAs(const TextViewport& other) const {
  if (document_ == nullptr || other.document_ == nullptr) {
    return false;
  }
  if (document_ == other.document_) {
    return true;
  }
  const DocumentState& mine = *document_;
  const DocumentState& theirs = *other.document_;
  const auto utf8_family = [](TextEncoding encoding) {
    return encoding == TextEncoding::ASCII || encoding == TextEncoding::UTF8;
  };
  if (mine.line_ending != theirs.line_ending ||
      mine.mixed_line_endings != theirs.mixed_line_endings || mine.utf8_bom != theirs.utf8_bom ||
      !(mine.encoding == theirs.encoding ||
        (utf8_family(mine.encoding) && utf8_family(theirs.encoding)))) {
    return false;
  }
  return mine.lines.SameTextAs(theirs.lines);
}

void TextViewport::AdoptDiskBaselineOf(const TextViewport& other) {
  EnsureDocument();
  FlushActiveUndoGroup();
  if (other.document_ != nullptr) {
    document_->disk_signature = other.document_->disk_signature;
  }
  document_->dirty = false;
  document_->undo_history.MarkSaved();
  TraceBufferIo("adopt-baseline");
}

void TextViewport::NoteDiskChangedUnderEdits() {
  if (document_ != nullptr && document_->dirty) {
    document_->undo_history.MarkNoPositionSaved();
  }
}

void TextViewport::ReportDiskChangeUnderEdits(const util::FileSignature& on_disk) {
  if (document_ == nullptr || !document_->dirty) {
    return;
  }
  NoteDiskChangedUnderEdits();
  document_->reported_disk_change = DiskChangeReport{.base = document_->disk_signature, .on_disk = on_disk};
}

bool TextViewport::DiskChangeAlreadyReported(const util::FileSignature& current) const {
  const std::optional<DiskChangeReport>& report = document_->reported_disk_change;
  return report.has_value() && report->base.SameStatAs(document_->disk_signature) &&
         report->on_disk.SameStatAs(current);
}

bool TextViewport::DirtyWithACleanPosition() const {
  return document_ != nullptr && document_->dirty && document_->undo_history.HasSavedPosition();
}

bool TextViewport::RevertToDiskContent(const TextViewport& disk) {
  EnsureDocument();
  if (disk.document_ == nullptr || line_ending() != disk.line_ending() ||
      has_mixed_line_endings() != disk.has_mixed_line_endings() ||
      encoding() != disk.encoding() || has_utf8_bom() != disk.has_utf8_bom()) {
    return false;
  }
  if (!HoldsSameFileContentAs(disk)) {
    const TextBuffer& source = disk.lines();
    const TextPosition caret{cursor_line_, cursor_column_};
    ClearSecondaryCarets();
    if (!ReplaceLines(0, document_->lines.size(), source.SliceLinesBlob(0, source.size()),
                      true)) {
      return false;
    }
    const std::size_t line = std::min(caret.line, document_->lines.size() - 1);
    MoveCursorTo(line, std::min(caret.column, document_->lines.LineLength(line)));
  }
  AdoptDiskBaselineOf(disk);
  return true;
}

void TextViewport::LoadContent(std::string_view content,
                               const std::filesystem::path& path,
                               std::optional<LineEnding> line_ending) {
  EnsureDocument();
  TextEncoding encoding = DetectEncoding(content);
  if (encoding == TextEncoding::Bytes) {
    ResetState(SplitOnLineFeedOnly(content), path, line_ending.value_or(LineEnding::LF),
               false, encoding, false, false);
  } else {
    const bool utf8_bom = util::HasUtf8Bom(content);
    if (utf8_bom) {
      content.remove_prefix(util::kUtf8Bom.size());
      encoding = DetectEncoding(content);
    }
    const LineEndingMetadata metadata = AnalyzeLineEndings(content);
    ResetStateFromText(util::OwnedText(CanonicalLfCopy<util::LargeVector<char>>(content, metadata)), path,
                       line_ending.value_or(metadata.line_ending),
                       line_ending.has_value() ? false : metadata.mixed_line_endings,
                       encoding, false, false);
    document_->utf8_bom = utf8_bom;
  }
  if (!path.empty()) {
    TraceBufferIo("load-content");
  }
}

bool TextViewport::ApplyFormattedText(std::string_view text) {
  EnsureDocument();
  if (read_only_) {
    return false;
  }
  const bool utf8_bom = util::HasUtf8Bom(text);
  if (utf8_bom != document_->utf8_bom || DetectEncoding(text) == TextEncoding::Bytes) {
    ReloadPreservingViewState(text);
    return true;
  }
  if (utf8_bom) {
    text.remove_prefix(util::kUtf8Bom.size());
  }
  const std::string canonical = CanonicalLfCopy<std::string>(text, AnalyzeLineEndings(text));
  std::vector<std::string_view> lines;
  for (std::size_t start = 0;;) {
    const std::size_t newline = canonical.find('\n', start);
    lines.push_back(std::string_view(canonical).substr(
        start, newline == std::string::npos ? std::string::npos : newline - start));
    if (newline == std::string::npos) {
      break;
    }
    start = newline + 1;
  }

  const TextBuffer& buffer = document_->lines;
  const std::size_t old_count = buffer.size();
  const std::size_t new_count = lines.size();
  std::size_t prefix = 0;
  while (prefix < old_count && prefix < new_count && buffer.LineView(prefix) == lines[prefix]) {
    ++prefix;
  }
  if (prefix == old_count && prefix == new_count) {
    return false;
  }
  std::size_t suffix = 0;
  while (suffix < old_count - prefix && suffix < new_count - prefix &&
         buffer.LineView(old_count - 1 - suffix) == lines[new_count - 1 - suffix]) {
    ++suffix;
  }
  if (prefix + suffix == new_count) {
    if (prefix > 0) {
      --prefix;
    } else {
      --suffix;
    }
  }
  std::vector<std::string> middle(lines.begin() + static_cast<std::ptrdiff_t>(prefix),
                                  lines.end() - static_cast<std::ptrdiff_t>(suffix));

  const std::size_t cursor_line_before = cursor_line();
  const std::size_t cursor_column_before = cursor_column();
  const std::size_t scroll_line_before = scroll_line();
  const std::size_t horizontal_scroll_before = horizontal_scroll();
  const std::optional<SelectionRange> selection_before = selection_range();
  const bool changed = ReplaceLines(prefix, old_count - suffix, std::move(middle));
  ApplyRestoredViewState(cursor_line_before, cursor_column_before, scroll_line_before,
                         horizontal_scroll_before, selection_before);
  ClampCaretSetToDocument();
  DedupeSecondaryCaretsAgainstPrimary();
  return changed;
}

std::string TextViewport::SerializeDocumentText(std::optional<LineEnding> line_ending) const {
  const std::string_view separator = util::LineEndingSeparator(line_ending.value_or(document_->line_ending));
  std::string text(document_->utf8_bom ? util::kUtf8Bom : std::string_view{});
  if (separator == "\n") {
    document_->lines.AppendWholeText(text);
  } else {
    std::string newline_joined;
    document_->lines.AppendWholeText(newline_joined);
    util::AppendWithNewlinesAs(newline_joined, separator, text);
  }
  util::AddPerformanceCounterWithItsThread(util::PerfCounterId::EditorDocumentSerializedBytes, text.size());
  return text;
}

void TextViewport::LoadLines(std::vector<std::string> lines, const std::filesystem::path& path,
                            LineEnding line_ending) {
  EnsureDocument();
  ResetState(std::move(lines), path, line_ending, false,
             TextEncoding::ASCII, false, true);
  RefreshEncoding();
}

void TextViewport::SetPath(const std::filesystem::path& path) {
  EnsureDocument();
  SetDocumentPath(path);
}

void TextViewport::AdoptDiskSignature(const util::FileSignature& signature) {
  EnsureDocument();
  document_->disk_signature = signature;
}

void TextViewport::RecordReadAs(const util::FileSignature& before_the_read) {
  EnsureDocument();
  const util::FileSignature adopted = document_->disk_signature;
  document_->disk_signature = before_the_read;
  if (adopted.has_content_hash) {
    RecordOpenedContentHash(adopted.content_hash, adopted.size);
  }
}

void TextViewport::RebindToPath(const std::filesystem::path& path,
                                const util::FileSignature& signature) {
  EnsureDocument();
  SetDocumentPath(path);
  document_->disk_signature = signature;
}

void TextViewport::SetDirty(bool dirty) {
  EnsureDocument();
  const bool cleaned = document_->dirty && !dirty;
  document_->dirty = dirty;
  if (cleaned) {
    TraceBufferIo("set-clean");
  }
  if (dirty) {
    document_->placeholder = false;
  }
}

std::string TextViewport::LineEndingLabel() const {
  const std::string base = util::LineEndingLabel(document_->line_ending);
  const std::string upper =
      base == "crlf" ? "CRLF" : base == "cr" ? "CR" : "LF";
  return document_->mixed_line_endings ? "mixed:" + upper : upper;
}

std::string TextViewport::EncodingLabel() const {
  switch (document_->encoding) {
    case TextEncoding::ASCII:
    case TextEncoding::UTF8:
      return document_->utf8_bom ? "UTF-8 with BOM" : "UTF-8";
    case TextEncoding::Bytes:
    default:
      return "Bytes";
  }
}

void TextViewport::RefreshEncoding() {
  util::AddPerformanceCounter(util::PerfCounterId::EditorRefreshEncodingCalls);
  document_->encoding = DetectEncoding(document_->lines);
}

void TextViewport::UpgradeEncodingForInsertedLines(
    const std::vector<std::string>& inserted_lines) {
  util::AddPerformanceCounter(util::PerfCounterId::EditorRefreshEncodingCalls);
  if (document_->encoding == TextEncoding::Bytes) {
    return;
  }
  UpgradeEncodingFromDelta(DetectEncoding(LineSpan(inserted_lines)));
}

void TextViewport::UpgradeEncodingForInsertedLines(const LineBlob& inserted_lines) {
  util::AddPerformanceCounter(util::PerfCounterId::EditorRefreshEncodingCalls);
  if (document_->encoding == TextEncoding::Bytes) {
    return;
  }
  TextEncoding delta = TextEncoding::ASCII;
  for (const std::string_view line : inserted_lines) {
    const TextEncoding line_encoding = DetectEncoding(line);
    if (static_cast<int>(line_encoding) > static_cast<int>(delta)) {
      delta = line_encoding;
    }
    if (delta == TextEncoding::Bytes) {
      break;
    }
  }
  UpgradeEncodingFromDelta(delta);
}

void TextViewport::UpgradeEncodingFromDelta(TextEncoding delta) {
  if (static_cast<int>(delta) > static_cast<int>(document_->encoding)) {
    document_->encoding = delta;
  }
}

void TextViewport::UpgradeEncodingForInsertedText(std::string_view text) {
  util::AddPerformanceCounter(util::PerfCounterId::EditorRefreshEncodingCalls);
  if (text.empty() || document_->encoding == TextEncoding::Bytes) {
    return;
  }
  const TextEncoding delta = DetectEncoding(text);
  if (static_cast<int>(delta) > static_cast<int>(document_->encoding)) {
    document_->encoding = delta;
  }
}

TextViewport::TextEncoding TextViewport::DetectEncoding(std::string_view content) {
  const std::size_t interesting = util::FirstNonAsciiOrByte(content, '\0');
  if (interesting == content.size()) {
    return TextEncoding::ASCII;
  }
  if (content[interesting] == '\0') {
    return TextEncoding::Bytes;
  }
  if (content.find('\0', interesting) != std::string_view::npos) {
    return TextEncoding::Bytes;
  }
  return util::IsValidUtf8(content) ? TextEncoding::UTF8 : TextEncoding::Bytes;
}

TextViewport::TextEncoding TextViewport::DetectEncoding(LineSpan lines) {
  bool ascii_only = true;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view line = lines[i];
    if (line.find('\0') != std::string_view::npos) {
      return TextEncoding::Bytes;
    }

    for (char character : line) {
      if (static_cast<unsigned char>(character) >= 0x80) {
        ascii_only = false;
        break;
      }
    }

    if (!ascii_only && !util::IsValidUtf8(line)) {
      return TextEncoding::Bytes;
    }
  }

  return ascii_only ? TextEncoding::ASCII : TextEncoding::UTF8;
}

void TextViewport::TextSnapshot::CountSerialized(std::size_t bytes) {
  util::AddPerformanceCounterWithItsThread(util::PerfCounterId::EditorDocumentSerializedBytes, bytes);
}

std::string TextViewport::TextSnapshot::Serialize() const {
  std::string text;
  AppendTo(text);
  return text;
}

}

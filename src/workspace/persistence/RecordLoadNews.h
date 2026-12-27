#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace microide::workspace {

struct RecordLoadNews {
  enum class Kind { NotRead, SetAside, OlderEditsLeftOut };

  Kind kind = Kind::NotRead;
  std::string name;
  std::filesystem::path file;
  std::string reason;
  bool earlier_copy_used = false;
  bool keeps_unsaved_edits = false;
};

std::string DescribeRecordLoadNews(std::span<const RecordLoadNews> news);

}

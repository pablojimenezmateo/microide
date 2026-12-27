#include "workspace/persistence/RecordLoadNews.h"

#include <algorithm>
#include <vector>

namespace microide::workspace {
namespace {

std::string JoinNames(const std::vector<std::string>& names) {
  std::string joined;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i > 0) {
      joined += i + 1 == names.size() ? " and " : ", ";
    }
    joined += names[i];
  }
  return joined;
}

template <typename Matches>
std::string NamesOf(std::span<const RecordLoadNews> news, Matches matches) {
  std::vector<std::string> names;
  for (const RecordLoadNews& record : news) {
    if (matches(record) && std::find(names.begin(), names.end(), record.name) == names.end()) {
      names.push_back(record.name);
    }
  }
  return JoinNames(names);
}

void AppendSentence(std::string& text, const std::string& sentence) {
  if (!text.empty()) {
    text += ' ';
  }
  text += sentence;
}

}

std::string DescribeRecordLoadNews(std::span<const RecordLoadNews> news) {
  using Kind = RecordLoadNews::Kind;
  std::string text;
  if (const std::string names = NamesOf(news, [](const auto& record) { return record.kind == Kind::NotRead; });
      !names.empty()) {
    AppendSentence(text, "Could not read " + names + ". Nothing is saved over what is stored until it can be read.");
    if (std::any_of(news.begin(), news.end(), [](const auto& record) {
          return record.kind == Kind::NotRead && record.keeps_unsaved_edits;
        })) {
      AppendSentence(text, "Unsaved edits are not protected against a crash.");
    }
  }
  for (const bool earlier_copy : {true, false}) {
    const std::string names = NamesOf(news, [earlier_copy](const auto& record) {
      return record.kind == Kind::SetAside && record.earlier_copy_used == earlier_copy;
    });
    if (!names.empty()) {
      AppendSentence(text, "Found damage in " + names +
                               (earlier_copy ? "; the copy from the save before is used." : "; starting without what it held."));
    }
  }
  if (const std::string names = NamesOf(news, [](const auto& record) { return record.kind == Kind::OlderEditsLeftOut; });
      !names.empty()) {
    const bool one = std::count_if(news.begin(), news.end(), [&](const auto& record) {
                       return record.kind == Kind::OlderEditsLeftOut;
                     }) == 1;
    AppendSentence(text, "Unsaved edits to " + names + " in that copy are older than the " +
                             (one ? "file" : "files") + " and were left out.");
  }
  for (const RecordLoadNews& record : news) {
    if (record.kind == Kind::OlderEditsLeftOut) {
      continue;
    }
    AppendSentence(text, record.kind == Kind::SetAside ? "The damaged file is kept as " + record.file.string() + "."
                                                       : record.file.string() + ": " + record.reason + ".");
  }
  return text;
}

}

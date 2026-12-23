#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::editor {

struct AdapterAnswer {
  int session_id = 0;
  int id = 0;
  bool verified = false;
  std::string message;
};

class AdapterAnswers {
 public:
  void Put(AdapterAnswer answer) {
    const auto it = std::ranges::find(answers_, answer.session_id, &AdapterAnswer::session_id);
    if (it == answers_.end()) {
      answers_.push_back(std::move(answer));
    } else {
      *it = std::move(answer);
    }
  }

  bool Forget(int session_id) {
    return std::erase_if(answers_, [&](const AdapterAnswer& answer) { return answer.session_id == session_id; }) > 0;
  }

  [[nodiscard]] int IdFrom(int session_id) const {
    const auto it = std::ranges::find(answers_, session_id, &AdapterAnswer::session_id);
    return it == answers_.end() ? 0 : it->id;
  }

  [[nodiscard]] bool answered() const { return !answers_.empty(); }
  [[nodiscard]] bool verified() const { return answered() && Shown().verified; }
  [[nodiscard]] std::string_view message() const {
    return answered() ? std::string_view(Shown().message) : std::string_view();
  }

 private:
  [[nodiscard]] const AdapterAnswer& Shown() const {
    const auto placed = std::ranges::find(answers_, true, &AdapterAnswer::verified);
    if (placed != answers_.end()) {
      return *placed;
    }
    const auto explained =
        std::ranges::find_if(answers_, [](const AdapterAnswer& answer) { return !answer.message.empty(); });
    return explained != answers_.end() ? *explained : answers_.front();
  }

  std::vector<AdapterAnswer> answers_;
};

}

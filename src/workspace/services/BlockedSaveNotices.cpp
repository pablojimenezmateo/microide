#include "workspace/services/BlockedSaveNotices.h"

#include "util/InvokeIfSet.h"

namespace microide::workspace {

void BlockedSaveNotices::Publish(const Place& place,
                                 const std::vector<project::remote::MirrorSyncEngine::Blocked>& blocked,
                                 const Operations& operations) {
  const std::string summary_key = "remote.blocked." + place.root.string();
  const auto row_key = [&](const std::string& path) { return "remote.blocked-save." + (place.root / path).string(); };
  const bool own_row = blocked.size() == 1;
  for (const std::string& shown : shown_) {
    if (!own_row || shown != blocked.front().path) {
      util::InvokeIfSet(operations.dismiss, row_key(shown));
    }
  }
  shown_.clear();
  if (own_row) {
    const project::remote::MirrorSyncEngine::Blocked& save = blocked.front();
    shown_.push_back(save.path);
    const std::string absolute = (place.root / save.path).string();
    util::InvokeIfSet(operations.notify,
                      NotificationService::Request{
                          .tone = NotificationService::Tone::Error,
                          .key = row_key(save.path),
                          .message = "Cannot save " + save.path + " on " + place.host + ": " + save.reason +
                                     place.where,
                          .sticky = true,
                          .actions = {
                              NotificationAction{.label = "Retry", .id = ActionId::RemoteBlockedSave,
                                                 .args = {absolute, "retry"}},
                              NotificationAction{.label = "Replace on Host", .id = ActionId::RemoteBlockedSave,
                                                 .args = {absolute, "replace"}},
                          },
                      });
  }
  if (blocked.size() >= 2) {
    util::InvokeIfSet(operations.notify,
                      NotificationService::Request{
                          .tone = NotificationService::Tone::Error,
                          .key = summary_key,
                          .message = std::to_string(blocked.size()) + " saves refused by " + place.host + " (" +
                                     blocked.front().path + ": " + blocked.front().reason + ")" + place.where,
                          .sticky = true,
                          .actions = {
                              NotificationAction{.label = "Retry All", .id = ActionId::RemoteBlockedSave,
                                                 .args = {place.root.string(), "retry"}},
                              NotificationAction{.label = "Replace All on Host", .id = ActionId::RemoteBlockedSave,
                                                 .args = {place.root.string(), "replace"}},
                          },
                      });
  } else {
    util::InvokeIfSet(operations.dismiss, summary_key);
  }
}

std::string UnreadableOnHostSentence(std::size_t count, std::string_view host, std::string_view first,
                                     std::string_view missing_from) {
  return std::to_string(count) + (count == 1 ? " file" : " files") + " on " + std::string(host) +
         " could not be read and " + (count == 1 ? "is" : "are") + " not in " + std::string(missing_from) + " (" +
         std::string(first) + ")";
}

}

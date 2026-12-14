#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "project/remote/ServerStatusText.h"

namespace microide::workspace {

struct ServerEnds {
  std::size_t terminals = 0;
  std::size_t processes = 0;
  bool nothing() const { return terminals == 0 && processes == 0; }
};

struct ServerStopRequest {
  std::string host;
  bool restart = false;
  std::string waiting_release;
};

inline std::string ServerStopTitle(const ServerStopRequest& request) {
  if (!request.restart) {
    return "Stop the microide server on " + request.host + "?";
  }
  return "Restart the microide server on " + request.host +
         (request.waiting_release.empty() ? "?" : " to switch to " + request.waiting_release + "?");
}

inline std::string ServerStopBody(const ServerStopRequest& request, const std::optional<ServerEnds>& ends) {
  std::string body;
  if (!ends.has_value()) {
    body = "This ends every terminal and process running on " + request.host + ".";
  } else if (ends->nothing()) {
    body = "Nothing is running on " + request.host + ".";
  } else {
    body = "This ends its ";
    if (ends->terminals > 0) {
      body += project::remote::FormatCount(ends->terminals, "terminal", "terminals");
    }
    if (ends->terminals > 0 && ends->processes > 0) {
      body += " and ";
    }
    if (ends->processes > 0) {
      body += project::remote::FormatCount(ends->processes, "process", "processes");
    }
    body += ".";
  }
  if (request.restart) {
    body += " microide then reconnects and starts " +
            (request.waiting_release.empty() ? std::string("it again") : request.waiting_release) + ".";
  }
  return body;
}

inline std::string_view ServerStopActionLabel(bool restart) { return restart ? "Restart Server" : "Stop Server"; }

}

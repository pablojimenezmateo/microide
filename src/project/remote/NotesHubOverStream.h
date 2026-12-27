#pragma once

#include "project/remote/NotesHubConnection.h"
#include "project/remote/RemoteStreamLink.h"

namespace microide::project::remote {

[[nodiscard]] NotesHubConnector NotesHubOverStream(RemoteStreamLink::Config config);

}

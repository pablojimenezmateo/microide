#include "mobile/KeyCheck.h"

#include <memory>
#include <variant>

#include "project/remote/RemoteServerClient.h"

namespace microide::mobile {

namespace {

constexpr std::chrono::seconds kExitWait{10};

KeyCheckResult FromFailure(SshFailure failure) {
  KeyCheckResult result;
  result.message = std::move(failure.message);
  result.host_key = std::move(failure.host_key);
  switch (failure.stage) {
    case SshStage::Connect:
      result.outcome = KeyCheckOutcome::Unreachable;
      break;
    case SshStage::HostKey:
      result.outcome = KeyCheckOutcome::HostKeyRefused;
      break;
    case SshStage::Authenticate:
      result.outcome = KeyCheckOutcome::KeyRefused;
      break;
    case SshStage::Exec:
      result.outcome = KeyCheckOutcome::Failed;
      break;
  }
  return result;
}

KeyCheckOutcome FromAttach(project::remote::AttachOutcome outcome) {
  switch (outcome) {
    case project::remote::AttachOutcome::Ready:
      return KeyCheckOutcome::Ready;
    case project::remote::AttachOutcome::NoServer:
      return KeyCheckOutcome::NoServer;
    case project::remote::AttachOutcome::Incompatible:
      return KeyCheckOutcome::Incompatible;
    case project::remote::AttachOutcome::Failed:
      break;
  }
  return KeyCheckOutcome::Failed;
}

}
std::string_view KeyCheckOutcomeName(KeyCheckOutcome outcome) {
  switch (outcome) {
    case KeyCheckOutcome::Ready:
      return "ready";
    case KeyCheckOutcome::HostKeyRefused:
      return "host-key-refused";
    case KeyCheckOutcome::KeyRefused:
      return "key-refused";
    case KeyCheckOutcome::Unreachable:
      return "unreachable";
    case KeyCheckOutcome::NoServer:
      return "no-server";
    case KeyCheckOutcome::Incompatible:
      return "incompatible";
    case KeyCheckOutcome::Failed:
      return "failed";
  }
  return "failed";
}

KeyCheckResult CheckKey(const Host& host, const SecretBytes& private_key, std::string_view command,
                        std::string_view release) {
  auto opened =
      OpenExecStream(host, private_key, command, kOpenBudget, std::make_shared<project::remote::StreamCancel>());
  if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
    return FromFailure(std::move(*failure));
  }
  std::unique_ptr<SshStream> stream = std::move(std::get<std::unique_ptr<SshStream>>(opened));
  project::remote::StreamAttach attach = project::remote::AttachOverStream(
      *stream, project::remote::HelloRequest{.release = std::string(release), .root = {}, .settings = {}});
  KeyCheckResult result{.outcome = FromAttach(attach.outcome), .message = std::move(attach.message)};
  if (attach.client == nullptr) {
    result.exit = std::move(attach.exit);
    return result;
  }
  result.protocol = attach.client->hello().protocol;
  result.release = attach.client->hello().release;
  attach.client.reset();
  result.exit = stream->WaitForExit(kExitWait);
  return result;
}

}

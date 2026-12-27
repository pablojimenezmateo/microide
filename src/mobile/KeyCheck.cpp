#include "mobile/KeyCheck.h"

#include <algorithm>
#include <memory>
#include <variant>

#include "mobile/CancelSignal.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerCommand.h"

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

project::remote::LinkScope ScopeOf(const project::remote::HelloReply& hello) {
  return std::ranges::find(hello.capabilities, project::remote::kTerminalCapability) ==
                 hello.capabilities.end()
             ? project::remote::LinkScope::Background
             : project::remote::LinkScope::Full;
}

std::string_view WrongScopeMessage(project::remote::LinkScope expected) {
  return expected == project::remote::LinkScope::Background
             ? "The host does not limit the background key: it can open terminals. Replace its line in "
               "authorized_keys with the one shown here."
             : "The host limits the terminal key to notes. Replace its line in authorized_keys with the one shown "
               "here.";
}

KeyCheckResult Reached(const Host& host, const SecretBytes& private_key, project::remote::LinkScope expected,
                       std::string_view release, const std::shared_ptr<project::remote::StreamCancel>& cancel) {
  auto opened = OpenExecStream(host, private_key, project::remote::ServerChainCommand("attach"), kOpenBudget, cancel);
  if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
    return FromFailure(std::move(*failure));
  }
  std::unique_ptr<SshStream> stream = std::move(std::get<std::unique_ptr<SshStream>>(opened));
  project::remote::StreamAttach attach = project::remote::AttachOverStream(
      *stream, project::remote::MobileHello(std::string(release)));
  KeyCheckResult result{.outcome = FromAttach(attach.outcome), .message = std::move(attach.message)};
  if (attach.client == nullptr) {
    result.exit = std::move(attach.exit);
    return result;
  }
  result.protocol = attach.client->hello().protocol;
  result.release = attach.client->hello().release;
  if (ScopeOf(attach.client->hello()) != expected) {
    result.outcome = KeyCheckOutcome::WrongScope;
    result.message = WrongScopeMessage(expected);
  }
  attach.client.reset();
  result.exit = stream->WaitForExit(kExitWait);
  return result;
}

}

std::string_view KeyCheckOutcomeName(KeyCheckOutcome outcome) {
  switch (outcome) {
    case KeyCheckOutcome::Ready:
      return "ready";
    case KeyCheckOutcome::WrongScope:
      return "wrong-scope";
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

KeyCheckResult CheckKey(const Host& host, const SecretBytes& private_key, project::remote::LinkScope expected,
                        std::string_view release, const std::shared_ptr<project::remote::StreamCancel>& cancel) {
  KeyCheckResult result = Reached(host, private_key, expected, release, cancel);
  if (cancel->cancelled()) {
    return KeyCheckResult{.outcome = KeyCheckOutcome::Failed, .message = std::string(kCancelled)};
  }
  return result;
}

}

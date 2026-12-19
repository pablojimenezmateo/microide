#include "mobile/KeyCheck.h"

#include <chrono>
#include <memory>
#include <variant>

#include "project/remote/RemoteServerClient.h"

namespace microide::mobile {

namespace {

constexpr std::chrono::seconds kExitWait{10};
constexpr std::uint32_t kNoServerExitCode = 127;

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

std::string_view LastLine(std::string_view text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
    text.remove_suffix(1);
  }
  const std::size_t newline = text.find_last_of('\n');
  return newline == std::string_view::npos ? text : text.substr(newline + 1);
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
  auto opened = OpenExecStream(host, private_key, command);
  if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
    return FromFailure(std::move(*failure));
  }
  std::unique_ptr<SshStream> stream = std::move(std::get<std::unique_ptr<SshStream>>(opened));
  KeyCheckResult result;
  std::string error;
  {
    const auto client = project::remote::RemoteServerClient::Create();
    const int fd = stream->TakeFd();
    if (client->ConnectFds(fd, fd, project::remote::HelloRequest{.release = std::string(release), .root = {}, .settings = {}},
                           &error)) {
      result.outcome = KeyCheckOutcome::Ready;
      result.protocol = client->hello().protocol;
      result.release = client->hello().release;
    } else {
      result.outcome = client->incompatible() ? KeyCheckOutcome::Incompatible : KeyCheckOutcome::Failed;
      result.message = std::move(error);
    }
  }
  result.exit = stream->WaitForExit(kExitWait);
  if (result.outcome == KeyCheckOutcome::Failed && result.exit.code == kNoServerExitCode) {
    result.outcome = KeyCheckOutcome::NoServer;
    result.message = "The host has no microide server: open it once from microide on a PC";
  } else if (result.outcome == KeyCheckOutcome::Failed) {
    if (const std::string_view said = LastLine(result.exit.stderr_tail); !said.empty()) {
      result.message = std::string(said);
    }
  }
  return result;
}

}

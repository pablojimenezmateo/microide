#include "project/remote/RemoteWorkspace.h"

#include <algorithm>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "util/ByteCodec.h"
#include "util/ErrorOut.h"
#include "util/InvokeIfSet.h"
#include "util/PerformanceCounters.h"

namespace microide::project::remote {
namespace {

template <typename Result, typename Start>
std::vector<Result> AwaitAll(std::size_t count, Start&& start, const std::shared_ptr<RemoteServerClient>& asked,
                             std::chrono::milliseconds longest_silence, const Result& unanswered) {
  struct Wait {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::optional<Result>> results;
    std::size_t answered = 0;
  };
  auto wait = std::make_shared<Wait>();
  wait->results.resize(count);
  std::vector<std::uint64_t> ids;
  ids.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    ids.push_back(start(index, [wait, index](Result result) {
      std::lock_guard lock(wait->mutex);
      wait->results[index] = std::move(result);
      ++wait->answered;
      wait->cv.notify_all();
    }));
  }
  std::unique_lock lock(wait->mutex);
  for (std::size_t seen = wait->answered; seen < count; seen = wait->answered) {
    if (!wait->cv.wait_for(lock, longest_silence, [&] { return wait->answered != seen; })) {
      break;
    }
  }
  std::vector<Result> results;
  std::vector<std::uint64_t> late;
  results.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    if (wait->results[index].has_value()) {
      results.push_back(std::move(*wait->results[index]));
    } else {
      results.push_back(unanswered);
      late.push_back(ids[index]);
    }
  }
  lock.unlock();
  for (const std::uint64_t id : late) {
    if (asked != nullptr && id != 0) {
      asked->peer().Cancel(id);
    }
  }
  return results;
}

template <typename Result, typename Start>
Result Await(Start&& start, const std::shared_ptr<RemoteConnection>& connection,
             std::chrono::milliseconds timeout, Result on_timeout) {
  return std::move(AwaitAll<Result>(
                       1, [&](std::size_t, std::function<void(Result)> finish) { return start(std::move(finish)); },
                       connection->client(), timeout, on_timeout)
                       .front());
}

template <typename Start>
std::optional<std::vector<RemoteWorkspace::FetchedObject>> AwaitObjects(
    Start&& start, const std::shared_ptr<RemoteConnection>& connection, std::chrono::milliseconds timeout,
    std::string* error) {
  using Outcome = std::pair<std::optional<std::vector<RemoteWorkspace::FetchedObject>>, std::string>;
  Outcome outcome = Await<Outcome>(
      [&](std::function<void(Outcome)> finish) {
        return start([finish = std::move(finish)](std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                                                  std::string why) {
          finish(Outcome(std::move(objects), std::move(why)));
        });
      },
      connection, timeout, Outcome(std::nullopt, "the host did not send it in time"));
  util::SetError(error, std::move(outcome.second));
  return std::move(outcome.first);
}

RemoteWorkspace::WriteResult WriteResultFrom(std::optional<util::JsonValue> result,
                                             std::optional<RemotePeer::RpcError> error) {
  RemoteWorkspace::WriteResult out;
  if (error.has_value() || !result.has_value()) {
    out.error = error.has_value() ? error->message : "no answer";
    out.unreachable = !error.has_value() || error->code == kErrorCancelled;
    out.may_have_applied = out.unreachable;
    out.blocked = error.has_value() && error->code == kErrorPathRefused;
    return out;
  }
  const util::JsonValue& hash = (*result)["hash"];
  const util::JsonValue& current = (*result)["current"];
  const util::JsonValue& manifest = (*result)["manifest"];
  if (!manifest.IsInt() || manifest.AsInt(-1) < 0) {
    out.error = "the host's answer named no manifest";
    out.may_have_applied = true;
    return out;
  }
  out.manifest_id = static_cast<std::uint64_t>(manifest.AsInt(0));
  if ((*result)["conflict"].AsBool(false)) {
    out.status = RemoteWorkspace::WriteResult::Status::Conflict;
    if (current.IsString()) {
      out.hash = util::ContentHash::FromHex(current.AsString());
    }
    return out;
  }
  out.status = RemoteWorkspace::WriteResult::Status::Ok;
  if (hash.IsString()) {
    out.hash = util::ContentHash::FromHex(hash.AsString());
  }
  return out;
}

constexpr const char* kNotConnected = "not connected to the host";

}

bool RemoteWorkspace::connected() const {
  const std::shared_ptr<RemoteServerClient> client = Client();
  return client != nullptr && client->connected();
}

std::shared_ptr<RemoteServerClient> RemoteWorkspace::Client() const {
  return connection_ ? connection_->client() : nullptr;
}

std::uint64_t RemoteWorkspace::FetchManifest(ManifestDone done) {
  struct State {
    Manifest manifest;
    bool malformed = false;
  };
  auto state = std::make_shared<State>();
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    done(std::nullopt, kNotConnected);
    return 0;
  }
  RemoteServerClient* raw = client.get();
  const std::uint64_t id = client->RequestStream(
      method::kTreeManifest, util::JsonValue(util::JsonObject{}), Lane::Bulk,
      [state, raw](FrameType, std::string bytes) {
        if (state->malformed) {
          return;
        }
        bool outside_root = false;
        if (!DecodeManifestRows(bytes, state->manifest.rows, &outside_root) ||
            state->manifest.rows.size() > kMaxManifestRows) {
          state->malformed = true;
          raw->peer().Fail(outside_root ? kPathOutsideRootError : "the server sent malformed manifest rows");
        }
      },
      [state, done](std::optional<util::JsonValue> result,
                    std::optional<RemotePeer::RpcError> error) {
        if (error.has_value() || !result.has_value()) {
          done(std::nullopt, error.has_value() ? error->message : "no answer");
          return;
        }
        const std::int64_t rows = (*result)["rows"].AsInt(-1);
        const std::int64_t manifest_id = (*result)["manifest_id"].AsInt(0);
        if (state->malformed || manifest_id <= 0 ||
            rows != static_cast<std::int64_t>(state->manifest.rows.size())) {
          done(std::nullopt, "the server's manifest did not match its own row count");
          return;
        }
        const auto& decoded = state->manifest.rows;
        for (std::size_t i = 1; i < decoded.size(); ++i) {
          if (!(decoded[i - 1].path < decoded[i].path)) {
            done(std::nullopt, "the server's manifest is not sorted and unique");
            return;
          }
        }
        state->manifest.id = static_cast<std::uint64_t>(manifest_id);
        state->manifest.git = (*result)["git"].AsBool(false);
        done(std::move(state->manifest), {});
      });
  if (id == 0) {
    done(std::nullopt, "not connected");
  }
  return id;
}

std::optional<RemoteWorkspace::Manifest> RemoteWorkspace::FetchManifestSync(
    std::string* error, std::chrono::milliseconds timeout) {
  util::AddPerformanceCounter(util::PerfCounterId::RemoteManifestFetches);
  using Outcome = std::pair<std::optional<Manifest>, std::string>;
  Outcome outcome = Await<Outcome>(
      [&](std::function<void(Outcome)> finish) {
        return FetchManifest([finish](std::optional<Manifest> manifest, std::string why) {
          finish(Outcome(std::move(manifest), std::move(why)));
        });
      },
      connection_, timeout, Outcome(std::nullopt, "timed out waiting for the manifest"));
  util::SetError(error, std::move(outcome.second));
  return std::move(outcome.first);
}

bool RemoteWorkspace::SubscribeGitStatus(std::function<void()> changed, std::string* error) {
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    return util::Fail(error, kNotConnected);
  }
  return client->SubscribeGitStatus(
      [changed = std::move(changed)](const std::string&) {
        if (changed) {
          changed();
        }
      },
      error);
}

bool RemoteWorkspace::SubscribeWatch(std::function<void(WatchDelta delta)> on_delta, bool* native,
                                     std::string* error) {
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    return util::Fail(error, kNotConnected);
  }
  RemoteServerClient* raw = client.get();
  client->SetWatchMovedHandler([on_delta](std::uint64_t manifest_id) {
    on_delta(WatchDelta{.manifest_id = manifest_id, .repository_moved = true});
  });
  client->SetWatchHandler([raw, on_delta = std::move(on_delta)](std::uint64_t manifest_id,
                                                                std::string bytes) {
    WatchDelta delta;
    delta.manifest_id = manifest_id;
    bool outside_root = false;
    if (!DecodeWatchDelta(bytes, delta.deleted, &outside_root, delta.rows)) {
      raw->peer().Fail(outside_root ? kPathOutsideRootError : "the server sent a malformed watch delta");
      return;
    }
    on_delta(std::move(delta));
  });
  std::string why;
  const std::optional<util::JsonValue> result =
      client->Call(method::kWatchSubscribe, util::JsonValue(util::JsonObject{}), &why);
  if (!result.has_value()) {
    return util::Fail(error, why);
  }
  if (native != nullptr) {
    *native = (*result)["native"].AsBool(false);
  }
  return true;
}

std::uint64_t RemoteWorkspace::FetchObjects(std::vector<std::string> paths, Lane lane,
                                            FetchDone done, std::uint64_t max_bytes,
                                            std::vector<std::optional<util::ContentHash>> bases) {
  util::AddPerformanceCounter(util::PerfCounterId::RemoteFileReads, paths.size());
  util::JsonArray requested;
  for (std::size_t i = 0; i < paths.size(); ++i) {
    util::JsonObject object;
    object["path"] = util::JsonValue(paths[i]);
    if (i < bases.size() && bases[i].has_value()) {
      object["base"] = util::JsonValue(bases[i]->Hex());
    }
    requested.push_back(util::JsonValue(std::move(object)));
  }
  util::JsonObject params;
  params["objects"] = util::JsonValue(std::move(requested));
  params["bulk"] = util::JsonValue(lane == Lane::Bulk);
  if (max_bytes > 0) {
    params["max_bytes"] = util::JsonValue(static_cast<std::int64_t>(max_bytes));
  }
  return StreamObjects(method::kObjectFetch, util::JsonValue(std::move(params)), std::move(paths),
                       lane, std::move(done),
                       max_bytes > 0 ? std::min(max_bytes, kMaxStreamedObjectBytes) : kMaxBufferedObjectBytes,
                       std::move(bases));
}

std::uint64_t RemoteWorkspace::FetchObjectToFile(
    std::string path, std::filesystem::path staging, Lane lane,
    std::function<void(FetchedObject object, std::string error)> done) {
  util::AddPerformanceCounter(util::PerfCounterId::RemoteFileReads);
  struct State {
    std::filesystem::path staging;
    FetchedObject object;
    util::ContentHasher hasher;
    std::uint64_t streamed = 0;
    int fd = -1;
    bool failed = false;
    bool handed_over = false;
    std::string write_error;
    ~State() {
      if (fd < 0) {
        return;
      }
      ::close(fd);
      if (!handed_over) {
        std::error_code ignored;
        std::filesystem::remove(staging, ignored);
      }
    }
  };
  auto state = std::make_shared<State>();
  state->object.path = path;
  state->staging = staging;
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    done(std::move(state->object), kNotConnected);
    return 0;
  }
  state->fd = ::open(staging.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (state->fd < 0) {
    done(std::move(state->object), "cannot create " + staging.string());
    return 0;
  }
  util::JsonObject object;
  object["path"] = util::JsonValue(path);
  util::JsonArray requested;
  requested.push_back(util::JsonValue(std::move(object)));
  util::JsonObject params;
  params["objects"] = util::JsonValue(std::move(requested));
  params["bulk"] = util::JsonValue(lane == Lane::Bulk);
  params["max_bytes"] = util::JsonValue(static_cast<std::int64_t>(kMaxStreamedObjectBytes));
  RemoteServerClient* raw = client.get();
  const std::uint64_t id = client->RequestStream(
      method::kObjectFetch, util::JsonValue(std::move(params)), lane,
      [state, raw](FrameType, std::string bytes) {
        util::ByteReader in(bytes);
        const std::uint64_t index = in.Varint();
        if (in.failed() || index != 0) {
          if (!state->failed) {
            state->failed = true;
            raw->peer().Fail("the server sent object data for no object");
          }
          return;
        }
        const std::string_view chunk = std::string_view(bytes).substr(bytes.size() - in.remaining());
        state->streamed += chunk.size();
        if (state->streamed > kMaxStreamedObjectBytes) {
          if (!state->failed) {
            state->failed = true;
            raw->peer().Fail("the server sent more bytes for one object than the request allows");
          }
          return;
        }
        state->hasher.Update(chunk);
        for (std::size_t written = 0; written < chunk.size() && !state->failed;) {
          const ssize_t count = ::write(state->fd, chunk.data() + written, chunk.size() - written);
          if (count < 0 && errno == EINTR) {
            continue;
          }
          if (count <= 0) {
            state->failed = true;
            state->write_error = "cannot write the fetched copy: " + std::string(std::strerror(errno));
            break;
          }
          written += static_cast<std::size_t>(count);
        }
      },
      [state, done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        FetchedObject& object = state->object;
        if (error.has_value() || !result.has_value()) {
          done(std::move(object), error.has_value() ? error->message : "no answer");
          return;
        }
        const util::JsonValue& answers = (*result)["objects"];
        if (!answers.IsArray() || answers.AsArray().size() != 1) {
          done(std::move(object), "the server's object/fetch answer does not match the request");
          return;
        }
        const util::JsonValue& answer = answers.AsArray()[0];
        if (answer["missing"].AsBool(false)) {
          object.missing = true;
        } else if (!state->write_error.empty()) {
          object.error = state->write_error;
        } else if (answer["hash"].IsString()) {
          const auto claimed = util::ContentHash::FromHex(answer["hash"].AsString());
          if (claimed.has_value() && state->hasher.Finish() == *claimed &&
              ::fsync(state->fd) == 0) {
            object.hash = claimed;
            object.staged_file = state->staging;
            state->handed_over = true;
          } else {
            object.error = "the host's bytes for " + object.path + " do not match their hash";
          }
        } else {
          object.error = answer["error"].AsString();
        }
        done(std::move(object), {});
      });
  if (id == 0) {
    done(std::move(state->object), "not connected");
  }
  return id;
}

std::uint64_t RemoteWorkspace::StreamObjects(std::string_view stream_method, util::JsonValue params,
                                             std::vector<std::string> names, Lane lane,
                                             FetchDone done, std::uint64_t object_limit,
                                             std::vector<std::optional<util::ContentHash>> bases) {
  struct State {
    std::vector<FetchedObject> objects;
    bool malformed = false;
  };
  auto state = std::make_shared<State>();
  state->objects.resize(names.size());
  for (std::size_t i = 0; i < names.size(); ++i) {
    state->objects[i].path = std::move(names[i]);
  }
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    done(std::nullopt, kNotConnected);
    return 0;
  }
  RemoteServerClient* raw = client.get();
  const std::uint64_t id = client->RequestStream(
      stream_method, params, lane,
      [state, raw, object_limit](FrameType, std::string bytes) {
        util::ByteReader in(bytes);
        const std::uint64_t index = in.Varint();
        if (state->malformed || in.failed() || index >= state->objects.size()) {
          if (!state->malformed) {
            state->malformed = true;
            raw->peer().Fail("the server sent object data for no object");
          }
          return;
        }
        const std::string_view chunk = std::string_view(bytes).substr(bytes.size() - in.remaining());
        std::string& content = state->objects[static_cast<std::size_t>(index)].content;
        if (content.size() + chunk.size() > object_limit) {
          state->malformed = true;
          raw->peer().Fail("the server sent more bytes for one object than the request allows");
          return;
        }
        content.append(chunk);
      },
      [state, done, bases = std::move(bases)](std::optional<util::JsonValue> result,
                                              std::optional<RemotePeer::RpcError> error) {
        if (error.has_value() || !result.has_value()) {
          done(std::nullopt, error.has_value() ? error->message : "no answer");
          return;
        }
        const util::JsonValue& answers = (*result)["objects"];
        if (state->malformed || !answers.IsArray() ||
            answers.AsArray().size() != state->objects.size()) {
          done(std::nullopt, "the server's object/fetch answer does not match the request");
          return;
        }
        for (std::size_t i = 0; i < state->objects.size(); ++i) {
          FetchedObject& object = state->objects[i];
          const util::JsonValue& answer = answers.AsArray()[i];
          if (answer["missing"].AsBool(false)) {
            object.missing = true;
            object.content.clear();
            continue;
          }
          if (answer["delta"].AsBool(false)) {
            const auto claimed = util::ContentHash::FromHex(answer["hash"].AsString());
            if (claimed.has_value() && i < bases.size() && bases[i].has_value()) {
              object.hash = claimed;
              object.delta_base = bases[i];
              continue;
            }
            object.error = "the host sent a delta for " + object.path + " against nothing asked for";
          } else if (answer["hash"].IsString()) {
            const auto claimed = util::ContentHash::FromHex(answer["hash"].AsString());
            if (claimed.has_value() && util::HashContent(object.content) == *claimed) {
              object.hash = claimed;
              continue;
            }
            object.error = "the host's bytes for " + object.path + " do not match their hash";
          } else {
            object.error = answer["error"].AsString();
          }
          object.content.clear();
        }
        done(std::move(state->objects), {});
      });
  if (id == 0) {
    done(std::nullopt, "not connected");
  }
  return id;
}

std::optional<std::vector<RemoteWorkspace::FetchedObject>> RemoteWorkspace::FetchObjectsSync(
    std::vector<std::string> paths, Lane lane, std::string* error,
    std::chrono::milliseconds timeout) {
  return AwaitObjects(
      [&](FetchDone done) { return FetchObjects(std::move(paths), lane, std::move(done)); }, connection_, timeout,
      error);
}

std::optional<std::set<std::string>> RemoteWorkspace::HeldByHostSync(const std::vector<std::string>& paths,
                                                                     std::string* error,
                                                                     std::chrono::milliseconds timeout) {
  constexpr std::uint64_t kOnlyWhetherItIsThere = 1;
  std::set<std::string> held;
  for (std::size_t from = 0; from < paths.size(); from += kMaxObjectsPerFetch) {
    const std::size_t to = std::min(paths.size(), from + kMaxObjectsPerFetch);
    std::vector<std::string> asked(paths.begin() + static_cast<std::ptrdiff_t>(from),
                                   paths.begin() + static_cast<std::ptrdiff_t>(to));
    std::optional<std::vector<FetchedObject>> objects = AwaitObjects(
        [&](FetchDone done) {
          return FetchObjects(std::move(asked), Lane::Interactive, std::move(done), kOnlyWhetherItIsThere);
        },
        connection_, timeout, error);
    if (!objects.has_value()) {
      return std::nullopt;
    }
    for (FetchedObject& object : *objects) {
      if (!object.missing) {
        held.insert(std::move(object.path));
      }
    }
  }
  return held;
}

std::optional<std::vector<RemoteWorkspace::FetchedObject>> RemoteWorkspace::ReadHostFileSync(
    std::string host_path, std::string* error, std::chrono::milliseconds timeout) {
  return AwaitObjects(
      [&](FetchDone done) {
        util::JsonObject params;
        params["path"] = util::JsonValue(host_path);
        return StreamObjects(method::kFileRead, util::JsonValue(std::move(params)), {std::move(host_path)},
                             Lane::Interactive, std::move(done), kMaxBufferedObjectBytes);
      },
      connection_, timeout, error);
}

namespace {

std::uint64_t SendWrite(RemoteServerClient& client, const RemoteWorkspace::FileWrite& write, Lane lane,
                        RemoteWorkspace::WriteDone done) {
  util::JsonObject params;
  params["path"] = util::JsonValue(write.path);
  params["expect"] = ToJson(write.expect);
  if (write.mode.has_value()) {
    params["mode"] = util::JsonValue(static_cast<std::int64_t>(*write.mode));
  }
  RemotePeer& peer = client.peer();
  const std::uint64_t id = peer.Request(
      method::kFileWrite, util::JsonValue(std::move(params)), lane,
      [done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        done(WriteResultFrom(std::move(result), std::move(error)));
      },
      [&](std::uint64_t allocated) {
        constexpr std::size_t kChunk = RemoteFrameTransport::kMaxBulkChunkBytes;
        for (std::size_t offset = 0; offset < write.content.size(); offset += kChunk) {
          peer.SendContent(FrameType::WriteData, allocated, write.content.substr(offset, kChunk), lane);
        }
      });
  if (id == 0) {
    done(RemoteWorkspace::WriteResult{.error = "not connected", .unreachable = true});
  }
  return id;
}

}

void RemoteWorkspace::UploadFile(std::string name, std::string_view content, UploadDone done) {
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    done(std::nullopt, kNotConnected);
    return;
  }
  const std::vector<std::string>& capabilities = client->hello().capabilities;
  if (std::find(capabilities.begin(), capabilities.end(), method::kUploadCapability) == capabilities.end()) {
    done(std::nullopt, "the host's server is too old to take a file; update it (Remote: Stop Host Server)");
    return;
  }
  util::JsonObject params;
  params["name"] = util::JsonValue(std::move(name));
  RemotePeer& peer = client->peer();
  const std::uint64_t id = peer.Request(
      method::kFileUpload, util::JsonValue(std::move(params)), Lane::Bulk,
      [done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        if (!result.has_value() || !(*result)["path"].IsString()) {
          done(std::nullopt, error.has_value() ? error->message : "the host did not say where it put the file");
          return;
        }
        done((*result)["path"].AsString(), {});
      },
      [&](std::uint64_t allocated) {
        constexpr std::size_t kChunk = RemoteFrameTransport::kMaxBulkChunkBytes;
        for (std::size_t offset = 0; offset < content.size(); offset += kChunk) {
          peer.SendContent(FrameType::WriteData, allocated, content.substr(offset, kChunk), Lane::Bulk);
        }
      });
  if (id == 0) {
    done(std::nullopt, "not connected");
  }
}

namespace {

std::shared_ptr<RemoteServerClient> StateClient(std::shared_ptr<RemoteServerClient> client, std::string* why) {
  if (!client) {
    *why = "not connected";
    return nullptr;
  }
  const std::vector<std::string>& capabilities = client->hello().capabilities;
  if (std::find(capabilities.begin(), capabilities.end(), method::kStateCapability) == capabilities.end()) {
    *why = "the host's server is too old to keep it";
    return nullptr;
  }
  return client;
}

}

void RemoteWorkspace::PutState(std::string key, std::string text, StatePutDone done) {
  std::string why;
  const std::shared_ptr<RemoteServerClient> client = StateClient(Client(), &why);
  if (!client) {
    done(std::move(why));
    return;
  }
  util::JsonObject params;
  params["key"] = util::JsonValue(std::move(key));
  params["text"] = util::JsonValue(std::move(text));
  const std::uint64_t id = client->peer().Request(
      method::kStatePut, util::JsonValue(std::move(params)), Lane::Bulk,
      [done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        done(result.has_value() ? std::string() : (error.has_value() ? error->message : "the host did not answer"));
      });
  if (id == 0) {
    done("not connected");
  }
}

void RemoteWorkspace::FinishTerminalEdit(std::string_view epoch, std::uint64_t token,
                                         std::optional<std::string> text, EditDone done) {
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    done(std::nullopt);
    return;
  }
  if (client->hello().daemon_epoch != epoch) {
    done(false);
    return;
  }
  util::JsonObject params;
  params["token"] = util::JsonValue(static_cast<std::int64_t>(token));
  if (text.has_value()) {
    params["text"] = util::JsonValue(std::move(*text));
  }
  const std::uint64_t id = client->peer().Request(
      method::kTermEditDone, util::JsonValue(std::move(params)), Lane::Interactive,
      [done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        if (result.has_value()) {
          done((*result)["delivered"].AsBool());
        } else {
          done(error.has_value() && error->code != kErrorCancelled ? std::optional<bool>(false) : std::nullopt);
        }
      });
  if (id == 0) {
    done(std::nullopt);
  }
}

void RemoteWorkspace::GetState(std::string key, StateGetDone done) {
  std::string why;
  const std::shared_ptr<RemoteServerClient> client = StateClient(Client(), &why);
  if (!client) {
    done(std::nullopt, std::move(why));
    return;
  }
  util::JsonObject params;
  params["key"] = util::JsonValue(std::move(key));
  const std::uint64_t id = client->peer().Request(
      method::kStateGet, util::JsonValue(std::move(params)), Lane::Bulk,
      [done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        if (!result.has_value()) {
          done(std::nullopt, error.has_value() ? error->message : "the host did not answer");
          return;
        }
        const util::JsonValue& text = (*result)["text"];
        if (!text.IsString() || text.AsString().size() > method::kMaxWorkspaceStateBytes) {
          done(std::nullopt, {});
          return;
        }
        done(text.AsString(), {});
      });
  if (id == 0) {
    done(std::nullopt, "not connected");
  }
}

std::vector<RemoteWorkspace::WriteResult> RemoteWorkspace::WriteFilesSync(const std::vector<FileWrite>& writes,
                                                                          const std::function<void()>& before_sending,
                                                                          std::chrono::milliseconds longest_silence) {
  util::AddPerformanceCounter(util::PerfCounterId::RemoteFileWrites, writes.size());
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (client == nullptr || !client->connected()) {
    return std::vector<WriteResult>(writes.size(), WriteResult{.error = kNotConnected, .unreachable = true});
  }
  util::InvokeIfSet(before_sending);
  const Lane lane = writes.size() > 1 ? Lane::Bulk : Lane::Interactive;
  return AwaitAll<WriteResult>(
      writes.size(),
      [&](std::size_t index, WriteDone finish) { return SendWrite(*client, writes[index], lane, std::move(finish)); },
      client, longest_silence,
      WriteResult{.error = "timed out waiting for file/write", .unreachable = true, .may_have_applied = true});
}

RemoteWorkspace::WriteResult RemoteWorkspace::WriteFileSync(std::string path, std::string_view content,
                                                            const Precondition& expect,
                                                            std::optional<std::uint32_t> mode,
                                                            std::chrono::milliseconds timeout) {
  return std::move(
      WriteFilesSync({FileWrite{.path = std::move(path), .content = content, .expect = expect, .mode = mode}}, {}, timeout)
          .front());
}

std::uint64_t RemoteWorkspace::ApplyTreeOp(TreeOp op, std::string path, std::string to,
                                           const Precondition& expect, WriteDone done) {
  util::JsonObject params;
  params["op"] = util::JsonValue(std::string(op == TreeOp::MakeDirectory ? "mkdir"
                                             : op == TreeOp::Rename      ? "rename"
                                                                         : "delete"));
  params["path"] = util::JsonValue(std::move(path));
  if (op == TreeOp::Rename) {
    params["to"] = util::JsonValue(std::move(to));
  }
  params["expect"] = ToJson(expect);
  const std::shared_ptr<RemoteServerClient> client = Client();
  if (!client) {
    done(WriteResult{.error = kNotConnected, .unreachable = true});
    return 0;
  }
  const std::uint64_t id = client->peer().Request(
      method::kFsOp, util::JsonValue(std::move(params)), Lane::Interactive,
      [done](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> error) {
        done(WriteResultFrom(std::move(result), std::move(error)));
      });
  if (id == 0) {
    done(WriteResult{.error = "not connected", .unreachable = true});
  }
  return id;
}

RemoteWorkspace::WriteResult RemoteWorkspace::ApplyTreeOpSync(TreeOp op, std::string path,
                                                              std::string to,
                                                              const Precondition& expect,
                                                              std::chrono::milliseconds timeout) {
  return Await<WriteResult>(
      [&](WriteDone finish) {
        return ApplyTreeOp(op, std::move(path), std::move(to), expect, std::move(finish));
      },
      connection_, timeout,
      WriteResult{.error = "timed out waiting for fs/op", .unreachable = true, .may_have_applied = true});
}

std::optional<std::vector<RemoteWorkspace::FetchedObject>> RemoteWorkspace::SingleFetchedBatch(
    FetchedObject object, const std::string& error) {
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects;
  if (error.empty()) {
    objects.emplace().push_back(std::move(object));
  } else if (!object.staged_file.empty()) {
    std::error_code ignored_error;
    std::filesystem::remove(object.staged_file, ignored_error);
  }
  return objects;
}

}

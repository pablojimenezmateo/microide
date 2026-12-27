#include "plugin/PluginWorkspaceInterop.h"

#include "project/FileWriteGate.h"

#if MICROIDE_HAS_LUA_PLUGINS

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

#include "plugin/PluginPathInterop.h"
#include "util/TextFileIO.h"

namespace microide::plugin::workspace_interop {
namespace {

using path_interop::ContainPath;
using path_interop::ResolveRuntimePath;

std::array<std::filesystem::path, 2> AllowedRoots(const PluginFsContext& fs, FsAccess level) {
  std::array<std::filesystem::path, 2> roots;
  roots[0] = fs.project_root;
  if (level == FsAccess::kProjectAndData) {
    roots[1] = fs.data_dir;
  }
  return roots;
}

std::optional<std::filesystem::path> ResolveContained(const PluginFsContext& fs,
                                                      FsAccess level,
                                                      const char* raw_path,
                                                      bool* denied) {
  if (level == FsAccess::kNone) {
    if (denied != nullptr) {
      *denied = true;
    }
    return std::nullopt;
  }
  const std::filesystem::path resolved =
      ResolveRuntimePath(fs.project_root, std::filesystem::path(raw_path));
  const std::array<std::filesystem::path, 2> roots = AllowedRoots(fs, level);
  std::optional<std::filesystem::path> contained = ContainPath(std::span(roots), resolved);
  if (!contained.has_value() && denied != nullptr) {
    *denied = true;
  }
  return contained;
}

void PushBufferTable(lua_State* state,
                     const std::filesystem::path& current_project_root,
                     const std::filesystem::path& path) {
  lua_createtable(state, 0, 3);
  const std::filesystem::path normalized_path = path.lexically_normal();
  lua_pushstring(state, normalized_path.generic_string().c_str());
  lua_setfield(state, -2, "path");
  lua_pushstring(state, normalized_path.filename().string().c_str());
  lua_setfield(state, -2, "name");

  if (!current_project_root.empty()) {
    const std::filesystem::path relative =
        normalized_path.lexically_relative(current_project_root.lexically_normal());
    const bool starts_with_parent =
        relative.begin() != relative.end() &&
        *relative.begin() == std::filesystem::path("..");
    if (!relative.empty() && !starts_with_parent) {
      lua_pushstring(state, relative.generic_string().c_str());
      lua_setfield(state, -2, "relative_path");
    }
  }
}

}

int LuaWorkspaceProjectRoot(lua_State* state, const std::filesystem::path& current_project_root) {
  if (current_project_root.empty()) {
    lua_pushnil(state);
    return 1;
  }
  lua_pushstring(state, current_project_root.generic_string().c_str());
  return 1;
}

int LuaWorkspaceOpenFile(lua_State* state,
                         const std::filesystem::path& current_project_root,
                         const PluginHost::Callbacks& callbacks) {
  const char* raw_path = luaL_checkstring(state, 1);
  const lua_Integer line = luaL_optinteger(state, 2, 0);
  const lua_Integer column = luaL_optinteger(state, 3, 0);
  if (!callbacks.open_file) {
    lua_pushboolean(state, 0);
    return 1;
  }
  const bool virtual_document =
      std::string_view(raw_path).starts_with(path_interop::kVirtualDocumentScheme);
  const std::filesystem::path path =
      virtual_document ? std::filesystem::path(raw_path)
                       : ResolveRuntimePath(current_project_root, std::filesystem::path(raw_path));
  if (path.empty()) {
    lua_pushboolean(state, 0);
    return 1;
  }
  lua_pushboolean(state, callbacks.open_file(PluginHost::OpenFileRequest{
                              .path = path,
                              .virtual_document = virtual_document,
                              .line = line > 0 ? static_cast<std::size_t>(line) : 0,
                              .column = column > 0 ? static_cast<std::size_t>(column) : 0,
                          })
                              ? 1
                              : 0);
  return 1;
}

int LuaWorkspaceActiveBuffer(lua_State* state,
                             const std::filesystem::path& current_project_root,
                             const PluginHost::Callbacks& callbacks) {
  if (!callbacks.active_buffer) {
    lua_pushnil(state);
    return 1;
  }
  const std::optional<PluginHost::ActiveBuffer> active_buffer = callbacks.active_buffer();
  if (!active_buffer.has_value() || active_buffer->path.empty()) {
    lua_pushnil(state);
    return 1;
  }
  PushBufferTable(state, current_project_root, active_buffer->path);
  lua_pushinteger(state, static_cast<lua_Integer>(active_buffer->line));
  lua_setfield(state, -2, "line");
  lua_pushinteger(state, static_cast<lua_Integer>(active_buffer->column));
  lua_setfield(state, -2, "column");
  return 1;
}

constexpr std::uintmax_t kMaxPluginFileReadBytes = 16ull * 1024 * 1024;
constexpr std::size_t kMaxPluginFileWriteBytes = 16ull * 1024 * 1024;

int LuaFilesReadText(lua_State* state, const PluginFsContext& fs, bool* denied) {
  const char* raw_path = luaL_checkstring(state, 1);
  const std::optional<std::filesystem::path> path =
      ResolveContained(fs, fs.caps.fs_read, raw_path, denied);
  if (!path.has_value()) {
    lua_pushnil(state);
    return 1;
  }
  std::error_code size_ec;
  const std::uintmax_t file_size = std::filesystem::file_size(*path, size_ec);
  if (!size_ec && file_size > kMaxPluginFileReadBytes) {
    lua_pushnil(state);
    return 1;
  }
  const std::optional<std::string> text = util::ReadTextFile(*path);
  if (!text.has_value()) {
    lua_pushnil(state);
    return 1;
  }
  lua_pushlstring(state, text->c_str(), text->size());
  return 1;
}

int LuaFilesWriteText(lua_State* state, const PluginFsContext& fs, bool* denied) {
  const char* raw_path = luaL_checkstring(state, 1);
  size_t text_length = 0;
  const char* text = luaL_checklstring(state, 2, &text_length);
  if (text_length > kMaxPluginFileWriteBytes) {
    lua_pushboolean(state, 0);
    return 1;
  }
  const std::optional<std::filesystem::path> path =
      ResolveContained(fs, fs.caps.fs_write, raw_path, denied);
  if (!path.has_value()) {
    lua_pushboolean(state, 0);
    return 1;
  }
  lua_pushboolean(
      state,
      fs.WriteGateFor(*path)
              .WriteText(*path, std::string_view(text, text_length), project::WriteExpectation::Anything())
              .ok
          ? 1
          : 0);
  return 1;
}

int LuaFilesExists(lua_State* state, const PluginFsContext& fs, bool* denied) {
  const char* raw_path = luaL_checkstring(state, 1);
  const std::optional<std::filesystem::path> path =
      ResolveContained(fs, fs.caps.fs_read, raw_path, denied);
  if (!path.has_value()) {
    lua_pushboolean(state, 0);
    return 1;
  }
  std::error_code error;
  lua_pushboolean(state, std::filesystem::exists(*path, error) && !error ? 1 : 0);
  return 1;
}

}

#endif

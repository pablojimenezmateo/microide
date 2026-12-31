cmake_minimum_required(VERSION 3.28)

project(microide VERSION 3.1.0 LANGUAGES C CXX)

# Linux is the only supported host: the platform layer (inotify, pidfd, /proc,
# pipe2, PTYs, Landlock/seccomp) is written against it alone. Android builds the
# kernel and the phone app's bridge, nothing else (openspec/changes/android-client).
if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Android)$")
  message(FATAL_ERROR "microide builds on Linux only (CMAKE_SYSTEM_NAME is ${CMAKE_SYSTEM_NAME})")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
# clangd and tools/compiler-check.py read how each source is compiled from here.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)

enable_testing()

option(MICROIDE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(MICROIDE_ENABLE_SDL3_TTF "Enable SDL3_ttf text backend when available" ON)
option(MICROIDE_ENABLE_LUA_PLUGINS "Enable Lua-based manual plugins" ON)
option(MICROIDE_PERF_HARNESS_BUILD "Enable perf harness instrumentation and targets" OFF)
# Build the perf binary with GCC's identical-code folding OFF, so a symbol name in
# an allocation trace is the function that actually allocated. At -O2 (and, with
# LTO, whole-program) -fipa-icf folds functionally identical bodies and keeps ONE
# of their symbols, so addr2line resolves every folded body to whichever name
# survived — which is how a cross-phase report came to rank a function that none
# of the phases call (TD-2026-08-13-197). Deliberately NOT the perf lane default:
# ICF is real codegen, and the timing baselines were recorded under it.
option(MICROIDE_PERF_TRACE_SYMBOLS "Disable identical-code folding so allocation-trace symbols are trustworthy" OFF)
option(MICROIDE_FUZZ "Enable libFuzzer targets" OFF)
# A build of microide-server and nothing else (tools/build-server.sh): no SDL,
# fonts or Lua are looked for, and configuring stops once the server target is
# defined, so a cross toolchain with no GUI libraries can build it.
option(MICROIDE_SERVER_ONLY "Configure only microide-server (packaging, cross builds)" OFF)
# Link microide-server statically (libc, libstdc++ and a PCRE2 built from a pinned
# release), so one binary runs on any Linux of its architecture. The server never
# resolves a user or a host name through NSS (it reads $HOME and getuid), which is
# what makes a static glibc binary portable.
option(MICROIDE_SERVER_STATIC "Link microide-server statically" OFF)
# The phone app's native library, libmicroide_mobile (src/mobile), with the ssh
# client it embeds: libssh and OpenSSL from pinned, hash-checked releases
# (cmake/MobileBridge.cmake). On the desktop it also builds microide_mobile_tests,
# what the android-build lane runs; off by default, so a desktop configure fetches
# and builds none of it. An Android build is always this and the kernel, nothing
# else: no SDL, fonts, Lua or server.
option(MICROIDE_MOBILE_BRIDGE "Build libmicroide_mobile with its pinned libssh and OpenSSL, and microide_mobile_tests" OFF)
set(MICROIDE_KERNEL_ONLY ${MICROIDE_SERVER_ONLY})
if(ANDROID)
  set(MICROIDE_MOBILE_BRIDGE ON)
  set(MICROIDE_KERNEL_ONLY ON)
endif()

# When CMAKE_INTERPROCEDURAL_OPTIMIZATION is requested (e.g. via the
# microide-perf preset or a release build), verify the toolchain actually
# supports it. Without LTO, cross-translation-unit calls in hot paths
# (notably TextViewport ↔ EditorViewRenderer ↔ ViewState/HighlightCache)
# cannot be inlined and per-frame regressions show up on render-heavy
# scenarios like editor_sticky_scroll_scroll.
if(MICROIDE_SERVER_STATIC)
  # The server is copied to every host over ssh on install, so it is built small:
  # per-function sections collected at link and whole-program LTO took the
  # stripped x86_64 binary from 7.7 MB to 4.0 MB (TD-2026-10-14-339).
  add_compile_options(-ffunction-sections -fdata-sections)
  add_link_options(-Wl,--gc-sections)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()

if(CMAKE_INTERPROCEDURAL_OPTIMIZATION)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _microide_ipo_supported OUTPUT _microide_ipo_output)
  if(NOT _microide_ipo_supported)
    message(WARNING
      "CMAKE_INTERPROCEDURAL_OPTIMIZATION was requested but is not supported "
      "by this toolchain; disabling. Diagnostic:\n${_microide_ipo_output}")
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
  else()
    message(STATUS "Interprocedural optimization (LTO) enabled.")
    # An LTO link writes hundreds of MB of temporaries to $TMPDIR. On the dev
    # machine that is a tmpfs under a per-user quota shared with every other
    # tool, and a link that hits it dies with "lto-wrapper: write: Disk quota
    # exceeded" while `df` still reports free space (seen 2026-11-11 building
    # microide_perf). Link rules take their temporaries from the build tree
    # instead; compiles and test runs keep $TMPDIR (tmpfs measured faster for
    # the suites, see run-checks.sh check_temp_space).
    set(MICROIDE_LINK_TMPDIR "${CMAKE_BINARY_DIR}/link-tmp")
    file(MAKE_DIRECTORY "${MICROIDE_LINK_TMPDIR}")
    set_property(GLOBAL PROPERTY RULE_LAUNCH_LINK
                 "${CMAKE_COMMAND} -E env TMPDIR=${MICROIDE_LINK_TMPDIR}")
  endif()
endif()

# --- Build-iteration acceleration -------------------------------------------
# These speed up the inner edit/build/test loop and are all no-ops when the
# underlying tool is absent, so a stock toolchain still configures cleanly.

# Compiler cache: one compile per distinct input, whichever checkout asks for it.
# Every worktree, lane tree and the soak build the same sources, so what a compile
# reads must not say WHERE it ran, or each of them compiles everything again
# (measured 2026-12-22: 7.5% hits over 571,000 compiles). Three things keep it so:
#
#   * CCACHE_BASEDIR makes the paths under this checkout relative, and
#     CCACHE_NOHASHDIR leaves the working directory out of the key;
#   * the debug info names the build tree "." (below), so an object compiled in one
#     checkout sends a debugger to the sources of the checkout it is linked in;
#   * no precompiled header: gcc's is a memory image with no two alike, so a source
#     compiled through one never matched another tree's. It saved 7% of a compile.
#
# A definition that carries an absolute path goes on the one source that reads it
# (tests/support/TestPaths.cpp), not on a target. Disable with -DMICROIDE_USE_CCACHE=OFF.
option(MICROIDE_USE_CCACHE "Use ccache as the compiler launcher when available" ON)
if(MICROIDE_USE_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  find_program(MICROIDE_CCACHE ccache)
  if(MICROIDE_CCACHE)
    set(_microide_ccache_launcher
        "${CMAKE_COMMAND}" -E env "CCACHE_BASEDIR=${CMAKE_SOURCE_DIR}" "CCACHE_NOHASHDIR=1"
        "${MICROIDE_CCACHE}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${_microide_ccache_launcher}")
    set(CMAKE_C_COMPILER_LAUNCHER "${_microide_ccache_launcher}")
    message(STATUS "ccache enabled: ${MICROIDE_CCACHE} (shared between checkouts)")
  endif()
endif()

# Faster linker for the inner loop: the test binary relinks on every edit. lld
# links the multi-hundred-MB binary several times faster than GNU ld. Skipped
# when LTO is on (gcc's LTO drives its own plugin/link path) so the perf preset
# keeps its default linker. Override with -DMICROIDE_USE_LLD=OFF.
option(MICROIDE_USE_LLD "Use ld.lld for faster links when available (non-LTO builds)" ON)
if(MICROIDE_USE_LLD AND NOT CMAKE_INTERPROCEDURAL_OPTIMIZATION
   AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  find_program(MICROIDE_LLD ld.lld)
  if(MICROIDE_LLD)
    add_link_options(-fuse-ld=lld)
    message(STATUS "Linker: ld.lld (${MICROIDE_LLD})")
  endif()
endif()

# Debug info stays in the objects (no split DWARF): a .dwo is found through the
# directory the debug info names, which is "." here, so a symbolizer run from
# anywhere but the build tree would lose every line number.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options("-fdebug-prefix-map=${CMAKE_BINARY_DIR}=.")
endif()

# The everyday build names no build type, so the app the QA flows drive and the code
# the tests run were compiled with no optimization at all. -O1 on the product's own
# sources costs 15% of their compile time (30 of them: 42 s of CPU, now 48) and
# makes their objects a seventh of the size. The tests' own sources stay at -O0:
# they run little and are the slowest to compile. A build type decides for itself.
if(NOT CMAKE_BUILD_TYPE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  file(GLOB_RECURSE _microide_product_sources CONFIGURE_DEPENDS
       "${CMAKE_SOURCE_DIR}/src/*.cpp" "${CMAKE_SOURCE_DIR}/src/*.c")
  set_property(SOURCE ${_microide_product_sources} APPEND PROPERTY COMPILE_OPTIONS -O1)
endif()
# ----------------------------------------------------------------------------

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/microide")

find_package(PkgConfig QUIET)
set(MICROIDE_SDL3_TARGET "")
set(MICROIDE_SDL3_TTF_TARGET "")
# SDL and SDL_ttf are built here from pinned, hash-checked upstream releases with
# microide's patches applied (cmake/patches), and linked statically: a system
# SDL cannot carry the patches, and a static SDL_ttf next to a shared one would
# load two SDLs into one process. SDL is a dependency, not code under test, so it
# is compiled the same way in every build: optimized, with line tables for
# backtraces, and without the build's sanitizer, coverage or LTO flags -- as the
# system library it replaces was. A sandboxed packager with no network (the Nix
# flake) passes -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS and supplies SDL with
# the same patches applied.
if(NOT MICROIDE_KERNEL_ONLY)
  set(FETCHCONTENT_TRY_FIND_PACKAGE_MODE NEVER CACHE STRING
      "ALWAYS takes SDL3 and SDL3_ttf from find_package instead of building them")
  include(FetchContent)
  function(microide_add_sdl)
    foreach(_language C CXX)
      set(CMAKE_${_language}_FLAGS "-O2 -g1")
      foreach(_config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        set(CMAKE_${_language}_FLAGS_${_config} "")
      endforeach()
    endforeach()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(BUILD_SHARED_LIBS OFF)
    set(SDL_SHARED OFF)
    set(SDL_STATIC ON)
    set(SDL_TEST_LIBRARY OFF)
    set(SDL_TESTS OFF)
    set(SDL_EXAMPLES OFF)
    set(SDL_INSTALL OFF)
    FetchContent_Declare(microide_sdl3
      URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.2/SDL3-3.4.2.tar.gz
      URL_HASH SHA256=ef39a2e3f9a8a78296c40da701967dd1b0d0d6e267e483863ce70f8a03b4050c
      PATCH_COMMAND ${CMAKE_COMMAND}
                    "-DPATCHES=${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/sdl3-vulkan-constant-buffer-overrun.patch|${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/sdl3-clip-edges-round-to-device-pixels.patch|${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/sdl3-software-fill-edges-round-to-device-pixels.patch"
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyPatches.cmake
      FIND_PACKAGE_ARGS NAMES SDL3 CONFIG)
    FetchContent_MakeAvailable(microide_sdl3)
    if(MICROIDE_ENABLE_SDL3_TTF)
      set(SDLTTF_VENDORED OFF)
      set(SDLTTF_HARFBUZZ ON)
      set(SDLTTF_PLUTOSVG OFF)
      set(SDLTTF_SAMPLES OFF)
      set(SDLTTF_INSTALL OFF)
      FetchContent_Declare(microide_sdl3_ttf
        URL https://github.com/libsdl-org/SDL_ttf/releases/download/release-3.2.2/SDL3_ttf-3.2.2.tar.gz
        URL_HASH SHA256=63547d58d0185c833213885b635a2c0548201cc8f301e6587c0be1a67e1e045d
        FIND_PACKAGE_ARGS NAMES SDL3_ttf CONFIG)
      FetchContent_MakeAvailable(microide_sdl3_ttf)
    endif()
  endfunction()
  microide_add_sdl()
  set(MICROIDE_SDL3_TARGET SDL3::SDL3)
  if(MICROIDE_ENABLE_SDL3_TTF)
    set(MICROIDE_SDL3_TTF_TARGET SDL3_ttf::SDL3_ttf)
  endif()
endif()

set(MICROIDE_PCRE2_TARGET "")
if(MICROIDE_SERVER_STATIC OR ANDROID)
  # A static PCRE2 for the target architecture, from a pinned, hash-checked
  # upstream release: distributions ship no cross-architecture libpcre2.
  include(FetchContent)
  set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_PCRE2_16 OFF CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_PCRE2_32 OFF CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(PCRE2_SUPPORT_JIT ON CACHE BOOL "" FORCE)
  set(PCRE2_STATIC_PIC ON CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
  FetchContent_Declare(microide_pcre2
    URL https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.44/pcre2-10.44.tar.bz2
    URL_HASH SHA256=d34f02e113cf7193a1ebf2770d3ac527088d485d4e047ed10e5d217c6ef5de96
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(microide_pcre2)
  add_library(microide_pcre2_static INTERFACE)
  target_link_libraries(microide_pcre2_static INTERFACE pcre2-8-static)
  target_compile_definitions(microide_pcre2_static INTERFACE PCRE2_STATIC)
  target_include_directories(microide_pcre2_static INTERFACE "${microide_pcre2_BINARY_DIR}")
  set(MICROIDE_PCRE2_TARGET microide_pcre2_static)
else()
find_package(PCRE2 QUIET COMPONENTS 8BIT)
if(TARGET PCRE2::8BIT)
  set(MICROIDE_PCRE2_TARGET PCRE2::8BIT)
elseif(PkgConfig_FOUND)
  pkg_check_modules(PCRE2 QUIET IMPORTED_TARGET libpcre2-8)
  if(TARGET PkgConfig::PCRE2)
    set(MICROIDE_PCRE2_TARGET PkgConfig::PCRE2)
  endif()
endif()

endif()  # MICROIDE_SERVER_STATIC

if(MICROIDE_PCRE2_TARGET STREQUAL "")
  message(FATAL_ERROR
    "PCRE2 was not found. Install PCRE2 development files and rerun CMake.")
endif()

# BLAKE3 (third_party/blake3, the official 1.5.4 C sources): the remote mirror's
# content hash (dev-docs/design/remote-projects.md § 6.2), reached only through
# util/ContentHash. Built from the portable C and the INTRINSICS backends with
# runtime dispatch, never from the per-target assembly, so a static server build
# needs no assembler per architecture.
add_library(microide_blake3 STATIC
  third_party/blake3/blake3.c
  third_party/blake3/blake3_dispatch.c
  third_party/blake3/blake3_portable.c
)
target_include_directories(microide_blake3 SYSTEM PUBLIC third_party/blake3)
set_target_properties(microide_blake3 PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  # Optimized in every build type: an unoptimized intrinsics build hashes at a
  # fifth of the speed, and the dev and test builds hash whole trees too.
  target_compile_options(microide_blake3 PRIVATE -O3)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  target_sources(microide_blake3 PRIVATE
    third_party/blake3/blake3_sse2.c
    third_party/blake3/blake3_sse41.c
    third_party/blake3/blake3_avx2.c
    third_party/blake3/blake3_avx512.c)
  set_source_files_properties(third_party/blake3/blake3_sse2.c PROPERTIES COMPILE_OPTIONS "-msse2")
  set_source_files_properties(third_party/blake3/blake3_sse41.c PROPERTIES COMPILE_OPTIONS "-msse4.1")
  set_source_files_properties(third_party/blake3/blake3_avx2.c PROPERTIES COMPILE_OPTIONS "-mavx2")
  set_source_files_properties(third_party/blake3/blake3_avx512.c PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512vl")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  target_sources(microide_blake3 PRIVATE third_party/blake3/blake3_neon.c)
  target_compile_definitions(microide_blake3 PRIVATE BLAKE3_USE_NEON=1)
else()
  target_compile_definitions(microide_blake3 PRIVATE
    BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512 BLAKE3_USE_NEON=0)
endif()

# zstd (third_party/zstd, the official 1.5.7 library sources): the remote mirror's
# deltas against an object the other side already holds (remote-projects.md
# § 6.2), reached only through util/Zstd. Portable C only (ZSTD_DISABLE_ASM), no
# multithreading, for the same no-assembler static server build as blake3.
file(GLOB MICROIDE_ZSTD_SOURCES CONFIGURE_DEPENDS
  third_party/zstd/common/*.c third_party/zstd/compress/*.c third_party/zstd/decompress/*.c)
add_library(microide_zstd STATIC ${MICROIDE_ZSTD_SOURCES})
target_include_directories(microide_zstd SYSTEM PUBLIC third_party/zstd)
target_compile_definitions(microide_zstd PRIVATE ZSTD_DISABLE_ASM XXH_NAMESPACE=ZSTD_)
set_target_properties(microide_zstd PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  # Optimized in every build type, like blake3: deltas run over whole files.
  target_compile_options(microide_zstd PRIVATE -O3 -w)
endif()

# Every link unit that carries the kernel's objects links these.
set(MICROIDE_KERNEL_LIBS ${MICROIDE_PCRE2_TARGET} microide_blake3 microide_zstd)

# Optional: fontconfig gives correct family/style matching for the
# `editor.font_family` setting. When absent, the backend falls back to a scan of
# the standard font directories, so this is a soft dependency.
set(MICROIDE_FONTCONFIG_TARGET "")
if(PkgConfig_FOUND AND NOT MICROIDE_KERNEL_ONLY)
  pkg_check_modules(FONTCONFIG QUIET IMPORTED_TARGET fontconfig)
  if(TARGET PkgConfig::FONTCONFIG)
    set(MICROIDE_FONTCONFIG_TARGET PkgConfig::FONTCONFIG)
  endif()
endif()

set(MICROIDE_LUA_TARGET "")

if(MICROIDE_KERNEL_ONLY)
  set(MICROIDE_ENABLE_LUA_PLUGINS OFF)
endif()
if(MICROIDE_ENABLE_LUA_PLUGINS)
  if(PkgConfig_FOUND)
    pkg_check_modules(LUA54 QUIET IMPORTED_TARGET lua5.4)
    if(TARGET PkgConfig::LUA54)
      set(MICROIDE_LUA_TARGET PkgConfig::LUA54)
    else()
      pkg_check_modules(LUA_5_4 QUIET IMPORTED_TARGET lua-5.4)
      if(TARGET PkgConfig::LUA_5_4)
        set(MICROIDE_LUA_TARGET PkgConfig::LUA_5_4)
      endif()
    endif()
  endif()

  if(MICROIDE_LUA_TARGET STREQUAL "")
    find_path(MICROIDE_LUA_INCLUDE_DIR lua.hpp PATH_SUFFIXES lua5.4)
    find_library(MICROIDE_LUA_LIBRARY NAMES lua5.4)
    if(MICROIDE_LUA_INCLUDE_DIR AND MICROIDE_LUA_LIBRARY)
      add_library(microide_lua INTERFACE)
      target_include_directories(microide_lua INTERFACE ${MICROIDE_LUA_INCLUDE_DIR})
      target_link_libraries(microide_lua INTERFACE ${MICROIDE_LUA_LIBRARY})
      set(MICROIDE_LUA_TARGET microide_lua)
    else()
      message(WARNING "Lua 5.4 not found; disabling Lua plugin support.")
      set(MICROIDE_ENABLE_LUA_PLUGINS OFF)
    endif()
  endif()
endif()

set(MICROIDE_BUILTIN_THEME_IDS dark-soft dark light dark-contrast)
set(MICROIDE_BUILTIN_THEME_FILES "")
foreach(_theme_id IN LISTS MICROIDE_BUILTIN_THEME_IDS)
  list(APPEND MICROIDE_BUILTIN_THEME_FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/themes/${_theme_id}.theme")
endforeach()
set(MICROIDE_BUILTIN_THEMES_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/render/BuiltinThemes.cpp")
add_custom_command(
  OUTPUT "${MICROIDE_BUILTIN_THEMES_SOURCE}"
  COMMAND "${CMAKE_COMMAND}"
          "-DTHEME_IDS=${MICROIDE_BUILTIN_THEME_IDS}"
          "-DTHEME_DIR=${CMAKE_CURRENT_SOURCE_DIR}/assets/themes"
          "-DOUTPUT=${MICROIDE_BUILTIN_THEMES_SOURCE}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedThemes.cmake"
  DEPENDS ${MICROIDE_BUILTIN_THEME_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedThemes.cmake"
  VERBATIM)
add_library(microide_builtin_themes OBJECT "${MICROIDE_BUILTIN_THEMES_SOURCE}")
target_include_directories(microide_builtin_themes PRIVATE src)

add_library(microide_runtime_syntax_generated OBJECT
  src/editor/RuntimeSyntaxGenerated.cpp
)

target_include_directories(microide_runtime_syntax_generated PRIVATE src)

# The scope tracer and event counters. Every instrumented translation unit pulls
# these in, and the standalone bench/fuzz targets list their sources explicitly
# rather than linking microide_core -- so instrumenting one more file used to
# mean hunting down which of eight hand-written source lists now fails to link.
# Fuzz targets fail SILENTLY there: no default build flow compiles them.
# Append this variable to any such list instead.
set(MICROIDE_INSTRUMENTATION_SOURCES
  src/util/PerformanceCounters.cpp
  src/util/PerformanceTrace.cpp
  src/util/StringUtil.cpp
  src/util/TraceChannel.cpp
)

# The kernel: data, filesystem, process model and the terminal emulator, with NO
# windowing library. It is a source list rather than a set of directories because
# directory is not layer in this tree -- `editor/` includes upward into
# `workspace/`. Compiled as its own object library without SDL, so "the kernel does
# not need SDL" is a fact the build enforces rather than a claim a text lint makes. That is what lets these services
# run in a process that never opened a display.
set(MICROIDE_KERNEL_SOURCES
  # In editor/ but SDL-free and pulled in by project/FileFinder: the prompt's
  # single-line buffer is a text model, not a widget. Its presence here is why the
  # kernel link probe below links with nothing else.
  src/editor/SingleLineEditor.cpp
  src/editor/WordBoundary.cpp
  src/compare/BranchReviewStateService.cpp
  src/compare/BranchReviewStateTypes.cpp
  src/compare/CompareModel.cpp
  src/compare/DiffSyntax.cpp
  src/compare/HunkRefinement.cpp
  src/compare/StructuralDiff.cpp
  src/compare/StructuralSearch.cpp
  src/compare/StructuralSliders.cpp
  src/compare/CompareMoves.cpp
  src/compare/ComparePresentationModel.cpp
  src/compare/CompareReviewTypes.cpp
  src/compare/CompareSemanticMetadata.cpp
  src/compare/MergeConflictKind.cpp
  src/compare/MergeModel.cpp
  src/persistence/PersistedRecord.cpp
  src/persistence/PersistedRecordLog.cpp
  src/persistence/PersistedRecordReader.cpp
  src/persistence/SetFileAside.cpp
  src/persistence/PersistedRecordWriteQueue.cpp
  src/persistence/PersistedRecordWriter.cpp
  src/platform/AppDirectories.cpp
  src/platform/AsyncSubprocess.cpp
  src/platform/ControlSocketClient.cpp
  src/platform/ControlSocketServer.cpp
  src/platform/DescriptorRetire.cpp
  src/platform/FileIndexWatcher.cpp
  src/platform/OpenFileWatcher.cpp
  src/platform/FileWatcher.cpp
  src/platform/DirectoryWalk.cpp
  src/platform/Filesystem.cpp
  src/platform/FsOps.cpp
  src/platform/HostIntegration.cpp
  src/platform/HostPlatform.cpp
  src/platform/RuntimePaths.cpp
  src/platform/ShellProcess.cpp
  src/platform/Subprocess.cpp
  src/platform/TransientFileStore.cpp
  src/platform/SubprocessSandbox.cpp
  src/platform/TerminalBackend.cpp
  src/platform/Trash.cpp
  src/platform/UnixSocket.cpp
  src/platform/WallClockAlarm.cpp
  src/project/CommitWorkflowChecks.cpp
  src/project/CompileCommandsLocator.cpp
  src/project/DirectoryTree.cpp
  src/project/EditorConfig.cpp
  src/project/FileFinder.cpp
  src/project/FileIndex.cpp
  src/project/PendingPaths.cpp
  src/project/ProjectId.cpp
  src/project/LocalTreeOps.cpp
  src/project/NotesLibrary.cpp
  src/project/NoteHistory.cpp
  src/project/NoteChanges.cpp
  src/project/NoteHistoryGate.cpp
  src/project/NotesSyncPolicy.cpp
  src/project/remote/NotesHubRecord.cpp
  src/project/remote/NotesHubConnection.cpp
  src/project/remote/NotesSyncLink.cpp
  src/project/NoteReminders.cpp
  src/project/NoteReminderFiles.cpp
  src/project/BackgroundGatherService.cpp
  src/project/FileReadService.cpp
  src/project/FileWriteService.cpp
  src/project/FileWriteGate.cpp
  src/project/WriteExpectation.cpp
  src/project/GitBlameParser.cpp
  src/project/GitBlameService.cpp
  src/project/GitBranchOperations.cpp
  src/project/GitCommandUtil.cpp
  src/project/GitMetadataSource.cpp
  src/project/GitCommitExecutor.cpp
  src/project/GitCompareService.cpp
  src/project/GitPatchApply.cpp
  src/project/GitPorcelainParser.cpp
  src/project/GitPorcelainV2Parser.cpp
  src/project/GitRepository.cpp
  src/project/GitStatusRefresh.cpp
  src/project/GitRepositoryMetadataTracker.cpp
  src/project/GitRepositoryState.cpp
  src/project/GitStatusService.cpp
  src/project/GitWorkingTreeSnapshot.cpp
  src/project/GitWorktrees.cpp
  src/project/GlobMatch.cpp
  src/project/IgnoreMatcher.cpp
  src/project/PatchApplyTypes.cpp
  src/project/PatchGenerator.cpp
  src/platform/ProcessLauncher.cpp
  src/project/ProjectBackgroundExecutor.cpp
  src/project/ProjectChangeCoalescer.cpp
  src/project/ProjectChangeNormalizer.cpp
  src/project/ProjectFileScanner.cpp
  src/project/ProjectSearchService.cpp
  src/project/ProjectSearchHost.cpp
  src/project/ProjectTraversalFilter.cpp
  src/project/remote/RemoteFrame.cpp
  src/project/remote/RemoteFrameTransport.cpp
  src/project/remote/RemoteProtocol.cpp
  src/project/remote/ServerStatusText.cpp
  src/project/remote/RemoteSearchWire.cpp
  src/project/remote/LinkHeartbeat.cpp
  src/project/remote/MirrorLock.cpp
  src/project/remote/MirrorStore.cpp
  src/project/remote/FileVersionHistory.cpp
  src/project/remote/HostChangeList.cpp
  src/project/remote/MirrorObjects.cpp
  src/project/remote/HostRemovals.cpp
  src/project/remote/LocalChangesUnderway.cpp
  src/project/remote/MirrorPullSchedule.cpp
  src/project/remote/HeldDeletes.cpp
  src/project/remote/MirrorPush.cpp
  src/project/remote/MirrorConflictSettler.cpp
  src/project/remote/MirrorDeleter.cpp
  src/project/remote/HostCopies.cpp
  src/project/remote/HostListing.cpp
  src/project/remote/MirrorPuller.cpp
  src/project/remote/MirrorTreeOps.cpp
  src/project/remote/MirrorPusher.cpp
  src/project/remote/MirrorKindChange.cpp
  src/project/remote/MirrorReconcile.cpp
  src/project/remote/MirrorTrace.cpp
  src/project/remote/RecentlyDeleted.cpp
  src/project/remote/MirrorSyncEngine.cpp
  src/project/remote/MirrorRoutingWriteGate.cpp
  src/project/remote/MirrorWriteGate.cpp
  src/project/remote/RemoteManifest.cpp
  src/project/remote/RemoteProject.cpp
  src/project/remote/RemoteProjectCloser.cpp
  src/project/remote/TreeFiles.cpp
  src/project/remote/RemoteWorkspace.cpp
  src/project/remote/RemotePathMap.cpp
  src/project/remote/RemotePeer.cpp
  src/project/remote/RemoteProcessLauncher.cpp
  src/project/remote/PortBaseline.cpp
  src/project/remote/RemoteServerClient.cpp
  src/project/remote/RemoteServerCommand.cpp
  src/project/remote/RemoteConnection.cpp
  src/project/remote/RemoteHostSession.cpp
  src/project/remote/RemoteServerPaths.cpp
  src/project/remote/RemoteTerminalChannel.cpp
  src/terminal/TerminalAnsiColors.cpp
  src/terminal/TerminalBase64.cpp
  src/terminal/TerminalCsiParser.cpp
  src/terminal/TerminalMouseEncoder.cpp
  src/terminal/TerminalHoverAffordance.cpp
  src/terminal/TerminalPointerShape.cpp
  src/terminal/TerminalOscClipboard.cpp
  src/terminal/TerminalSearch.cpp
  src/terminal/TerminalSession.cpp
  src/terminal/TerminalHostFrameBuilder.cpp
  src/terminal/TerminalHostWire.cpp
  src/terminal/TerminalHostInput.cpp
  src/terminal/TerminalSelection.cpp
  src/terminal/TerminalRowPlan.cpp
  src/terminal/TerminalLinks.cpp
  src/terminal/TerminalRowSpace.cpp
  src/util/ColorMath.cpp
  src/terminal/TerminalPredictionOverlay.cpp
  src/terminal/TerminalSessionCsi.cpp
  src/terminal/TerminalSessionHost.cpp
  src/terminal/TerminalSessionHostHistory.cpp
  src/platform/TerminalLifeTrace.cpp
  src/terminal/TerminalSessionInput.cpp
  src/terminal/TerminalSessionInputEncoding.cpp
  src/terminal/TerminalSessionModes.cpp
  src/terminal/TerminalSessionOsc.cpp
  src/terminal/ProgramStatus.cpp
  src/terminal/TerminalCellExtraTable.cpp
  src/terminal/TerminalSessionOutput.cpp
  src/terminal/TerminalSessionScreen.cpp
  src/terminal/TerminalSessionSearch.cpp
  src/terminal/TerminalSessionSgr.cpp
  src/util/AnsiPalette.cpp
  src/util/BackgroundTaskCounter.cpp
  src/util/CommandLine.cpp
  src/util/DebugTrace.cpp
  src/util/DurableFile.cpp
  src/util/GitConflictMarkers.cpp
  src/util/JsonFormat.cpp
  src/util/JsonValue.cpp
  src/util/Log.cpp
  src/util/MainThreadMailbox.cpp
  src/util/Parse.cpp
  src/util/PerformanceCounters.cpp
  src/util/PerformanceTrace.cpp
  src/util/SerialWorkQueue.cpp
  src/util/ContentHash.cpp
  src/util/Zstd.cpp
  src/util/Sha256.cpp
  src/util/StringUtil.cpp
  src/util/TaskExecutor.cpp
  src/util/TextFileIO.cpp
  src/util/TraceChannel.cpp
  src/util/WindowPresentation.cpp
)

# The shell: rendering, the workspace, the plugin host and the app. Everything that
# needs a window, plus the editor and render value types the window paints with.
set(MICROIDE_CORE_SOURCES
  src/app/LostWakeRelay.cpp
  src/app/SdlWaker.cpp
  src/editor/CompletionFilter.cpp
  src/editor/BracketScanner.cpp
  src/editor/SmartSelect.cpp
  src/editor/BreakpointRender.cpp
  src/editor/BreakpointStore.cpp
  src/editor/FunctionBreakpointStore.cpp
  src/editor/DecoratedTextGridRenderer.cpp
  src/editor/ExecutionLineRender.cpp
  src/editor/DiagnosticsRender.cpp
  src/editor/DiagnosticsStore.cpp
  src/editor/PluginDecorationStore.cpp
  src/editor/GutterIconRegistry.cpp
  src/editor/EolDecorationLayout.cpp
  src/editor/InlayHintColumns.cpp
  src/editor/PluginSurfaceStore.cpp
  src/editor/EditorRowYLayout.cpp
  src/editor/EditorInsetLayout.cpp
  src/editor/EditorRowRecord.cpp
  src/editor/EditorViewRenderer.cpp
  src/editor/WelcomeView.cpp
  src/editor/FoldingModel.cpp
  src/editor/HighlightPrefetchService.cpp
  src/editor/IndentDetect.cpp
  src/editor/IndentGuides.cpp
  src/editor/LineIndentScan.cpp
  src/editor/RowDecorationBuilder.cpp
  src/editor/ReloadLineMap.cpp
  src/editor/LineRegexSearch.cpp
  src/editor/RuntimeSyntaxRegistry.cpp
  src/editor/ColumnSelection.cpp
  src/editor/ShapingActions.cpp
  src/editor/SingleLineKeyHandler.cpp
  src/editor/SnippetEngine.cpp
  src/editor/SyntaxDefinitionLoader.cpp
  src/editor/SyntaxHighlighter.cpp
  src/editor/TextDragDrop.cpp
  src/editor/TextLayout.cpp
  src/editor/SaveNormalization.cpp
  src/editor/TextBuffer.cpp
  src/editor/DocumentSnapshot.cpp
  src/editor/PieceTree.cpp
  src/editor/TextLayoutCache.cpp
  src/editor/TextViewport.cpp
  src/editor/TextViewportEditEngine.cpp
  src/editor/TextViewportFileIO.cpp
  src/editor/TextViewportHighlightCache.cpp
  src/editor/TextViewportLanguageBehavior.cpp
  src/editor/TextViewportMultiCaret.cpp
  src/editor/TextViewportUndoHistory.cpp
  src/editor/TextViewportViewState.cpp
  src/workspace/persistence/PersistedRecordDump.cpp
  src/plugin/PluginLuaInterop.cpp
  src/plugin/PluginLuaBufferProjectInterop.cpp
  src/plugin/PluginLuaContextInterop.cpp
  src/plugin/PluginContributionInterop.cpp
  src/plugin/PluginBufferLifecycleInterop.cpp
  src/plugin/PluginInstallRoot.cpp
  src/plugin/PluginDiscoveryInterop.cpp
  src/plugin/PluginDataDirectoryInterop.cpp
  src/plugin/PluginHoverQueryInterop.cpp
  src/plugin/PluginDiagnosticsInterop.cpp
  src/plugin/PluginDecorationInterop.cpp
  src/plugin/PluginSurfaceInterop.cpp
  src/plugin/PluginLifecycleCallbackInterop.cpp
  src/plugin/PluginLifecycleLoadInterop.cpp
  src/plugin/PluginLifecycleResetInterop.cpp
  src/plugin/PluginPathInterop.cpp
  src/plugin/PluginLanguageProviderQueryInterop.cpp
  src/plugin/PluginProcessInterop.cpp
  src/plugin/PluginProviderQueryInterop.cpp
  src/plugin/PluginRuntimeApiInterop.cpp
  src/plugin/PluginRegistryInterop.cpp
  src/plugin/PluginPresentationRegistrationParsers.cpp
  src/plugin/PluginProviderRegistrationParsers.cpp
  src/plugin/PluginRegistrationParsers.cpp
  src/plugin/PluginSidebarHoverInterop.cpp
  src/plugin/PluginStateTeardownInterop.cpp
  src/plugin/PluginWorkspaceInterop.cpp
  src/plugin/LuaBudgetedPatterns.cpp
  src/plugin/LuaRuntime.cpp
  src/plugin/PluginHost.cpp
  src/plugin/PluginHostCallbacks.cpp
  src/plugin/PluginHostSnapshot.cpp
  src/plugin/PluginHostSaveParticipants.cpp
  src/render/DebugTextBackend.cpp
  src/render/StringTextureCache.cpp
  src/render/TextBackendPool.cpp
  src/render/TextRenderer.cpp
  src/render/DrawRecorder.cpp
  src/render/PaintElement.cpp
  src/render/Theme.cpp
  src/render/PixelDiff.cpp
  src/render/ThemeFile.cpp
  src/render/ThemeCatalog.cpp
  src/render/ThemeGate.cpp
  src/render/ProjectAccent.cpp
  src/render/PluginDisplayList.cpp
  src/render/PluginDisplayListRenderer.cpp
  src/render/ExifOrientation.cpp
  src/render/RasterDecode.cpp
  src/render/RasterSources.cpp
  src/render/SurfaceTextureCache.cpp
  src/workspace/shell/WorkspaceShellCompare.cpp
  src/workspace/shell/WorkspaceShellCompareMerge.cpp
  src/workspace/MergeWrapRows.cpp
  src/workspace/DiffSurfaceLayout.cpp
  src/workspace/MergeTrackedConflicts.cpp
  src/workspace/MenuPopupGeometry.cpp
  src/workspace/KeycodeText.cpp
  src/workspace/state/EditorGroupTabs.cpp
  src/workspace/render/CompareVisibleLayoutCache.cpp
  src/workspace/render/WorkspaceShellRenderCompare.cpp
  src/workspace/git/ReviewSessionCoordinator.cpp
  src/workspace/git/ReviewTabPlan.cpp
  src/workspace/git/WorktreePick.cpp
  src/workspace/git/CommitPick.cpp
  src/workspace/services/StatusBarModelService.cpp
  src/workspace/services/TabStripService.cpp
  src/workspace/render/TabStripAnimation.cpp
  src/workspace/WorkspaceTabStripChrome.cpp
  src/workspace/coordinators/WorkspaceChromeMouseCoordinator.cpp
  src/workspace/coordinators/WorkspaceCompareInteractionCoordinator.cpp
  src/workspace/coordinators/WorkspaceCompareMouseCoordinator.cpp
  src/workspace/actions/WorkspaceActionCoordinator.cpp
  src/workspace/actions/ActionAvailabilityFacts.cpp
  src/workspace/actions/ActionAvailabilityRules.cpp
  src/workspace/actions/ActionHandler.cpp
  src/workspace/actions/KeyPressEvents.cpp
  src/workspace/actions/WorkspaceActionAvailability.cpp
  src/workspace/actions/WorkspaceActionServices.cpp
  src/workspace/actions/WorkspaceActionServicesContextFactory.cpp
  src/workspace/actions/WorkspaceActionRequests.cpp
  src/workspace/WorkspaceCommandParsing.cpp
  src/workspace/TerminalAttention.cpp
  src/workspace/WorkspaceFileDrop.cpp
  src/workspace/persistence/RoamingSession.cpp
  src/workspace/persistence/RoamingReview.cpp
  src/workspace/PluginRasterSize.cpp
  src/workspace/control/ControlChannelService.cpp
  src/workspace/control/ControlUiQuery.cpp
  src/workspace/control/ControlBufferQuery.cpp
  src/workspace/control/ControlCompareQuery.cpp
  src/workspace/control/ControlInvariantsQuery.cpp
  src/workspace/control/ControlMemoryQuery.cpp
  src/workspace/control/ControlSurfaceQuery.cpp
  src/workspace/control/ControlUiMarkdownView.cpp
  src/workspace/control/ControlUiShellSources.cpp
  src/workspace/HoverTextWrap.cpp
  src/workspace/control/ControlClient.cpp
  src/workspace/control/ControlProtocol.cpp
  src/workspace/control/ControlSpec.cpp
  src/workspace/ManPage.cpp
  src/workspace/registries/WorkspaceCommandRegistry.cpp
  src/workspace/coordinators/WorkspaceCommandLineCoordinator.cpp
  src/workspace/actions/WorkspaceEditActionExecutor.cpp
  src/workspace/actions/WorkspaceInputActionExecutor.cpp
  src/workspace/actions/WorkspaceLanguageActionExecutor.cpp
  src/workspace/actions/WorkspaceMergeActionExecutor.cpp
  src/workspace/coordinators/EditorPointerHit.cpp
  src/workspace/coordinators/SelectionAutoscroll.cpp
  src/workspace/coordinators/SelectionGranularity.cpp
  src/workspace/coordinators/WorkspaceEditorMouseCoordinator.cpp
  src/workspace/WorkspaceEventOrchestrator.cpp
  src/workspace/actions/WorkspaceGlobalActionExecutor.cpp
  src/workspace/actions/WorkspaceDebugActionExecutor.cpp
  src/workspace/actions/WorkspaceRemoteActionExecutor.cpp
  src/workspace/WorkspaceIndentDetectApply.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinator.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinatorBindings.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinatorModal.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinatorSurfaces.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinatorSettings.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinatorSidebar.cpp
  src/workspace/coordinators/WorkspaceKeyInputCoordinatorEditor.cpp
  src/workspace/coordinators/WorkspaceMergeMouseCoordinator.cpp
  src/workspace/coordinators/WorkspaceMenuCoordinator.cpp
  src/workspace/registries/WorkspaceMenuRegistry.cpp
  src/workspace/coordinators/WorkspacePanelMouseCoordinator.cpp
  src/workspace/actions/WorkspaceProjectActionExecutor.cpp
  src/workspace/actions/WorkspaceSearchActionExecutor.cpp
  src/workspace/actions/WorkspaceGitActionExecutor.cpp
  src/workspace/actions/WorkspaceNotesActionExecutor.cpp
  src/workspace/actions/WorkspaceSidebarActionExecutor.cpp
  src/workspace/coordinators/WorkspaceTextInputCoordinator.cpp
  src/workspace/coordinators/WorkspaceTextInputCoordinatorTerminal.cpp
  src/workspace/actions/WorkspaceCompareActionExecutor.cpp
  src/workspace/actions/WorkspaceTabActionExecutor.cpp
  src/workspace/actions/WorkspaceTerminalActionExecutor.cpp
  src/workspace/services/EditorBlameOverlayService.cpp
  src/workspace/shell/WorkspaceShellCursor.cpp
  src/workspace/coordinators/WorkspaceDiffTabCoordinator.cpp
  src/workspace/coordinators/WorkspaceDirtyPromptCoordinator.cpp
  src/workspace/coordinators/WorkspaceDirtyPromptCoordinatorContinuations.cpp
  src/workspace/services/PromptSurfaceService.cpp
  src/workspace/WorkspaceEditorBanner.cpp
  src/workspace/shell/WorkspaceShellEditor.cpp
  src/workspace/shell/WorkspaceShellEditorSplits.cpp
  src/workspace/WorkspaceTabExternalChangeOps.cpp
  src/workspace/state/EditorNavigationHistory.cpp
  src/workspace/state/LaunchConfigChoice.cpp
  src/workspace/state/SaveContinuationState.cpp
  src/workspace/shell/WorkspaceShellInteraction.cpp
  src/workspace/SystemClipboard.cpp
  src/workspace/shell/WorkspaceShellMenu.cpp
  src/workspace/shell/WorkspaceShellMouse.cpp
  src/workspace/shell/WorkspaceShellMouseMotion.cpp
  src/workspace/shell/WorkspaceShellOverlay.cpp
  src/workspace/shell/WorkspaceShellProjectSearch.cpp
  src/workspace/shell/WorkspaceShellProjectChanges.cpp
  src/workspace/shell/WorkspaceShellBufferSearch.cpp
  src/workspace/shell/WorkspaceShellPresentation.cpp
  src/workspace/CaretRedraw.cpp
  src/workspace/shell/WorkspaceShellRedraw.cpp
  src/workspace/render/WorkspaceShellRenderFrame.cpp
  src/workspace/render/EditorRowUnits.cpp
  src/workspace/render/RowKeyVerification.cpp
  src/workspace/render/CompareRowUnits.cpp
  src/workspace/render/WorkspaceShellRenderSidebar.cpp
  src/workspace/render/OverlayPaint.cpp
  src/workspace/render/WorkspaceShellRenderBottomPanel.cpp
  src/workspace/render/WorkspaceShellRenderMenus.cpp
  src/workspace/render/PromptDialogPaint.cpp
  src/workspace/render/EditorBannerPaint.cpp
  src/workspace/render/WorkspaceShellRenderChrome.cpp
  src/workspace/render/WorkspaceShellRenderStatusBar.cpp
  src/workspace/render/NotificationToastPaint.cpp
  src/workspace/render/EditorHoverCardLayout.cpp
  src/workspace/render/HoverCardPaint.cpp
  src/workspace/render/WorkspaceShellRenderSettingsOverlay.cpp
  src/workspace/render/WorkspaceShellRenderTextInput.cpp
  src/workspace/render/SingleLineViewMetrics.cpp
  src/workspace/render/KindLetter.cpp
  src/workspace/render/RenderViewModelBuilder.cpp
  src/workspace/render/RenderViewModelBuilderSettings.cpp
  src/workspace/render/TerminalRowPaint.cpp
  src/workspace/render/WorkspaceShellHoverPopup.cpp
  src/workspace/render/EditorTextRow.cpp
  src/workspace/render/WorkspaceShellHoverTargets.cpp
  src/workspace/persistence/WorkspacePersistenceCoordinator.cpp
  src/workspace/shell/WorkspaceShellPlugins.cpp
  src/workspace/PluginEditorEventTracker.cpp
  src/workspace/debug/DebugToolbarSurface.cpp
  src/workspace/shell/WorkspaceShellLsp.cpp
  src/workspace/shell/WorkspaceShellTestAccess.cpp
  src/workspace/shell/WorkspaceShellOutput.cpp
  src/workspace/shell/WorkspaceShellSettingsOverlay.cpp
  src/workspace/shell/WorkspaceShellProjects.cpp
  src/workspace/WorkspacePathUtils.cpp
  src/workspace/coordinators/WorkspacePathMutationCoordinator.cpp
  src/workspace/WorkspaceProjectSearchPresentation.cpp
  src/workspace/WorkspaceProjectPresentation.cpp
  src/workspace/coordinators/WorkspaceProjectCatalogCoordinator.cpp
  src/workspace/services/WorkspaceEditService.cpp
  src/workspace/assist/AssistHost.cpp
  src/workspace/assist/CodeActionAssist.cpp
  src/workspace/assist/CompletionAssist.cpp
  src/workspace/assist/NavigationAssist.cpp
  src/workspace/assist/RefactorAssist.cpp
  src/workspace/assist/ReferenceListing.cpp
  src/workspace/assist/SignatureHelpAssist.cpp
  src/workspace/assist/SnippetAssist.cpp
  src/workspace/git/CompareTabLoad.cpp
  src/workspace/git/CompareTabReview.cpp
  src/workspace/git/BranchReviewStateBridge.cpp
  src/workspace/services/CompareReviewService.cpp
  src/workspace/git/MergeResolverContext.cpp
  src/workspace/git/MergeResultValidation.cpp
  src/workspace/EditorPreferenceSettings.cpp
  src/workspace/FileUri.cpp
  src/workspace/HostPathTranslator.cpp
  src/workspace/render/CompareMergeRender.cpp
  src/workspace/render/CompareReviewControls.cpp
  src/workspace/services/ProjectCatalogService.cpp
  src/workspace/git/GitOperationService.cpp
  src/workspace/git/GitSidebarHeaderLayout.cpp
  src/workspace/HoverTooltipSurface.cpp
  src/workspace/ProjectSearchPanelLayout.cpp
  src/workspace/coordinators/WorkspacePathMutationCoordinatorDirty.cpp
  src/workspace/coordinators/WorkspacePathMutationCoordinatorTabs.cpp
  src/workspace/coordinators/WorkspaceLifecycleCoordinator.cpp
  src/workspace/EditorSplitTree.cpp
  src/workspace/TerminalPaneLayout.cpp
  src/workspace/FindWidgetLayout.cpp
  src/workspace/ToolbarLayout.cpp
  src/workspace/EmptyStateRow.cpp
  src/workspace/ProblemsGrouping.cpp
  src/workspace/TabHeader.cpp
  src/workspace/PanelHeader.cpp
  src/workspace/ToolbarTooltip.cpp
  src/workspace/SidebarRail.cpp
  src/workspace/WorkspaceLayout.cpp
  src/workspace/PickerLayout.cpp
  src/workspace/PickerMatchSpans.cpp
  src/workspace/PopupFrame.cpp
  src/workspace/render/TextInputVisual.cpp
  src/workspace/render/MarkdownHoverCard.cpp
  src/workspace/render/SignatureHelpCard.cpp
  src/workspace/render/OverviewRuler.cpp
  src/workspace/WorkspaceLayoutMergeAndChrome.cpp
  src/workspace/WorkspaceOutputChannels.cpp
  src/workspace/services/RemoteHostService.cpp
  src/workspace/services/BlockedSaveNotices.cpp
  src/workspace/services/HostPaneRevival.cpp
  src/workspace/services/NotesService.cpp
  src/workspace/notes/NotesFolderListings.cpp
  src/workspace/notes/NotesPlaceRows.cpp
  src/workspace/notes/NotesPlaceTargets.cpp
  src/workspace/notes/NotesPlaceText.cpp
  src/workspace/notes/NotesSearch.cpp
  src/workspace/notes/NotesSyncProblems.cpp
  src/workspace/notes/NotesSyncRows.cpp
  src/workspace/notes/NoteDeleteUndo.cpp
  src/workspace/notes/NoteVersions.cpp
  src/workspace/services/NoteReminderService.cpp
  src/workspace/services/NoteReminderSyncService.cpp
  src/workspace/services/NotesSyncService.cpp
  src/workspace/services/RemoteHostServiceActivity.cpp
  src/workspace/services/RemoteHostServiceTerminalEdit.cpp
  src/workspace/services/RemoteHostActivityRows.cpp
  src/workspace/services/TerminalPanelService.cpp
  src/workspace/services/AgentStatusService.cpp
  src/workspace/services/LiveDockService.cpp
  src/workspace/services/QuickPickService.cpp
  src/workspace/services/ThemeService.cpp
  src/workspace/services/TerminalFindService.cpp
  src/workspace/persistence/WorkspacePersistenceBinaryFormat.cpp
  src/workspace/persistence/WorkspacePersistenceBinaryFormatSessions.cpp
  src/workspace/persistence/WorkspacePersistenceBinaryFormatDebug.cpp
  src/workspace/persistence/WorkspacePersistenceBinaryFormatMru.cpp
  src/workspace/git/AutomaticGitRefreshPacer.cpp
  src/workspace/git/GitRepositoryService.cpp
  src/workspace/git/PatchApplyService.cpp
  src/workspace/persistence/EarlierCopyEdits.cpp
  src/workspace/persistence/PersistenceService.cpp
  src/workspace/persistence/RecordLoadNews.cpp
  src/workspace/persistence/RecentsService.cpp
  src/workspace/WorkspacePluginAssetMonitor.cpp
  src/workspace/WorkspacePluginRuntime.cpp
  src/workspace/persistence/WorkspacePersistenceCoordinatorConfig.cpp
  src/workspace/persistence/SessionTextBudget.cpp
  src/workspace/persistence/WorkspacePersistenceCoordinatorSession.cpp
  src/workspace/persistence/WorkspacePersistenceCoordinatorSessionRestore.cpp
  src/workspace/persistence/WorkspacePersistenceCoordinatorDebug.cpp
  src/workspace/persistence/WorkspacePersistenceCoordinatorWorkspaceSession.cpp
  src/workspace/coordinators/WorkspaceProjectDialogCoordinator.cpp
  src/workspace/shell/WorkspaceShellPrompts.cpp
  src/workspace/shell/WorkspaceShellMerge.cpp
  src/workspace/shell/WorkspaceShellMergeState.cpp
  src/workspace/render/WorkspaceShellRenderMerge.cpp
  src/workspace/services/NotificationService.cpp
  src/workspace/coordinators/WorkspaceSidebarCoordinator.cpp
  src/workspace/coordinators/WorkspaceSidebarCoordinatorRefresh.cpp
  src/workspace/coordinators/WorkspaceSidebarCoordinatorActions.cpp
  src/workspace/coordinators/WorkspaceSidebarMouseCoordinator.cpp
  src/workspace/coordinators/WorkspaceSidebarMouseCoordinatorPathDrag.cpp
  src/workspace/coordinators/WorkspaceSidebarMouseCoordinatorScroll.cpp
  src/workspace/coordinators/WorkspaceTabMouseCoordinator.cpp
  src/workspace/coordinators/WorkspaceTabMouseCoordinatorDrag.cpp
  src/workspace/coordinators/WorkspaceTabCoordinator.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorDirty.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorGroups.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorMarkdownView.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorReload.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorSave.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorSaveAs.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorSplits.cpp
  src/workspace/coordinators/WorkspaceTabCoordinatorShellBridge.cpp
  src/workspace/WorkspaceProjectSearchRuntime.cpp
  src/workspace/coordinators/WorkspaceProjectStateCoordinator.cpp
  src/workspace/git/WorkspaceGitOutgoingBase.cpp
  src/workspace/git/GitSidebarCommandCenter.cpp
  src/workspace/git/WorkspaceGitSidebarPresentation.cpp
  src/workspace/shell/WorkspaceShellBootstrapper.cpp
  src/workspace/shell/ShellGlueCache.cpp
  src/workspace/render/WorkspaceShellRender.cpp
  src/workspace/shell/WorkspaceShellSidebar.cpp
  src/workspace/shell/WorkspaceShellCommitWorkflow.cpp
  src/workspace/git/CommitWorkflowState.cpp
  src/workspace/git/CommitWorkflowService.cpp
  src/workspace/shell/WorkspaceShellSidebarMouse.cpp
  src/workspace/shell/WorkspaceShellSingleLineInputMouse.cpp
  src/workspace/shell/WorkspaceShellTerminal.cpp
  src/workspace/shell/WorkspaceShellTerminalTabs.cpp
  src/workspace/registries/WorkspaceKeybindingRegistry.cpp
  src/workspace/WorkspaceLanguageContract.cpp
  src/workspace/WorkspaceFoldingRefresh.cpp
  src/workspace/registries/WorkspaceSettingsRegistry.cpp
  src/workspace/persistence/SettingsStore.cpp
  src/workspace/services/SaveFormatterService.cpp
  src/workspace/services/SettingsViewService.cpp
  src/workspace/services/ShortcutsViewService.cpp
  src/workspace/AboutInfo.cpp
  src/workspace/registries/WorkspaceStatusRegistry.cpp
  src/workspace/registries/WorkspaceSidebarRegistry.cpp
  src/workspace/registries/WorkspaceFileIconRegistry.cpp
  src/workspace/lsp/LspClientTrace.cpp
  src/workspace/JsonRpcMessageFraming.cpp
  src/workspace/lsp/LspFileWatchRegistry.cpp
  src/workspace/lsp/LspPositionEncoding.cpp
  src/workspace/lsp/LspProtocol.cpp
  src/workspace/markdown/MarkdownRuns.cpp
  src/workspace/markdown/MarkdownSyntax.cpp
  src/workspace/markdown/MarkdownBlocks.cpp
  src/workspace/markdown/MarkdownLayout.cpp
  src/workspace/markdown/MarkdownViewJob.cpp
  src/workspace/markdown/MarkdownViewService.cpp
  src/workspace/markdown/MarkdownImages.cpp
  src/workspace/markdown/MarkdownLinks.cpp
  src/workspace/markdown/MarkdownScope.cpp
  src/workspace/markdown/MarkdownViewFrame.cpp
  src/workspace/render/MarkdownViewPaint.cpp
  src/workspace/lsp/HoverPresentation.cpp
  src/workspace/lsp/LspService.cpp
  src/workspace/lsp/LspWorkspaceEditOps.cpp
  src/workspace/lsp/WorkspaceLspClient.cpp
  src/workspace/lsp/WorkspaceLspClientRequests.cpp
  src/workspace/lsp/WorkspaceLspClientDispatch.cpp
  src/workspace/lsp/WorkspaceLspClientLifecycle.cpp
  src/workspace/lsp/LspRequestsInFlight.cpp
  src/workspace/lsp/RetiredLspClients.cpp
  src/workspace/lsp/WorkspaceLspManager.cpp
  src/workspace/debug/DapProtocol.cpp
  src/workspace/debug/WorkspaceDapClient.cpp
  src/workspace/debug/WorkspaceDapManager.cpp
  src/workspace/debug/DebugSession.cpp
  src/workspace/debug/DebugSessionBreakpoints.cpp
  src/workspace/debug/DebugSessionExecution.cpp
  src/workspace/debug/DebugService.cpp
  src/workspace/debug/DebugServiceBreakpoints.cpp
  src/workspace/debug/DebugServiceCallbacks.cpp
  src/workspace/debug/DebugServiceVariables.cpp
  src/workspace/debug/DebugBreakpointsModel.cpp
  src/workspace/debug/DebugValueTree.cpp
  src/workspace/debug/DebugValueTreeNodes.cpp
  src/workspace/debug/DebugVariablesModel.cpp
  src/workspace/debug/DebugWatchModel.cpp
  src/workspace/debug/DebugPaneRegistry.cpp
  src/workspace/debug/DebugPaneSections.cpp
  src/workspace/debug/DebugPaneLayout.cpp
  src/workspace/render/DebugPaneHeaderPaint.cpp
  src/workspace/render/DebugPaneRender.cpp
  src/workspace/render/GitSidebarPaint.cpp
  src/workspace/render/SidebarListPaint.cpp
  src/workspace/render/TreeSidebarPaint.cpp
  src/workspace/render/SidebarRailPaint.cpp
  src/workspace/render/SidebarDockPaint.cpp
  src/workspace/render/ToolbarPaint.cpp
  src/workspace/render/EmptyStateRowPaint.cpp
  src/workspace/render/MenuPopupPaint.cpp
  src/workspace/render/BottomPanelTerminalGridPaint.cpp
  src/workspace/render/SettingsCardPaint.cpp
  src/workspace/render/ShortcutsTabPaint.cpp
  src/workspace/render/SearchSidebarPaint.cpp
  src/workspace/render/DiffDividerGeometry.cpp
  src/workspace/debug/DebugPaneService.cpp
  src/workspace/debug/DebugPaneMouseCoordinator.cpp
  # Provider registries (completion/code-action/formatter/save-participant)
  # are header-only ProviderRegistry<Spec> aliases; no .cpp.
  src/workspace/WorkspaceTestController.cpp
  src/workspace/WorkspaceVirtualDocument.cpp
  src/workspace/WorkspaceTerminalSelection.cpp
  src/workspace/BufferFindScope.cpp
  src/workspace/EditorBodyDrop.cpp
  src/workspace/ProjectSearchLiveHits.cpp
  src/workspace/OpenDocumentWatch.cpp
  src/workspace/WorkspaceTextSearch.cpp
  src/workspace/shell/WorkspaceShell.cpp
)

# Shared core: the bulk of the codebase, compiled exactly once and linked (as
# object files) into microide, microide_tests, and microide_perf. Core no longer
# branches on MICROIDE_TESTING (test seams are runtime-gated), so a single object
# set is ABI- and behavior-identical for all three binaries — eliminating the
# former double compile of these translation units. Consumers splice the objects
# in via $<TARGET_OBJECTS:microide_core> and keep their own link libraries, so the
# library only needs the usage requirements to *compile* these sources.
add_library(microide_core OBJECT ${MICROIDE_CORE_SOURCES})
target_include_directories(microide_core PRIVATE src)
# SYSTEM: stb_image.h is vendored upstream code. Its warnings (35 of them under a
# broad -W set) are not ours to fix, and leaving them in the stream is what makes a
# real one — like the dead ternary -Wduplicated-branches found in EditorSplitTree —
# invisible in the noise. This is also what lets that flag be permanent below.
target_include_directories(microide_core SYSTEM PRIVATE third_party/stb)
target_link_libraries(microide_core PRIVATE ${MICROIDE_SDL3_TARGET} ${MICROIDE_KERNEL_LIBS})
if(NOT MICROIDE_LUA_TARGET STREQUAL "")
  target_link_libraries(microide_core PRIVATE ${MICROIDE_LUA_TARGET})
endif()
target_compile_definitions(microide_core PRIVATE
  MICROIDE_HAS_LUA_PLUGINS=$<BOOL:${MICROIDE_ENABLE_LUA_PLUGINS}>
  MICROIDE_VERSION="${PROJECT_VERSION}"
)
string(TIMESTAMP MICROIDE_BUILD_DATE "%Y-%m-%d" UTC)
# The only test source that knows where this checkout is: every other test object is
# then the same in every checkout, and the compiler cache shares it.
set_source_files_properties(tests/support/TestPaths.cpp PROPERTIES
  COMPILE_DEFINITIONS "MICROIDE_SERVER_BINARY=\"$<TARGET_FILE:microide-server>\";MICROIDE_TEST_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests\"")
set_source_files_properties(src/workspace/AboutInfo.cpp PROPERTIES
  COMPILE_DEFINITIONS MICROIDE_BUILD_DATE="${MICROIDE_BUILD_DATE}")
if(NOT MICROIDE_SDL3_TTF_TARGET STREQUAL "")
  # TextBackendPool.cpp (a core TU) compiles against the TTF backend header under
  # this define; link the TTF target for its include dirs. The backend .cpp files
  # themselves stay per-binary (see each target below).
  target_compile_definitions(microide_core PRIVATE MICROIDE_HAS_SDL3_TTF=1)
  target_link_libraries(microide_core PRIVATE ${MICROIDE_SDL3_TTF_TARGET})
endif()
# High-signal warning classes beyond -Wall/-Wextra, kept as a ratchet: each one
# found a real defect in the 2026-07-25 sweep and the tree is currently clean of
# them. -Wmissing-declarations catches a TU-local helper that accidentally kept
# external linkage (an ODR hazard and a missed-inlining signal);
# -Wduplicated-cond catches a copy-pasted branch condition. Production targets
# only: the test binary's per-file Register*Tests entry points are declared in a
# header each TU deliberately does not include, so -Wmissing-declarations is all
# noise there.
#
# -Wduplicated-cond is GCC-only; clang rejects the flag with
# -Wunknown-warning-option, which -Werror would turn into a hard build failure.
# Keep the GCC-only flags behind the compiler check; -Wmissing-declarations
# exists in both.
#
# The clang lanes this guard protects are `run-checks.sh coverage` and, since it
# was added, `run-checks.sh clang-build` — which is also the only lane that sets
# MICROIDE_WARNINGS_AS_ERRORS=ON, so it is the only place -Werror can bite. NOT
# the sanitizer presets: an earlier version of this comment said they build with
# clang and they do not. CMakePresets.json sets no compiler for asan/ubsan/tsan,
# so all three use the default /usr/bin/c++ (GCC).
set(MICROIDE_EXTRA_WARNINGS -Wmissing-declarations)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # Both are dead-code shapes rather than style: a condition whose arms are
  # identical, or an else-if repeating an earlier test, is a decision that was
  # written and then does not happen. The sweep that added -Wduplicated-cond found
  # dead ternaries; the one that added -Wduplicated-branches found another
  # (EditorSplitTree::Rebuild). GCC-only — clang has neither, and turns an unknown
  # -W into an error under -Werror.
  list(APPEND MICROIDE_EXTRA_WARNINGS -Wduplicated-cond -Wduplicated-branches)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_core PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers ${MICROIDE_EXTRA_WARNINGS})
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_core PRIVATE -Werror)
  endif()
endif()

# The kernel half: its own object library, and no SDL in its link libraries. What that buys, precisely:
#
#  * a kernel TU naming `Uint32` or `SDL_Color` without an explicit SDL include now
#    FAILS TO COMPILE. When every TU was given SDL's header it compiled fine, which
#    is how those types reached the terminal's data model unnoticed;
#  * the kernel objects are a separable link unit, which is what a headless agent
#    binary links instead of the whole thirty-MB shell.
#
# It does NOT catch a kernel TU that writes `#include <SDL3/SDL.h>` itself: SDL's
# headers sit on the default system include path and the shell links SDL for the
# final binary anyway. CheckKernelStaysFreeOfTheWindowingLibrary is what catches
# that, and the two are complementary rather than redundant.
add_library(microide_kernel OBJECT ${MICROIDE_KERNEL_SOURCES})
target_include_directories(microide_kernel PRIVATE src)
target_compile_definitions(microide_kernel PRIVATE MICROIDE_VERSION="${PROJECT_VERSION}")
target_link_libraries(microide_kernel PRIVATE ${MICROIDE_KERNEL_LIBS})
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_kernel PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers ${MICROIDE_EXTRA_WARNINGS})
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_kernel PRIVATE -Werror)
  endif()
endif()

# Link probe: an almost-empty binary that links EVERY kernel object and nothing but
# libc++ and pcre2. A kernel TU that calls an SDL function, or a shell-layer one,
# fails here with an undefined reference — which neither the include lint nor the
# compiler can see. It is built by the default build, so the failure is a build
# failure and not a test nobody runs.
add_executable(microide_kernel_link_probe
  tools/kernel/kernel_link_probe.cpp
  $<TARGET_OBJECTS:microide_kernel>
)
target_include_directories(microide_kernel_link_probe PRIVATE src)
target_link_libraries(microide_kernel_link_probe PRIVATE ${MICROIDE_KERNEL_LIBS})
# Run it too: linking proves the kernel needs no window, running proves it WORKS
# without one. The test asserts on each area's return value, so a probe hollowed out
# to `return 0` fails here rather than passing.
add_test(NAME microide_kernel_link_probe COMMAND microide_kernel_link_probe)

# SDL's Vulkan renderer once wrote the 1366th constant change in a command buffer
# 32 bytes past its 64 KiB uniform buffer (cmake/patches/sdl3-vulkan-constant-
# buffer-overrun.patch; dev-docs/platform/sdl-vulkan-constant-buffer-overrun.md).
# 3000 alternating fills and texture copies, read back, through the SDL microide
# links, on a private Xvfb. Needs Xvfb and a Vulkan device (lavapipe on the dev
# PC); without either it reports itself skipped. It turns LeakSanitizer off
# (__lsan_is_turned_off): SDL unloads libX11 and the Vulkan driver at SDL_Quit,
# and what their globals and threads held then reads as leaks in modules no
# longer there to name or suppress.
if(NOT MICROIDE_KERNEL_ONLY)
  # A theme file against the contrast gate: every failing pair with its ratio, the
  # lines the app's Details channel shows, without starting the app. For iterating
  # on a palette (dev-docs/design/themes.md). render/Theme.h names SDL_Color, so it
  # needs SDL's headers, which a server-only build does not configure.
  add_executable(microide_theme_check
    tools/theme-check/theme_check.cpp
    src/render/ProjectAccent.cpp
    src/render/ThemeFile.cpp
    src/render/ThemeGate.cpp
    $<TARGET_OBJECTS:microide_kernel>
  )
  target_include_directories(microide_theme_check PRIVATE src)
  target_link_libraries(microide_theme_check PRIVATE ${MICROIDE_KERNEL_LIBS} SDL3::Headers)

  add_executable(microide_sdl_vulkan_probe tools/sdl/vulkan_constant_buffer_probe.cpp)
  target_link_libraries(microide_sdl_vulkan_probe PRIVATE ${MICROIDE_SDL3_TARGET})
  add_test(NAME microide_sdl_vulkan_probe
           COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tools/sdl/with-xvfb.sh $<TARGET_FILE:microide_sdl_vulkan_probe>)
  set_tests_properties(microide_sdl_vulkan_probe PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()

# The remote host's daemon (dev-docs/design/remote-projects.md § 6.6): the kernel
# and its own sources, nothing else — the same link unit as the probe above plus a
# protocol and a socket. No SDL, no fonts, no Lua; CheckServerStaysFreeOfTheShell
# keeps the sources honest and this link line keeps the objects honest. Packaged
# builds link it statically, one per architecture (MICROIDE_SERVER_STATIC via
# tools/build-server.sh); dev and sanitizer builds link it normally so every lane
# covers it.
if(NOT ANDROID)
  add_executable(microide-server
    src/server/GitStatusSampler.cpp
    src/server/HostActivity.cpp
    src/server/ListenerOwners.cpp
    src/server/ListeningPorts.cpp
    src/server/ProcessActivity.cpp
    src/server/ProcessTable.cpp
    src/server/RemoteServer.cpp
    src/server/RemoteServerWorkspace.cpp
    src/server/ServerMain.cpp
    src/server/TerminalTable.cpp
    src/server/WorkspaceTree.cpp
    src/server/WorkspaceWatch.cpp
    $<TARGET_OBJECTS:microide_kernel>
  )
  target_include_directories(microide-server PRIVATE src)
  target_link_libraries(microide-server PRIVATE ${MICROIDE_KERNEL_LIBS})
  target_compile_definitions(microide-server PRIVATE MICROIDE_VERSION="${PROJECT_VERSION}")
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microide-server PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers ${MICROIDE_EXTRA_WARNINGS})
    if(MICROIDE_WARNINGS_AS_ERRORS)
      target_compile_options(microide-server PRIVATE -Werror)
    endif()
  endif()
  if(MICROIDE_SERVER_STATIC)
    # Stripped too: it is copied to every host over ssh on install.
    target_link_options(microide-server PRIVATE -static -s)
  endif()
endif()

include(cmake/MobileBridge.cmake)

if(MICROIDE_KERNEL_ONLY)
  # Everything below is the GUI, its tests and its tools.
  return()
endif()



add_executable(microide
  src/app/main.cpp
  src/app/AppStartupOptions.cpp
  src/app/Application.cpp
  src/app/TerminationSignals.cpp
  src/app/DirtyRegionPolicy.cpp
  src/app/RedrawTraceAccumulator.cpp
  src/app/RedrawVerifier.cpp
  src/app/SceneTexturePresenter.cpp
  $<TARGET_OBJECTS:microide_runtime_syntax_generated>
  $<TARGET_OBJECTS:microide_builtin_themes>
  $<TARGET_OBJECTS:microide_kernel>
  $<TARGET_OBJECTS:microide_core>
)

# Every binary in CMAKE_RUNTIME_OUTPUT_DIRECTORY reads the assets beside it. The
# tests depend on this copy too: when only they were built, they found no assets,
# fell back to a system font, and measured text in a font the app never ships.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
  add_custom_target(microide_runtime_assets
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets"
            "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/assets")
  add_dependencies(microide microide_runtime_assets)
endif()

if(NOT MICROIDE_SDL3_TTF_TARGET STREQUAL "")
  target_sources(microide PRIVATE
    src/render/SdlTtfTextBackend.cpp
    src/render/AsciiGlyphAtlas.cpp
    src/render/GlyphClusterAtlas.cpp)
  target_compile_definitions(microide PRIVATE MICROIDE_HAS_SDL3_TTF=1)
  target_link_libraries(microide PRIVATE ${MICROIDE_SDL3_TTF_TARGET})
  if(NOT MICROIDE_FONTCONFIG_TARGET STREQUAL "")
    target_compile_definitions(microide PRIVATE MICROIDE_HAS_FONTCONFIG=1)
    target_link_libraries(microide PRIVATE ${MICROIDE_FONTCONFIG_TARGET})
  endif()
endif()

target_include_directories(microide PRIVATE src)
target_include_directories(microide SYSTEM PRIVATE third_party/stb)
target_link_libraries(microide PRIVATE ${MICROIDE_SDL3_TARGET} ${MICROIDE_KERNEL_LIBS})
if(NOT MICROIDE_LUA_TARGET STREQUAL "")
  target_link_libraries(microide PRIVATE ${MICROIDE_LUA_TARGET})
endif()
target_compile_definitions(microide PRIVATE
  MICROIDE_HAS_LUA_PLUGINS=$<BOOL:${MICROIDE_ENABLE_LUA_PLUGINS}>
  MICROIDE_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(microide PRIVATE util)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  # -Wno-missing-field-initializers: the codebase uses C++20 designated initializers
  # pervasively and intentionally omits trailing fields (they zero-initialize). The
  # -Wextra sub-warning flags every such site as a false positive, so disable it
  # rather than litter hundreds of call sites with explicit zero-inits.
  target_compile_options(microide PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers ${MICROIDE_EXTRA_WARNINGS})
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide PRIVATE -Werror)
  endif()
endif()

set(MICROIDE_DESKTOP_FILE "${CMAKE_CURRENT_BINARY_DIR}/microide.desktop")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/packaging/microide.desktop.in"
  "${MICROIDE_DESKTOP_FILE}"
  @ONLY
)

# --- Runtime libraries ----------------------------------------------------
#
# Every release up to and including v2.8.0 shipped a .deb whose binary needed
# libSDL3.so.0 and libSDL3_ttf.so.0, listed neither in Depends:, and bundled
# neither: it started only on the maintainer's machine. SDL and SDL_ttf are now
# linked statically (microide_add_sdl above), and every other library the binary
# needs is dpkg-owned, so CPACK_DEBIAN_PACKAGE_SHLIBDEPS lists it.
# scripts/ci/verify-deb-runtime.sh launches the built package on a clean library
# path to keep it that way.

install(TARGETS microide RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# One static microide-server per architecture, for installing on a host
# (platform::ResolveBundledServerBinary looks in lib/microide/server). Built by
# tools/build-server.sh before packaging; tools/release.sh checks both are in the
# .deb. OPTIONAL so a developer's `cpack` without them still packages.
set(MICROIDE_PACKAGED_SERVERS_ROOT "${CMAKE_SOURCE_DIR}/build" CACHE PATH
    "Where tools/build-server.sh left server-<arch>/microide/microide-server")
foreach(_server_arch IN ITEMS x86_64 aarch64)
  install(PROGRAMS "${MICROIDE_PACKAGED_SERVERS_ROOT}/server-${_server_arch}/microide/microide-server"
          DESTINATION lib/microide/server
          RENAME "microide-server-${_server_arch}"
          OPTIONAL)
endforeach()
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/microide.1"
        DESTINATION "${CMAKE_INSTALL_MANDIR}/man1")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/microide/assets")
endif()
install(FILES "${MICROIDE_DESKTOP_FILE}"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/microide.png"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/pixmaps")
# Themed hicolor icon set (rendered from assets/icons/microide.svg).
foreach(_microide_icon_size 16 24 32 48 64 128 256)
  install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/hicolor/${_microide_icon_size}x${_microide_icon_size}/apps/microide.png"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_microide_icon_size}x${_microide_icon_size}/apps")
endforeach()
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/microide.svg"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")

set(CPACK_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_PACKAGE_VENDOR "${PROJECT_NAME}")
set(CPACK_PACKAGE_CONTACT "Pablo Jimenez Mateo <pablojimenezmateo@gmail.com>")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Pablo Jimenez Mateo <pablojimenezmateo@gmail.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "microide - a native, low-footprint keyboard-first IDE")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME
    "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_OUTPUT_FILE_PREFIX "${CMAKE_BINARY_DIR}")
set(CPACK_GENERATOR "DEB")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)

include(CPack)

# The test helpers stretch their deadlines and skip absolute timing bounds in a
# sanitizer build (tests/TestSupport.cpp, IsSanitizerBuild). The compilers name
# ASan and TSan with a macro but not UBSan, so a build with UBSan alone ran every
# timing bound as an uninstrumented one would (a loaded ubsan lane failed
# RemoteFrameTransport/BulkWindowSettlesAtTheBandwidthDelayProduct at 97.8 % of
# the bound). The build knows; it says so for every sanitizer.
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=")
  set_source_files_properties(tests/TestSupport.cpp PROPERTIES
                              COMPILE_DEFINITIONS MICROIDE_TEST_SANITIZER_BUILD=1)
endif()

add_executable(microide_tests
  src/app/Application.cpp
  src/app/TerminationSignals.cpp
  src/app/SceneTexturePresenter.cpp
  src/app/DirtyRegionPolicy.cpp
  src/app/RedrawTraceAccumulator.cpp
  src/app/RedrawVerifier.cpp
  $<TARGET_OBJECTS:microide_runtime_syntax_generated>
  $<TARGET_OBJECTS:microide_builtin_themes>
  $<TARGET_OBJECTS:microide_kernel>
  $<TARGET_OBJECTS:microide_core>
  tests/ApplicationTests.cpp
  tests/AppStartupOptionsTests.cpp
  src/app/AppStartupOptions.cpp
  tests/BoundedResourceCapsTests.cpp
  tests/ControlClientTests.cpp
  tests/ControlProtocolRobustnessTests.cpp
  tests/ControlProtocolTests.cpp
  tests/ControlSpecTests.cpp
  tests/ControlChannelServiceTests.cpp
  tests/WorkspaceShellControlSettingsTests.cpp
  tests/WorkspaceShellLspSettingsTests.cpp
  tests/LspServerReadinessTests.cpp
  tests/CompareReviewTests.cpp
  tests/BranchReviewStateTests.cpp
  tests/PatchApplyTests.cpp
  tests/BreakpointStoreTests.cpp
  tests/DiagnosticsStoreTests.cpp
  tests/PluginDecorationStoreTests.cpp
  tests/PluginSurfaceStoreTests.cpp
  tests/PluginSurfacePreviewTests.cpp
  tests/PluginDisplayListTests.cpp
  tests/EditorRowYLayoutTests.cpp
  tests/EditorInsetLayoutTests.cpp
  tests/EolDecorationLayoutTests.cpp
  tests/InlayHintColumnsTests.cpp
  tests/RowInsetsTests.cpp
  tests/DirtyRegionPolicyTests.cpp
  tests/PixelDiffTests.cpp
  tests/ControlUiQueryTests.cpp
  tests/QaFlowRegressionTests.cpp
  tests/QaFlowRegressionUxTests.cpp
  tests/KeybindingReachabilityTests.cpp
  tests/TypeNavigationTests.cpp
  tests/EditorNavigationHistoryTests.cpp
  tests/EditorSplitTreeTests.cpp
  tests/TerminalPaneLayoutTests.cpp
  tests/GlyphPrimitivesTests.cpp
  tests/EmptyStateRowTests.cpp
  tests/ProblemsGroupingTests.cpp
  tests/ToolbarLayoutTests.cpp
  tests/NotesServiceTests.cpp
  tests/NoteReminderServiceTests.cpp
  tests/NotesScopeAllocationTests.cpp
  tests/TerminalRowSpaceAllocationTests.cpp
  tests/SidebarRailTests.cpp
  tests/NotesSaveTests.cpp
  tests/NotesFilterFieldTests.cpp
  tests/NotesPlaceActionsTests.cpp
  tests/NoteRemindersShellTests.cpp
  tests/NotesSyncProblemsTests.cpp
  tests/NotesSyncShellTests.cpp
  tests/SidebarDoubleClickTests.cpp
  tests/SidebarRailPlacesTests.cpp
  tests/SidebarCutLabelTooltipTests.cpp
  tests/NotesPlaceEmptyTests.cpp
  tests/NotesPlaceWatchTests.cpp
  tests/NotesControlTests.cpp
  tests/ComponentGalleryTests.cpp
  tests/MergeStaleBannerTests.cpp
  tests/RecentsServiceTests.cpp
  tests/GitServiceTests.cpp
  tests/GitRepositoryServiceTests.cpp
  tests/CommitWorkflowTests.cpp
  tests/GitSidebarCommandCenterTests.cpp
  tests/WorkspaceLspClientTests.cpp
  tests/LspFileWatchTests.cpp
  tests/LspOpenDocumentsTests.cpp
  tests/LspProtocolTests.cpp
  tests/LspResourceOpsTests.cpp
  tests/LspPositionEncodingTests.cpp
  tests/LspRealServerE2ETests.cpp
  tests/DapRealAdapterE2ETests.cpp
  tests/WorkspaceDapClientTests.cpp
  tests/DapProtocolTests.cpp
  tests/DebugServiceTests.cpp
  tests/MergeModelTests.cpp
  tests/SurfaceTokenWindowTests.cpp
  tests/MergeConflictResolutionTests.cpp
  tests/GitMergeConflictFixtures.cpp
  tests/ReviewTabPlanTests.cpp
  tests/RoamingSessionTests.cpp
  tests/WorktreePickTests.cpp
  tests/ReviewSessionTests.cpp
  tests/ReviewControlsTests.cpp
  tests/ExternalRepoChangeTests.cpp
  tests/ProjectChangeRedrawTests.cpp
  tests/ScopedRenderClipTests.cpp
  tests/MainThreadMailboxTests.cpp
  tests/RenderViewModelBuilderTests.cpp
  tests/DerivedDamageTests.cpp
  tests/TerminalRowPaintTests.cpp
  tests/ThemeTests.cpp
  tests/TestMain.cpp
  tests/TestRunner.cpp
  tests/TestRunnerCli.cpp
  tests/TestSupportSdl.cpp
  tests/TestSupport.cpp
  tests/support/TestPaths.cpp
  tests/ActionHandlerTests.cpp
  tests/AssistServiceTests.cpp
  tests/PendingRequestTableTests.cpp
  tests/parity/LoopbackLocality.cpp
  tests/parity/ParityHarness.cpp
  tests/parity/ParityTests.cpp
  tests/RemoteHostServiceTests.cpp
  tests/RemoteTerminalRestoreTests.cpp
  tests/HostPaneRevivalTests.cpp
  tests/RemoteHostViewTests.cpp
  tests/PluginHostTests.cpp
  tests/LuaBudgetedPatternsTests.cpp
  tests/PluginPureHelperTests.cpp
  tests/PluginSurfaceCoverageTests.cpp
  tests/SurfaceTextureCacheTests.cpp
  tests/WorkspaceShellFormatJsonTests.cpp
  tests/SaveDataIntegrityTests.cpp
  tests/CrashSafetyFlushScheduleTests.cpp
  tests/ArchitectureInvariantsTests.cpp
  tests/architecture/ArchitectureFileScanner.cpp
  tests/architecture/ArchitectureRuleFixtures.cpp
  tests/architecture/InputHandlerRuleFixtures.cpp
  tests/architecture/UiTextRuleFixtures.cpp
  tests/architecture/DesignSystemArchitectureRules.cpp
  tests/architecture/RemoteRuleFixtures.cpp
  tests/architecture/NotificationRuleFixtures.cpp
  tests/architecture/ActionRuleFixtures.cpp
  tests/architecture/NotesRuleFixtures.cpp
  tests/architecture/CodeLineRuleFixtures.cpp
  tests/architecture/MarkdownRuleFixtures.cpp
  tests/architecture/ArchitectureRuleHelpers.cpp
  tests/architecture/SourcePattern.cpp
  tests/architecture/WorkspaceArchitectureRules.cpp
  tests/architecture/WorkspaceShellArchitectureRules.cpp
  tests/architecture/WorkspaceCoordinatorArchitectureRules.cpp
  tests/architecture/WorkspaceServiceArchitectureRules.cpp
  tests/architecture/WorkspaceViewModelArchitectureRules.cpp
  tests/architecture/DerivedDamageArchitectureRules.cpp
  tests/architecture/PreparedSnapshotArchitectureRules.cpp
  tests/architecture/WorkspaceFileSizeArchitectureRules.cpp
  tests/architecture/PluginArchitectureRules.cpp
  tests/architecture/KernelArchitectureRules.cpp
  tests/architecture/RemoteArchitectureRules.cpp
  tests/architecture/TerminalArchitectureRules.cpp
  tests/architecture/LanguageHazardArchitectureRules.cpp
  tests/architecture/InputGeometryArchitectureRules.cpp
  tests/architecture/CommentArchitectureRules.cpp
  tests/architecture/PerfArchitectureRules.cpp
  tests/BackgroundTaskCounterTests.cpp
  tests/FileWriteGateTests.cpp
  tests/SaveFormatterPipelineTests.cpp
  tests/ProcessLauncherTests.cpp
  tests/PersistedRecordDumpTests.cpp
  tests/PersistedStateRecordTests.cpp
  tests/UnreadRecordTests.cpp
  tests/DebugPaneTests.cpp
  tests/DebugPaneRenderTests.cpp
  tests/WorkspaceShellRenderMenusTests.cpp
  tests/WorkspaceShellRenderPromptsTests.cpp
  tests/EditorHoverTargetTests.cpp
  tests/EditorBracketJumpTests.cpp
  tests/SmartSelectTests.cpp
  tests/EditorDiagnosticNavigationTests.cpp
  tests/EditorUndoRedoWiringTests.cpp
  tests/EditorCopySurfacePriorityTests.cpp
  tests/EditorPasteBehaviorTests.cpp
  tests/EditorCompareSourceTests.cpp
  tests/EditorGoToLineTests.cpp
  tests/TabStripServiceTests.cpp
  tests/TextDragDropTests.cpp
  tests/SelectionGranularityTests.cpp
  tests/SelectionGranularityPropertyTests.cpp
  tests/MergeWrapRowsTests.cpp
  tests/AsyncFileOpenTests.cpp
  tests/DiffWrapLayoutTests.cpp
  tests/ImeCompositionTests.cpp
  tests/EditorGroupStateTests.cpp
  tests/RowDecorationBuilderTests.cpp
  tests/LineRegexSearchTests.cpp
  tests/RuntimeSyntaxSkipTests.cpp
  tests/LineIndentScanTests.cpp
  tests/PersistedRecordWriteQueueTests.cpp
  tests/SyntaxDefinitionLoaderTests.cpp
  tests/TextRendererTests.cpp
  tests/LineBlobTests.cpp
  tests/TextViewportTests.cpp
  tests/TextLayoutTests.cpp
  tests/PieceTreeTests.cpp
  tests/ReloadLineMapTests.cpp
  tests/EditorEssentialsTests.cpp
  tests/EditorWordMotionTests.cpp
  tests/TextViewportMultiCaretReferenceTests.cpp
  tests/EditorRenderViewModelAllocationTests.cpp
  tests/PluginPresentationAllocationTests.cpp
  tests/PluginPathContainmentTests.cpp
  tests/EditorSnippetTests.cpp
  tests/FoldingModelTests.cpp
  tests/EditorFoldingTests.cpp
  tests/EditorEdgeCaseTests.cpp
  tests/MultiCaretRemapTests.cpp
  tests/EditorWrapNavigationPropertyTests.cpp
  tests/EditorWrapInvarianceTests.cpp
  tests/EditorMultiCaretTests.cpp
  tests/EditorMultiCaretMotionTests.cpp
  tests/CommandLabelConsistencyTests.cpp
  tests/MenuAcceleratorConsistencyTests.cpp
  tests/WorkspaceMenuRegistryTests.cpp
  tests/SettingsStoreTests.cpp
  tests/WorkspaceTestControllerTests.cpp
  tests/WorkspaceSettingsRegistryTests.cpp
  tests/ShortcutsViewServiceTests.cpp
  tests/WorkspaceShellChromeTests.cpp
  tests/WorkspaceShellEditorBlameTests.cpp
  tests/WorkspaceShellPluginTests.cpp
  tests/WorkspaceShellPromptTests.cpp
  tests/WorkspaceShellCompareTests.cpp
  tests/TerminalAttentionTests.cpp
  tests/WorkspaceFileDropTests.cpp
  tests/ColumnSelectionTests.cpp
  tests/WorkspaceShellRenderSurfaceTests.cpp
  tests/WorkspaceShellCursorTests.cpp
  tests/WorkspaceShellProjectTests.cpp
  tests/WorkspaceShellSearchTests.cpp
  tests/WorkspaceShellSessionTests.cpp
  tests/WorkspaceShellSourceControlTests.cpp
  tests/NotificationServiceTests.cpp
  tests/MarkdownRunsTests.cpp
  tests/MarkdownBlocksTests.cpp
  tests/MarkdownLayoutTests.cpp
  tests/MarkdownLinkTests.cpp
  tests/MarkdownViewTests.cpp
  tests/HoverPresentationTests.cpp
  tests/PickerLayoutTests.cpp
  tests/PopupFrameTests.cpp
  tests/QuickOpenPrefixTests.cpp
  tests/PickerRowsTests.cpp
  tests/WorkspaceStatusBarTests.cpp
  tests/WorkspaceShellSharedCoreTests.cpp
  tests/WorkspaceShellSharedLayoutTests.cpp
  tests/SearchDifferentialTests.cpp
  tests/WorkspaceShellSharedSearchTests.cpp
  tests/WorkspaceShellSharedTerminalTests.cpp
  tests/WorkspaceShellTerminalTests.cpp
  tests/WorkspaceShellAgentsTests.cpp
  tests/ContributionRegistryTests.cpp
  tests/Phase4Tests.cpp
  tests/Phase5Tests.cpp
  tests/SingleLineEditorTests.cpp
  tests/SingleLineEditorParityTests.cpp
  tests/WheelAccumulatorTests.cpp
  tests/TabStripAnimationTests.cpp
  tests/AllocationCounterTests.cpp
  tests/PerfBaselineTests.cpp
  tests/PerfHarnessIsolationTests.cpp
  tests/ScenarioProcessIsolationTests.cpp
  tests/perf/AllocationCounter.cpp
  tests/perf/Baseline.cpp
  tests/perf/PerfHarnessIsolation.cpp
  tests/perf/ScenarioAggregateWire.cpp
)

if(NOT MICROIDE_SDL3_TTF_TARGET STREQUAL "")
  target_sources(microide_tests PRIVATE
    src/render/SdlTtfTextBackend.cpp
    src/render/AsciiGlyphAtlas.cpp
    src/render/GlyphClusterAtlas.cpp)
  target_compile_definitions(microide_tests PRIVATE MICROIDE_HAS_SDL3_TTF=1)
  target_link_libraries(microide_tests PRIVATE ${MICROIDE_SDL3_TTF_TARGET})
  if(NOT MICROIDE_FONTCONFIG_TARGET STREQUAL "")
    target_compile_definitions(microide_tests PRIVATE MICROIDE_HAS_FONTCONFIG=1)
    target_link_libraries(microide_tests PRIVATE ${MICROIDE_FONTCONFIG_TARGET})
  endif()
endif()

target_include_directories(microide_tests PRIVATE src tests)
target_include_directories(microide_tests SYSTEM PRIVATE third_party/stb)
target_link_libraries(microide_tests PRIVATE ${MICROIDE_SDL3_TARGET} ${MICROIDE_KERNEL_LIBS})
if(TARGET microide_runtime_assets)
  add_dependencies(microide_tests microide_runtime_assets)
endif()
if(NOT MICROIDE_LUA_TARGET STREQUAL "")
  target_link_libraries(microide_tests PRIVATE ${MICROIDE_LUA_TARGET})
endif()

target_compile_definitions(microide_tests PRIVATE
  MICROIDE_TESTING=1
  MICROIDE_HAS_LUA_PLUGINS=$<BOOL:${MICROIDE_ENABLE_LUA_PLUGINS}>
  MICROIDE_PERF_HARNESS_BUILD=$<BOOL:${MICROIDE_PERF_HARNESS_BUILD}>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_tests PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_tests PRIVATE -Werror)
  endif()
endif()

# The suite is one long serial process; the only way to use more than one core
# (which dominates sanitizer wall-clock) is to split it into N shard processes
# that `ctest -jN` runs concurrently. Each shard runs a deterministic round-robin
# slice of the selected tests (see tests/TestMain.cpp). More shards than cores
# improves load balancing when a few tests are much slower than the rest.
# Override with -DMICROIDE_CTEST_SHARDS=N (1 = a single `microide_tests`).
# 48 and not 24: under TSan the longest of 24 took 136 s of a 210 s run whose work
# fills 172 s of the cores. An empty shard costs 0.5 s there, 0.02 s in a plain
# build, and ctest starts the ones that took longest the last time first.
set(MICROIDE_CTEST_SHARDS "48" CACHE STRING
    "Number of parallel shards each test suite is split into for ctest")
if(MICROIDE_CTEST_SHARDS GREATER 1)
  math(EXPR _microide_last_shard "${MICROIDE_CTEST_SHARDS} - 1")
  foreach(_microide_shard RANGE ${_microide_last_shard})
    add_test(NAME microide_tests_shard_${_microide_shard}
             COMMAND microide_tests --shard-index=${_microide_shard}
                     --shard-count=${MICROIDE_CTEST_SHARDS})
  endforeach()
else()
  add_test(NAME microide_tests COMMAND microide_tests)
endif()

# The kernel's own test binary (TD-2026-09-22-303): the tests of everything in
# microide_kernel, linked against microide_kernel and pcre2 ONLY — the same link
# unit the remote server is built from. A test here that names an SDL type without
# including SDL fails to compile, and the missing shell objects
# mean one that calls into the shell fails to link; either way the fix is to move
# the test to microide_tests, never to add the dependency. Sharded exactly like
# microide_tests (same runner, tests/TestRunner.cpp) and registered under the
# same `*_tests_shard_*` naming so `ctest -R tests_shard` selects both suites.
add_executable(microide_kernel_tests
  $<TARGET_OBJECTS:microide_kernel>
  tests/KernelTestMain.cpp
  tests/TerminalWordSelectionTests.cpp
  tests/TerminalRowPlanTests.cpp
  tests/TerminalKeyEncodingTests.cpp
  tests/TerminalRowSpaceTests.cpp
  tests/RemoteFrameTests.cpp
  tests/RemoteManifestTests.cpp
  tests/WorkspaceTreeTests.cpp
  tests/RemoteWorkspaceTests.cpp
  tests/TreeFilesTests.cpp
  tests/FileVersionHistoryTests.cpp
  tests/MirrorStoreTests.cpp
  tests/HostRemovalsTests.cpp
  tests/ServerResourceLimitTests.cpp
  tests/MirrorPullScheduleTests.cpp
  tests/MirrorReconcileTests.cpp
  tests/RecentlyDeletedTests.cpp
  tests/MirrorSyncEngineTests.cpp
  tests/NotesHubTests.cpp
  tests/NotesSyncLinkTests.cpp
  tests/NotesSyncPolicyTests.cpp
  tests/NoteChangesTests.cpp
  tests/NotesSyncTests.cpp
  tests/MirrorSyncMatrixTests.cpp
  tests/MirrorFaultMatrixTests.cpp
  tests/LocalWriteFaultMatrixTests.cpp
  tests/RemoteProjectTests.cpp
  tests/ProjectIdTests.cpp
  src/server/GitStatusSampler.cpp
  src/server/HostActivity.cpp
  src/server/ListenerOwners.cpp
  src/server/ListeningPorts.cpp
  src/server/ProcessActivity.cpp
  src/server/ProcessTable.cpp
  src/server/TerminalTable.cpp
  src/server/WorkspaceTree.cpp
  src/server/WorkspaceWatch.cpp
  tests/RemoteFrameTransportTests.cpp
  tests/RemotePeerTests.cpp
  tests/RemotePortBaselineTests.cpp
  tests/RemoteServerTests.cpp
  tests/MobileProfileTests.cpp
  tests/RemoteBackgroundScopeTests.cpp
  tests/RemoteProcessTests.cpp
  tests/RemoteHostActivityTests.cpp
  tests/RemoteHostSessionTests.cpp
  tests/RemoteStreamLinkTests.cpp
  tests/RemoteTerminalTests.cpp
  tests/RemoteLauncherTests.cpp
  tests/TestRunner.cpp
  tests/TestRunnerCli.cpp
  tests/TestSupport.cpp
  tests/support/TestPaths.cpp
  tests/AsyncBufferWorkTests.cpp
  tests/CommandLineTests.cpp
  tests/CompareModelPropertyTests.cpp
  tests/CompareModelTests.cpp
  tests/StructuralDiffTests.cpp
  tests/CompileCommandsLocatorTests.cpp
  tests/ControlSocketServerTests.cpp
  tests/DirectoryTreeTests.cpp
  tests/EditBatchOrderTests.cpp
  tests/EditorConfigTests.cpp
  tests/FileFinderTests.cpp
  tests/NotesLibraryTests.cpp
  tests/NoteRemindersTests.cpp
  tests/WallClockAlarmTests.cpp
  tests/FileIndexTests.cpp
  tests/FileIndexWatcherContractTests.cpp
  tests/FileIndexWatcherTests.cpp
  tests/OpenFileWatcherTests.cpp
  tests/BackgroundGatherServiceTests.cpp
  tests/FileReadServiceTests.cpp
  tests/FileWriteServiceTests.cpp
  tests/FileTreeOpsTests.cpp
  tests/DirectoryWalkTests.cpp
  tests/FilesystemTests.cpp
  tests/FlatDedupSetTests.cpp
  tests/LargeBlockPoolTests.cpp
  tests/GenerationTests.cpp
  tests/GitBlameServiceTests.cpp
  tests/GitBranchOperationsTests.cpp
  tests/GitPorcelainDifferentialTests.cpp
  tests/GitRepositoryStateTests.cpp
  tests/GlobMatchTests.cpp
  tests/IgnoreMatcherTests.cpp
  tests/InlineVectorTests.cpp
  tests/JsonFormatTests.cpp
  tests/JsonValueTests.cpp
  tests/LineEditSpanTests.cpp
  tests/MergeModelPropertyTests.cpp
  tests/ParseTests.cpp
  tests/RevisionTests.cpp
  tests/PersistedRecordIoTests.cpp
  tests/PersistedRecordLogTests.cpp
  tests/Phase3Tests.cpp
  tests/PluginThreadTests.cpp
  tests/ProjectBackgroundExecutorTests.cpp
  tests/ProjectChangeTests.cpp
  tests/ProjectFileScannerTests.cpp
  tests/ProjectSearchServiceTests.cpp
  tests/ProjectTraversalFilterTests.cpp
  tests/RegexUtilTests.cpp
  tests/RuntimePathsTests.cpp
  tests/SerialWorkQueueTests.cpp
  tests/ContentHashTests.cpp
  tests/ZstdTests.cpp
  tests/Sha256Tests.cpp
  tests/MemoTests.cpp
  tests/SmallVectorTests.cpp
  tests/StringUtilTests.cpp
  tests/SubprocessTests.cpp
  tests/TaskExecutorTests.cpp
  tests/TerminalBackendTests.cpp
  tests/TerminalInvariantSweepTests.cpp
  tests/TerminalLifecycleStressTests.cpp
  tests/TerminalSearchTests.cpp
  tests/TerminalHoverAffordanceTests.cpp
  tests/TerminalHostTests.cpp
  tests/ProgramStatusTests.cpp
  tests/TerminalSessionTests.cpp
  tests/TestRunnerCliTests.cpp
  tests/TestSupportTests.cpp
  tests/TextFileIOTests.cpp
  tests/WakePipeTests.cpp
  tests/WindowPresentationTests.cpp
  tests/AppDirectoriesTests.cpp
  tests/MobileHostsTests.cpp
  tests/MobileKeyFilesTests.cpp
  $<TARGET_OBJECTS:microide_mobile_core>
)
target_include_directories(microide_kernel_tests PRIVATE src tests)
target_link_libraries(microide_kernel_tests PRIVATE ${MICROIDE_KERNEL_LIBS})
target_compile_definitions(microide_kernel_tests PRIVATE
  MICROIDE_TESTING=1
)
# The daemon tests and the parity suite's server locality drive the real binary,
# so it must be current when they run.
add_dependencies(microide_kernel_tests microide-server)
add_dependencies(microide_tests microide-server)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_kernel_tests PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_kernel_tests PRIVATE -Werror)
  endif()
endif()
if(MICROIDE_CTEST_SHARDS GREATER 1)
  foreach(_microide_shard RANGE ${_microide_last_shard})
    add_test(NAME microide_kernel_tests_shard_${_microide_shard}
             COMMAND microide_kernel_tests --shard-index=${_microide_shard}
                     --shard-count=${MICROIDE_CTEST_SHARDS})
  endforeach()
else()
  add_test(NAME microide_kernel_tests COMMAND microide_kernel_tests)
endif()

# The perf-drift reporter decides which measurements count as a failure, and it
# had been reporting metrics the harness deliberately does not enforce as red
# GATE FAILURES — ten of them on a run whose own verdict was PASS. Registered in
# the DEFAULT lane, not under MICROIDE_PERF_HARNESS_BUILD: it is pure Python with
# no build dependency, and the perf lane is off by default, so gating it there
# would be gating it nowhere.
add_test(NAME microide_perf_drift_selftest
         COMMAND python3 tools/perf-drift.py --selftest
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME microide_functions_do_not_grow
         COMMAND python3 tools/function-size-check.py
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
if(CMAKE_GENERATOR MATCHES "Ninja")
  add_test(NAME microide_compiles_are_shared
           COMMAND python3 tools/shared-compile-check.py ${CMAKE_BINARY_DIR}
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endif()
add_test(NAME microide_compiles_are_shared_selftest
         COMMAND python3 tools/shared-compile-check.py --selftest
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME microide_no_new_clones
         COMMAND python3 tools/clone-scan.py
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME microide_no_new_duplicate_constants
         COMMAND python3 tools/duplicate-constant-scan.py
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME microide_no_new_fixed_waits
         COMMAND python3 tools/fixed-wait-check.py
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
foreach(_microide_tool compiler-check failure-summary fixed-wait-check with-place)
  add_test(NAME microide_${_microide_tool}_selftest
           COMMAND python3 tools/${_microide_tool}.py --selftest
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endforeach()
add_test(NAME microide_negative_controls_apply
         COMMAND python3 tools/check-negative-controls.py
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

if(MICROIDE_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "MICROIDE_FUZZ requires clang/clang++ with libFuzzer support.")
  endif()

  function(microide_configure_fuzz_target target_name)
    # Give every fuzz target the tracer and counters unconditionally. Fuzz
    # targets list their sources by hand and no default build flow compiles
    # them, so instrumenting a file they happen to include used to break their
    # link silently, days later. Duplicates here are deduplicated by CMake.
    target_sources(${target_name} PRIVATE ${MICROIDE_INSTRUMENTATION_SOURCES})
    target_include_directories(${target_name} PRIVATE src tests)
    target_link_libraries(${target_name} PRIVATE SDL3::Headers)
    target_compile_options(${target_name} PRIVATE
      -fsanitize=fuzzer,address
      -fno-omit-frame-pointer
    )
    target_link_options(${target_name} PRIVATE
      -fsanitize=fuzzer,address
    )
  endfunction()

  add_executable(PersistedRecordReaderFuzz
    src/persistence/PersistedRecord.cpp
    src/persistence/PersistedRecordReader.cpp
    src/persistence/PersistedRecordWriter.cpp
    src/util/DurableFile.cpp
    src/util/StringUtil.cpp
    src/util/TextFileIO.cpp
    tests/fuzz/PersistedRecordReaderFuzz.cpp
  )
  microide_configure_fuzz_target(PersistedRecordReaderFuzz)

  add_executable(PersistedRecordLogFuzz
    src/persistence/PersistedRecord.cpp
    src/persistence/PersistedRecordLog.cpp
    src/util/DurableFile.cpp
    src/util/StringUtil.cpp
    tests/fuzz/PersistedRecordLogFuzz.cpp
  )
  microide_configure_fuzz_target(PersistedRecordLogFuzz)

  add_executable(DebugStateRecordFuzz
    src/persistence/PersistedRecord.cpp
    # WorkspacePersistenceBinaryInternal.h's AppendRecord logs a record it could
    # not encode (util::Log).
    src/util/Log.cpp
    src/workspace/persistence/WorkspacePersistenceBinaryFormatDebug.cpp
    tests/fuzz/DebugStateRecordFuzz.cpp
  )
  microide_configure_fuzz_target(DebugStateRecordFuzz)

  add_executable(HostsRecordFuzz
    src/mobile/HostsRecord.cpp
    src/persistence/PersistedRecord.cpp
    tests/fuzz/HostsRecordFuzz.cpp
  )
  microide_configure_fuzz_target(HostsRecordFuzz)

  add_executable(ProjectSessionRecordFuzz
    # The session record's buffer is an editor::DocumentSnapshot (TD-2026-11-02-429).
    src/editor/DocumentSnapshot.cpp
    src/persistence/PersistedRecord.cpp
    src/util/Log.cpp  # AppendRecord's encode-failure line
    src/workspace/persistence/SettingsStore.cpp
    src/workspace/persistence/WorkspacePersistenceBinaryFormat.cpp
    src/workspace/persistence/WorkspacePersistenceBinaryFormatSessions.cpp
    tests/fuzz/ProjectSessionRecordFuzz.cpp
  )
  microide_configure_fuzz_target(ProjectSessionRecordFuzz)

  add_executable(PieceTreeEquivalenceFuzz
    src/editor/DocumentSnapshot.cpp
    src/editor/PieceTree.cpp
    tests/fuzz/PieceTreeEquivalenceFuzz.cpp
  )
  microide_configure_fuzz_target(PieceTreeEquivalenceFuzz)

  # Multi-view TextViewport edits, undo and redo (safety-plan W8): every view's
  # derived caches stay true, and undo/redo walk back to the loaded and the
  # edited text. The editor sources are listed so libFuzzer instruments them;
  # the util sources they call into come after them.
  add_executable(ViewportEditSequenceFuzz
    src/editor/BracketScanner.cpp
    src/editor/ColumnSelection.cpp
    src/editor/DocumentSnapshot.cpp
    src/editor/FoldingModel.cpp
    src/editor/IndentDetect.cpp
    src/editor/LineIndentScan.cpp
    src/editor/PieceTree.cpp
    src/editor/SaveNormalization.cpp
    src/editor/SyntaxHighlighter.cpp
    src/editor/TextBuffer.cpp
    src/editor/TextLayout.cpp
    src/editor/TextLayoutCache.cpp
    src/editor/TextViewport.cpp
    src/editor/TextViewportEditEngine.cpp
    src/editor/TextViewportFileIO.cpp
    src/editor/TextViewportHighlightCache.cpp
    src/editor/TextViewportLanguageBehavior.cpp
    src/editor/TextViewportMultiCaret.cpp
    src/editor/TextViewportUndoHistory.cpp
    src/editor/TextViewportViewState.cpp
    src/editor/LineRegexSearch.cpp
    src/editor/RuntimeSyntaxRegistry.cpp
    src/editor/SmartSelect.cpp
    src/editor/WordBoundary.cpp
    src/project/WriteExpectation.cpp
    src/util/ContentHash.cpp
    src/util/DurableFile.cpp
    src/util/Log.cpp
    src/util/Sha256.cpp
    src/util/StringUtil.cpp
    src/util/TextFileIO.cpp
    tests/fuzz/ViewportEditSequenceFuzz.cpp
    $<TARGET_OBJECTS:microide_runtime_syntax_generated>
    $<TARGET_OBJECTS:microide_builtin_themes>
  )
  target_link_libraries(ViewportEditSequenceFuzz PRIVATE ${MICROIDE_KERNEL_LIBS})
  microide_configure_fuzz_target(ViewportEditSequenceFuzz)

  # The Markdown reading view's block and inline passes read any Markdown file in a
  # project, and a hover's server response: both are untrusted text.
  add_executable(MarkdownBlocksFuzz
    src/workspace/markdown/MarkdownBlocks.cpp
    src/workspace/markdown/MarkdownLayout.cpp
    src/workspace/markdown/MarkdownRuns.cpp
    src/workspace/markdown/MarkdownSyntax.cpp
    src/editor/SyntaxHighlighter.cpp
    src/editor/LineRegexSearch.cpp
    src/editor/RuntimeSyntaxRegistry.cpp
    src/util/Log.cpp
    src/util/StringUtil.cpp
    tests/fuzz/MarkdownBlocksFuzz.cpp
    $<TARGET_OBJECTS:microide_runtime_syntax_generated>
    $<TARGET_OBJECTS:microide_builtin_themes>
  )
  target_link_libraries(MarkdownBlocksFuzz PRIVATE ${MICROIDE_KERNEL_LIBS})
  microide_configure_fuzz_target(MarkdownBlocksFuzz)

  add_executable(SearchRegexFuzz
    # RegexUtil.h's empty-match advance steps whole UTF-8 characters, so it needs
    # StringUtil's NextUtf8Boundary. Fuzz targets list explicit sources rather than
    # linking microide_core, so a new header dependency has to be added here or the
    # target fails to link — and nothing in the default build flow builds it.
    src/util/StringUtil.cpp
    tests/fuzz/SearchRegexFuzz.cpp
  )
  target_link_libraries(SearchRegexFuzz PRIVATE ${MICROIDE_KERNEL_LIBS})
  microide_configure_fuzz_target(SearchRegexFuzz)

  # `git status --porcelain=v2 -z`: NUL record splitting where a rename's origPath
  # is the FOLLOWING record, fixed-field token walks that must stop on a truncated
  # record, and the `<sub>` / `# branch.ab` reads. The capture ceiling means real
  # git output IS truncated at an arbitrary byte on a large repository.
  add_executable(GitPorcelainV2ParserFuzz
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    src/project/GitPorcelainParser.cpp
    src/project/GitPorcelainV2Parser.cpp
    src/project/GitRepositoryState.cpp
    src/project/GitCommandUtil.cpp
    src/project/GitMetadataSource.cpp
    src/util/TextFileIO.cpp
    src/util/DurableFile.cpp
    src/platform/ProcessLauncher.cpp
    src/platform/AsyncSubprocess.cpp
    src/platform/Subprocess.cpp
    src/util/Log.cpp
    src/platform/AppDirectories.cpp
    src/platform/SubprocessSandbox.cpp
    tests/fuzz/GitPorcelainV2ParserFuzz.cpp
  )
  microide_configure_fuzz_target(GitPorcelainV2ParserFuzz)

  # The remote server's frame decoder: the bytes it reads come from a peer across
  # ssh (or a local pipe), so it is a hostile-input surface by design (§ 6.9).
  add_executable(RemoteFrameDecoderFuzz
    src/project/remote/RemoteFrame.cpp
    tests/fuzz/RemoteFrameDecoderFuzz.cpp
  )
  microide_configure_fuzz_target(RemoteFrameDecoderFuzz)

  # The manifest row decoder: every path it yields names a file under the mirror.
  add_executable(RemoteManifestDecodeFuzz
    src/project/remote/RemoteManifest.cpp
    src/util/ContentHash.cpp
    tests/fuzz/RemoteManifestDecodeFuzz.cpp
  )
  target_link_libraries(RemoteManifestDecodeFuzz PRIVATE microide_blake3)
  microide_configure_fuzz_target(RemoteManifestDecodeFuzz)

  # The hello decoders: a request comes from any client of the server, a reply
  # (the notes root's path, machine id and layout) from the host.
  add_executable(RemoteHelloDecodeFuzz
    src/project/remote/RemoteProtocol.cpp
    src/util/JsonValue.cpp
    src/util/Parse.cpp
    src/util/ContentHash.cpp
    src/util/StringUtil.cpp
    tests/fuzz/RemoteHelloDecodeFuzz.cpp
  )
  target_link_libraries(RemoteHelloDecodeFuzz PRIVATE microide_blake3)
  microide_configure_fuzz_target(RemoteHelloDecodeFuzz)

  # A search's request comes from any client of the server, its results from the
  # host: every result names a file under the project, its match inside its preview.
  add_executable(RemoteSearchWireFuzz
    src/project/remote/RemoteSearchWire.cpp
    src/util/JsonValue.cpp
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    tests/fuzz/RemoteSearchWireFuzz.cpp
  )
  microide_configure_fuzz_target(RemoteSearchWireFuzz)

  # The notes link's record of its hub, read from the notes folder at every link.
  add_executable(NotesHubRecordFuzz
    src/project/remote/NotesHubRecord.cpp
    tests/fuzz/NotesHubRecordFuzz.cpp
  )
  microide_configure_fuzz_target(NotesHubRecordFuzz)

  # The host terminal's frame, scrollback-page and input decoders: a frame comes
  # from the host's server and an input batch from the client.
  add_executable(TerminalHostWireFuzz
    src/terminal/TerminalHostWire.cpp
    src/terminal/ProgramStatus.cpp
    src/terminal/TerminalBase64.cpp
    src/util/Parse.cpp
    ${MICROIDE_INSTRUMENTATION_SOURCES}
    tests/fuzz/TerminalHostWireFuzz.cpp
  )
  microide_configure_fuzz_target(TerminalHostWireFuzz)

  # `.editorconfig` comes out of the OPENED REPOSITORY, so its bytes are supplied
  # by whoever wrote the checkout — the same trust level as `.gitignore`. The
  # parser is hand-rolled: section headers, brace expansion, key=value, an
  # unknown-property rule, a byte cap and a section cap.
  add_executable(EditorConfigParseFuzz
    src/project/EditorConfig.cpp
    src/project/GlobMatch.cpp
    src/util/Parse.cpp
    src/util/PerformanceCounters.cpp
    src/util/PerformanceTrace.cpp
    src/util/StringUtil.cpp
    src/util/DurableFile.cpp
    src/util/TextFileIO.cpp
    src/util/TraceChannel.cpp
    tests/fuzz/EditorConfigParseFuzz.cpp
  )
  microide_configure_fuzz_target(EditorConfigParseFuzz)

  # A .theme file is the user's own, but it is often copied from elsewhere, and
  # the parser is hand-rolled: a header, key and colour lines, refusal reasons
  # that quote the offending text.
  add_executable(ThemeFileParseFuzz
    src/util/ColorMath.cpp
    src/render/ThemeFile.cpp
    src/util/StringUtil.cpp
    tests/fuzz/ThemeFileParseFuzz.cpp
  )
  target_link_libraries(ThemeFileParseFuzz PRIVATE ${MICROIDE_KERNEL_LIBS})
  microide_configure_fuzz_target(ThemeFileParseFuzz)

  # The notes attachment scanner reads every note of a scope when one is
  # deleted; what it returns is trashed, so it must only ever name a flat
  # attachments/<name>, and must read back every link the formatter writes.
  add_executable(NotesAttachmentLinksFuzz
    src/platform/AppDirectories.cpp
    src/platform/FsOps.cpp
    src/platform/Trash.cpp
    src/project/NotesLibrary.cpp
    src/util/ContentHash.cpp
    src/util/DurableFile.cpp
    src/util/StringUtil.cpp
    src/util/TextFileIO.cpp
    tests/fuzz/NotesAttachmentLinksFuzz.cpp
  )
  microide_configure_fuzz_target(NotesAttachmentLinksFuzz)
  target_link_libraries(NotesAttachmentLinksFuzz PRIVATE microide_blake3)

  add_executable(NoteRemindersFuzz
    src/persistence/PersistedRecord.cpp
    src/platform/AppDirectories.cpp
    src/platform/FsOps.cpp
    src/platform/Trash.cpp
    src/project/NoteReminders.cpp
    src/project/NoteReminderFiles.cpp
    src/project/NotesLibrary.cpp
    src/util/ContentHash.cpp
    src/util/DurableFile.cpp
    src/util/TextFileIO.cpp
    src/util/Log.cpp
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    tests/fuzz/NoteRemindersFuzz.cpp
  )
  microide_configure_fuzz_target(NoteRemindersFuzz)
  target_link_libraries(NoteRemindersFuzz PRIVATE microide_blake3)

  add_executable(GitBlameParserFuzz
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    src/project/GitBlameParser.cpp
    tests/fuzz/GitBlameParserFuzz.cpp
  )
  microide_configure_fuzz_target(GitBlameParserFuzz)

  # The JSON parser behind every control-channel sink (--control-spec, socket
  # requests, instance descriptors) and DAP/LSP decoding. Exercises the recursion
  # depth guard against deeply nested payloads.
  add_executable(JsonValueParseFuzz
    src/util/JsonValue.cpp
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    tests/fuzz/JsonValueParseFuzz.cpp
  )
  microide_configure_fuzz_target(JsonValueParseFuzz)

  # The Content-Length codec both stdio clients (LSP and DAP) run every server
  # byte through. The peer is an external subprocess, so this is the editor's most
  # directly hostile input surface, and a desync here silently corrupts every
  # later frame rather than failing loudly.
  add_executable(JsonRpcMessageFramingFuzz
    src/util/JsonValue.cpp
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    src/workspace/JsonRpcMessageFraming.cpp
    src/workspace/lsp/LspClientTrace.cpp
    tests/fuzz/JsonRpcMessageFramingFuzz.cpp
  )
  microide_configure_fuzz_target(JsonRpcMessageFramingFuzz)

  # The structural diff end to end: lexer (raw strings, here-documents), the
  # lexical-state scan that seeds each hunk, the match and its sliders, and the
  # model build (TD-2026-11-11-441/442).
  add_executable(StructuralDiffFuzz
    src/compare/CompareModel.cpp
    src/compare/DiffSyntax.cpp
    src/compare/HunkRefinement.cpp
    src/compare/StructuralDiff.cpp
    src/compare/StructuralSearch.cpp
    src/compare/StructuralSliders.cpp
  src/compare/CompareMoves.cpp
    src/util/StringUtil.cpp
    tests/fuzz/StructuralDiffFuzz.cpp
  )
  target_link_libraries(StructuralDiffFuzz PRIVATE ${MICROIDE_KERNEL_LIBS})
  microide_configure_fuzz_target(StructuralDiffFuzz)

  add_executable(ProgramStatusParseFuzz
    src/terminal/ProgramStatus.cpp
    src/terminal/TerminalBase64.cpp
    src/util/Parse.cpp
    ${MICROIDE_INSTRUMENTATION_SOURCES}
    tests/fuzz/ProgramStatusParseFuzz.cpp
  )
  microide_configure_fuzz_target(ProgramStatusParseFuzz)

  add_executable(TerminalCsiParserFuzz
    src/util/Parse.cpp
    src/terminal/TerminalCsiParser.cpp
    tests/fuzz/TerminalCsiParserFuzz.cpp
  )
  microide_configure_fuzz_target(TerminalCsiParserFuzz)

  # Drives the full AppendOutputLocked state machine (T1/T2), so it needs the
  # complete TerminalSession link closure: every terminal TU, the PTY backend,
  # and the util helpers they call. MICROIDE_TESTING=1 is mandatory — the
  # TerminalSessionTestAccess seam and TerminalSession's class layout
  # (test_sent_bytes_) must agree across every TU or the access is an ODR
  # mismatch.
  add_executable(TerminalSessionOutputFuzz
    src/terminal/TerminalSession.cpp
    src/terminal/TerminalAnsiColors.cpp
    src/terminal/TerminalSessionOutput.cpp
    src/terminal/TerminalHostFrameBuilder.cpp
  src/terminal/TerminalHostWire.cpp
  src/terminal/TerminalSessionCsi.cpp
  src/terminal/TerminalSessionHost.cpp
  src/terminal/TerminalSessionHostHistory.cpp
  src/platform/TerminalLifeTrace.cpp
  src/util/Log.cpp  # TerminalLifeTrace's line (TerminalBackend calls it)
    src/terminal/TerminalSessionSgr.cpp
    src/terminal/TerminalSessionOsc.cpp
    src/terminal/ProgramStatus.cpp
    src/terminal/TerminalCellExtraTable.cpp
    src/terminal/TerminalSessionModes.cpp
    src/terminal/TerminalSessionInput.cpp
    src/terminal/TerminalSessionInputEncoding.cpp
    src/terminal/TerminalSessionScreen.cpp
    src/terminal/TerminalSessionSearch.cpp
    src/terminal/TerminalBase64.cpp
    src/terminal/TerminalCsiParser.cpp
    src/terminal/TerminalMouseEncoder.cpp
    src/terminal/TerminalHoverAffordance.cpp
    src/terminal/TerminalPointerShape.cpp
    src/terminal/TerminalOscClipboard.cpp
    src/terminal/TerminalSearch.cpp
    src/terminal/TerminalPredictionOverlay.cpp
    src/platform/ProcessLauncher.cpp
    src/platform/AsyncSubprocess.cpp
    src/platform/Subprocess.cpp
    src/platform/AppDirectories.cpp
    src/platform/SubprocessSandbox.cpp
    src/platform/ShellProcess.cpp
    src/platform/TerminalBackend.cpp
    src/util/AnsiPalette.cpp
    src/util/CommandLine.cpp
    src/util/Parse.cpp
    src/util/StringUtil.cpp
    src/util/PerformanceCounters.cpp
    src/util/TraceChannel.cpp
    src/util/PerformanceTrace.cpp
    tests/fuzz/TerminalSessionOutputFuzz.cpp
  )
  target_compile_definitions(TerminalSessionOutputFuzz PRIVATE MICROIDE_TESTING=1)
  if(NOT MICROIDE_SDL3_TARGET STREQUAL "")
    target_link_libraries(TerminalSessionOutputFuzz PRIVATE ${MICROIDE_SDL3_TARGET})
  endif()
  microide_configure_fuzz_target(TerminalSessionOutputFuzz)

  # Phase E: the plugin content-surface parsers fed by plugin-supplied bytes.
  add_executable(PluginDisplayListParseFuzz
    src/render/PluginDisplayList.cpp
    tests/fuzz/PluginDisplayListParseFuzz.cpp
  )
  if(NOT MICROIDE_SDL3_TARGET STREQUAL "")
    target_link_libraries(PluginDisplayListParseFuzz PRIVATE ${MICROIDE_SDL3_TARGET})
  endif()
  microide_configure_fuzz_target(PluginDisplayListParseFuzz)

  add_executable(SurfaceRasterDecodeFuzz
    src/render/ExifOrientation.cpp
    src/render/RasterDecode.cpp
    tests/fuzz/SurfaceRasterDecodeFuzz.cpp
  )
  target_include_directories(SurfaceRasterDecodeFuzz PRIVATE src)
  target_include_directories(SurfaceRasterDecodeFuzz SYSTEM PRIVATE third_party/stb)
  microide_configure_fuzz_target(SurfaceRasterDecodeFuzz)
endif()

if(MICROIDE_PERF_HARNESS_BUILD)
  add_executable(microide_perf
    src/app/DirtyRegionPolicy.cpp
    $<TARGET_OBJECTS:microide_runtime_syntax_generated>
    $<TARGET_OBJECTS:microide_builtin_themes>
    $<TARGET_OBJECTS:microide_kernel>
  $<TARGET_OBJECTS:microide_core>
    tests/perf/AllocationCounter.cpp
    tests/perf/PerfCpuAffinity.cpp
    tests/perf/PerfHarness.cpp
    tests/perf/PerfHarnessIsolation.cpp
    tests/perf/ScenarioProcessIsolation.cpp
    tests/perf/ScenarioAggregateWire.cpp
    tests/perf/Baseline.cpp
    tests/perf/AdvisoryPerfScenarios.cpp
    tests/perf/GitWorkstationPerfScenarios.cpp
    tests/perf/EditorEssentialsPerfScenarios.cpp
    tests/perf/DebugPerfScenarios.cpp
    tests/perf/LspPerfScenarios.cpp
    tests/perf/TechDebtCoveragePerfScenarios.cpp
    tests/perf/EditorSplitPerfScenarios.cpp
    tests/perf/MarkdownViewPerfScenarios.cpp
    tests/perf/NotesPerfScenarios.cpp
    tests/perf/SyntaxHighlightPerfScenarios.cpp
    tests/perf/PluginCapPerfScenarios.cpp
    tests/perf/RemotePerfScenarios.cpp
    tests/support/TestPaths.cpp
    tests/perf/PerfGateCanaryScenario.cpp
    tests/perf/PerfMain.cpp
  )
  if(TARGET microide_runtime_assets)
    add_dependencies(microide_perf microide_runtime_assets)
  endif()

  if(NOT MICROIDE_SDL3_TTF_TARGET STREQUAL "")
    target_sources(microide_perf PRIVATE
      src/render/SdlTtfTextBackend.cpp
      src/render/AsciiGlyphAtlas.cpp
      src/render/GlyphClusterAtlas.cpp)
    target_compile_definitions(microide_perf PRIVATE MICROIDE_HAS_SDL3_TTF=1)
    target_link_libraries(microide_perf PRIVATE ${MICROIDE_SDL3_TTF_TARGET})
    if(NOT MICROIDE_FONTCONFIG_TARGET STREQUAL "")
      target_compile_definitions(microide_perf PRIVATE MICROIDE_HAS_FONTCONFIG=1)
      target_link_libraries(microide_perf PRIVATE ${MICROIDE_FONTCONFIG_TARGET})
    endif()
  endif()

  # The remote scenarios drive the real daemon, so it must be current.
  add_dependencies(microide_perf microide-server)
  target_include_directories(microide_perf PRIVATE src tests)
  target_include_directories(microide_perf SYSTEM PRIVATE third_party/stb)
  target_link_libraries(microide_perf PRIVATE
    ${MICROIDE_SDL3_TARGET}
    ${MICROIDE_KERNEL_LIBS}
  )
  if(NOT MICROIDE_LUA_TARGET STREQUAL "")
    target_link_libraries(microide_perf PRIVATE ${MICROIDE_LUA_TARGET})
  endif()
  # Which build the numbers came out of, baked in so a BASELINE can record it.
  # p50_net_heap_bytes reproduces to the byte within one configuration and moves
  # by 60-90 KB between RelWithDebInfo+LTO and plain Release, so a comparison
  # across two configurations reports a regression that is not there
  # (TD-2026-08-12-191). Build type plus the IPO flag is the whole difference that
  # mattered; extend this string if another axis ever does.
  target_compile_definitions(microide_perf PRIVATE
    MICROIDE_HAS_LUA_PLUGINS=$<BOOL:${MICROIDE_ENABLE_LUA_PLUGINS}>
    MICROIDE_TESTING=1
    MICROIDE_PERF_HARNESS_BUILD=1
    MICROIDE_PERF_BUILD_CONFIG="${CMAKE_BUILD_TYPE}$<$<BOOL:${CMAKE_INTERPROCEDURAL_OPTIMIZATION}>:+lto>$<$<BOOL:${MICROIDE_PERF_TRACE_SYMBOLS}>:+no-icf>"
  )

  # The folding switch has to reach the compile of every TU the trace resolves
  # into (microide_core holds nearly all of them) and the LTO link, where the
  # folding is whole-program. `+no-icf` in the build config above is what the
  # tracer checks for; a baseline recorded here is deliberately NOT comparable to
  # one recorded without it, and build_config already declines that comparison.
  if(MICROIDE_PERF_TRACE_SYMBOLS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(microide_core PRIVATE -fno-ipa-icf)
    target_compile_options(microide_perf PRIVATE -fno-ipa-icf)
    target_link_options(microide_perf PRIVATE -fno-ipa-icf)
  endif()

  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microide_perf PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
    if(MICROIDE_WARNINGS_AS_ERRORS)
      target_compile_options(microide_perf PRIVATE -Werror)
    endif()
  endif()

  # The large editor_essentials_* perf fixtures are gitignored and generated on
  # demand (verified against committed .sha256). Regenerate any missing/stale tree
  # before the perf suite runs; --ensure is a no-op when they already match.
  # This setup test is the ONLY thing that generates them: microide_perf itself
  # hashes in process and skips the integrity check for a tree that is absent, so
  # a lane that runs the binary directly (perf-canary) neither needs nor gets one.
  add_test(NAME microide_perf_fixtures
           COMMAND python3 tests/perf/generate_editor_essentials_perf_fixtures.py --ensure --fixture all
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(microide_perf_fixtures PROPERTIES FIXTURES_SETUP perf_fixtures)

  # The editor_essentials generator is not the only one: file_finder_large and
  # kernel_sized_project have their own scripts and committed .sha256 files, and
  # nothing ran them. `file_finder_cold` and `file_finder_type_query` are
  # baseline-gated and had simply been skipping — invisibly, until a skipped
  # scenario started failing the run (TD-2026-08-10-170). Same FIXTURES_SETUP
  # label, so the perf test still requires all of them.
  add_test(NAME microide_perf_fixtures_file_finder
           COMMAND python3 tests/perf/generate_file_finder_fixture.py --ensure
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(microide_perf_fixtures_file_finder PROPERTIES FIXTURES_SETUP perf_fixtures)

  add_test(NAME microide_perf_fixtures_kernel
           COMMAND python3 tests/perf/generate_kernel_fixture.py --ensure
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(microide_perf_fixtures_kernel PROPERTIES FIXTURES_SETUP perf_fixtures)

  # The seven git-workstation repositories were the last family with no contract
  # and no setup: a shell script a human had to remember to run, so a fresh
  # checkout could run none of the git/diff/merge scenarios and a drifted tree
  # was undetectable. Their manifest folds `git status --porcelain` in on top of
  # the worktree bytes, so a scenario that leaves the index staged also
  # invalidates it and gets a clean tree next run (TD-2026-08-10-172, and the
  # still-open half of TD-2026-08-06-155).
  add_test(NAME microide_perf_fixtures_git
           COMMAND python3 tests/perf/generate_git_workstation_fixtures.py --ensure
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(microide_perf_fixtures_git PROPERTIES FIXTURES_SETUP perf_fixtures)

  # The remote scenarios start a microide-server; each runs in a forked child that
  # leaves with _exit, so the daemon must be stopped by the scenario itself.
  add_test(NAME microide_perf_remote_teardown
           COMMAND python3 tests/perf/check_remote_scenario_teardown.py $<TARGET_FILE:microide_perf>
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

  add_test(NAME microide_perf_tests
           COMMAND microide_perf --smoke --iterations=1
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  # RUN_SERIAL: a timing gate measured beside the test shards measures the shards.
  # Under `ctest -j` load the async-open scenario's worst frame read 12.6 ms of
  # shell-thread CPU against its 12 ms budget; alone it is 2.4-3.8 ms.
  set_tests_properties(microide_perf_tests PROPERTIES FIXTURES_REQUIRED perf_fixtures RUN_SERIAL TRUE)
endif()

# The SDL lost-wake stress probe (TD-2026-11-07-433, safety-plan W6): a producer
# pushes an event at a random moment while the main thread waits in SDL_WaitEvent
# with a real window. tools/run-checks.sh wake-race runs a dozen copies with the
# app's LostWakeRelay (must see no stall) and without it (SDL's own behaviour,
# informational). Not part of `all`: only that lane builds it.
add_executable(microide_sdl_wake_race EXCLUDE_FROM_ALL
  tools/qa/stress/sdl_wake_race.cpp
  src/app/LostWakeRelay.cpp)
target_include_directories(microide_sdl_wake_race PRIVATE src)
target_link_libraries(microide_sdl_wake_race PRIVATE ${MICROIDE_SDL3_TARGET} ${MICROIDE_KERNEL_LIBS})

# Benchmarks run by hand. No test starts them, so a sanitizer build leaves them out;
# the plain and the clang build compile them.
option(MICROIDE_BUILD_BENCHMARKS "Build the command-line benchmarks" ON)
if(MICROIDE_BUILD_BENCHMARKS)
add_executable(microide_diff_bench
  $<TARGET_OBJECTS:microide_runtime_syntax_generated>
  $<TARGET_OBJECTS:microide_builtin_themes>
  src/editor/BracketScanner.cpp
  src/editor/SmartSelect.cpp
  src/editor/BreakpointRender.cpp
  src/editor/DecoratedTextGridRenderer.cpp
  src/editor/DiagnosticsRender.cpp
  src/editor/DiagnosticsStore.cpp
  src/editor/PluginDecorationStore.cpp
  src/editor/GutterIconRegistry.cpp
  src/editor/EolDecorationLayout.cpp
  src/editor/InlayHintColumns.cpp
  src/editor/EditorRowYLayout.cpp
  src/editor/EditorRowRecord.cpp
  src/editor/EditorViewRenderer.cpp
  src/editor/ExecutionLineRender.cpp
  src/editor/FoldingModel.cpp
  src/editor/IndentGuides.cpp
  src/editor/LineIndentScan.cpp
  src/editor/RowDecorationBuilder.cpp
  src/editor/WelcomeView.cpp
  src/editor/LineRegexSearch.cpp
  src/editor/RuntimeSyntaxRegistry.cpp
  src/editor/SyntaxHighlighter.cpp
  src/editor/TextDragDrop.cpp
  src/editor/TextLayout.cpp
  src/editor/SaveNormalization.cpp
  src/editor/TextBuffer.cpp
  src/editor/DocumentSnapshot.cpp
  src/editor/PieceTree.cpp
  src/editor/TextLayoutCache.cpp
  src/editor/WordBoundary.cpp
  src/project/FileWriteGate.cpp
  src/project/WriteExpectation.cpp
  src/project/LocalTreeOps.cpp
  src/platform/FsOps.cpp
  src/platform/Trash.cpp
  src/platform/AppDirectories.cpp
  src/platform/HostPlatform.cpp
  src/editor/TextViewport.cpp
  src/editor/TextViewportEditEngine.cpp
  src/editor/TextViewportFileIO.cpp
  src/editor/TextViewportHighlightCache.cpp
  src/editor/TextViewportLanguageBehavior.cpp
  src/editor/TextViewportMultiCaret.cpp
  src/editor/TextViewportUndoHistory.cpp
  src/editor/TextViewportViewState.cpp
  src/compare/CompareModel.cpp
  src/compare/DiffSyntax.cpp
  src/compare/HunkRefinement.cpp
  src/compare/StructuralDiff.cpp
  src/compare/StructuralSearch.cpp
  src/compare/StructuralSliders.cpp
  src/compare/CompareMoves.cpp
  src/platform/RuntimePaths.cpp
  src/platform/Subprocess.cpp
  src/platform/SubprocessSandbox.cpp
  src/platform/DirectoryWalk.cpp
  src/platform/Filesystem.cpp
  src/platform/AsyncSubprocess.cpp
  src/platform/ProcessLauncher.cpp
  src/project/GitCompareService.cpp
  src/project/GitCommandUtil.cpp
  src/project/GitMetadataSource.cpp
  src/project/GitPorcelainParser.cpp
  src/project/GitPorcelainV2Parser.cpp
  src/project/GitRepository.cpp
  src/project/GitStatusRefresh.cpp
  src/project/GitRepositoryState.cpp
  src/project/CommitWorkflowChecks.cpp
  src/project/GitBranchOperations.cpp
  src/project/GitCommitExecutor.cpp
  src/render/DebugTextBackend.cpp
  src/render/StringTextureCache.cpp
  src/render/TextBackendPool.cpp
  src/render/TextRenderer.cpp
  src/render/DrawRecorder.cpp
  src/render/PaintElement.cpp
  src/render/Theme.cpp
  src/util/AnsiPalette.cpp
  src/util/ColorMath.cpp
  src/render/ThemeFile.cpp
  src/util/GitConflictMarkers.cpp
  src/util/PerformanceCounters.cpp
  src/util/TraceChannel.cpp
  src/util/PerformanceTrace.cpp
  src/util/Parse.cpp
  src/util/StringUtil.cpp
  src/util/DurableFile.cpp
  src/util/TextFileIO.cpp
  src/util/Log.cpp
  src/util/Sha256.cpp
  tools/CompareBench.cpp
)

target_sources(microide_diff_bench PRIVATE ${MICROIDE_INSTRUMENTATION_SOURCES})
target_include_directories(microide_diff_bench PRIVATE src)
target_link_libraries(microide_diff_bench PRIVATE ${MICROIDE_SDL3_TARGET} ${MICROIDE_KERNEL_LIBS})

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_diff_bench PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_diff_bench PRIVATE -Werror)
  endif()
endif()

add_executable(microide_search_bench
  src/util/BackgroundTaskCounter.cpp
  src/util/Log.cpp
  src/util/PerformanceCounters.cpp
  src/util/StringUtil.cpp
  src/util/DurableFile.cpp
  src/util/TextFileIO.cpp
  src/util/Parse.cpp
  src/project/GlobMatch.cpp
  src/project/IgnoreMatcher.cpp
  src/project/ProjectFileScanner.cpp
  src/project/ProjectTraversalFilter.cpp
  src/platform/DirectoryWalk.cpp
  src/project/ProjectSearchService.cpp
  src/util/TaskExecutor.cpp
  tools/ProjectSearchBench.cpp
)

target_sources(microide_search_bench PRIVATE ${MICROIDE_INSTRUMENTATION_SOURCES})
target_include_directories(microide_search_bench PRIVATE src)
target_link_libraries(microide_search_bench PRIVATE ${MICROIDE_SDL3_TARGET} ${MICROIDE_KERNEL_LIBS})

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_search_bench PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_search_bench PRIVATE -Werror)
  endif()
endif()

# Deterministic microbench for the per-keystroke LSP didChange serialization cost
# that Track A moved off the UI thread (uses only public util::JsonValue).
add_executable(microide_lsp_serialize_bench
  src/util/JsonValue.cpp
  src/util/Parse.cpp
  src/util/StringUtil.cpp
  src/util/TextFileIO.cpp
  src/util/DurableFile.cpp
  tools/LspSerializationBench.cpp
)

target_sources(microide_lsp_serialize_bench PRIVATE ${MICROIDE_INSTRUMENTATION_SOURCES})
target_include_directories(microide_lsp_serialize_bench PRIVATE src)
target_link_libraries(microide_lsp_serialize_bench PRIVATE ${MICROIDE_SDL3_TARGET})

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_lsp_serialize_bench PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_lsp_serialize_bench PRIVATE -Werror)
  endif()
endif()
endif()

# Every test spawns git somewhere -- fixture repositories, the git sidebar, the
# perf generators -- always against a temporary directory it just `git init`ed.
# A GIT_DIR inherited from the caller (a git hook, `git bisect run`) silently
# redirects all of that at the enclosing repository instead: `git init` re-inits
# it as BARE (for a worktree, in the main repository's shared config) and the
# fixture commits land on its HEAD. That happened once, under `git bisect run`.
# Strip the repository-locating variables from every registered test.
get_property(_microide_all_tests DIRECTORY PROPERTY TESTS)
set_property(TEST ${_microide_all_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION
  "GIT_DIR=unset:"
  "GIT_WORK_TREE=unset:"
  "GIT_INDEX_FILE=unset:"
  "GIT_COMMON_DIR=unset:"
  "GIT_OBJECT_DIRECTORY=unset:"
  "GIT_ALTERNATE_OBJECT_DIRECTORIES=unset:"
  "GIT_NAMESPACE=unset:"
  "GIT_PREFIX=unset:")

# The phone app's bridge (openspec/changes/android-client, design D1/D2).
#
# microide_mobile_core is the part with no ssh in it (the hosts record, the
# authorized_keys block, and the stream link with the notes hub over it, which
# only the phone uses: the desktop reaches a hub through a host session, so
# these two units are not in its binary). It is built and tested in every configure, through
# microide_kernel_tests, so its tests never depend on a configure flag.
#
# With MICROIDE_MOBILE_BRIDGE on (always on Android): OpenSSL and libssh from
# pinned, hash-checked releases. On Android, libmicroide_mobile: the kernel, the
# core, the ssh link and the JNI wrapper, built position-independent. On the
# desktop, microide_mobile_tests compiles the same sources into a test binary
# instead, since no desktop process loads the library. libssh is LGPL-2.1, so it
# stays its own shared library beside libmicroide_mobile; OpenSSL is linked into
# it statically.
#
# libssh names a second address, Fedora's archive of the same file: libssh.org was
# down on 2026-12-22 and two CI jobs failed before a test ran. The hash is checked
# whichever address answers.
#
# Updating a pin: change the URLs (Fedora's path holds the file's SHA-512), its
# SHA-256 and, if it no longer applies,
# cmake/patches/libssh-bionic.patch, then pass the android-build and android-qa
# lanes. The trigger is a libssh security release or an OpenSSL advisory rated
# Moderate or higher (design.md, Spike outcome).

add_library(microide_mobile_core OBJECT
  src/mobile/AuthorizedKeys.cpp
  src/mobile/HostsRecord.cpp
  src/mobile/HostsStore.cpp
  src/mobile/KeyFiles.cpp
  src/project/remote/NotesHubOverStream.cpp
  src/project/remote/RemoteStreamLink.cpp
)
target_include_directories(microide_mobile_core PRIVATE src)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_mobile_core PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers ${MICROIDE_EXTRA_WARNINGS})
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_mobile_core PRIVATE -Werror)
  endif()
endif()

if(NOT MICROIDE_MOBILE_BRIDGE)
  return()
endif()

include(ExternalProject)
cmake_host_system_information(RESULT _microide_cores QUERY NUMBER_OF_LOGICAL_CORES)
set(MICROIDE_MOBILE_SSH_JOBS "${_microide_cores}" CACHE STRING
    "Parallel jobs for the OpenSSL and libssh builds, which run outside ninja's job limit")
set(_microide_jobs "${MICROIDE_MOBILE_SSH_JOBS}")

set(MICROIDE_SSH_PREFIX "${CMAKE_BINARY_DIR}/mobile-ssh")
file(MAKE_DIRECTORY "${MICROIDE_SSH_PREFIX}/include")

if(ANDROID)
  if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(_microide_openssl_target android-arm64)
  elseif(ANDROID_ABI STREQUAL "x86_64")
    set(_microide_openssl_target android-x86_64)
  else()
    message(FATAL_ERROR "The phone app is built for arm64-v8a and x86_64 only (ANDROID_ABI is ${ANDROID_ABI})")
  endif()
  set(_microide_openssl_env
      "ANDROID_NDK_ROOT=${CMAKE_ANDROID_NDK}"
      "PATH=${ANDROID_TOOLCHAIN_ROOT}/bin:$ENV{PATH}")
  set(_microide_openssl_flags "-D__ANDROID_API__=${ANDROID_PLATFORM_LEVEL}")
  set(_microide_libssh_toolchain
      "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
      "-DANDROID_ABI=${ANDROID_ABI}"
      "-DANDROID_PLATFORM=${ANDROID_PLATFORM}"
      "-DCMAKE_FIND_ROOT_PATH=${MICROIDE_SSH_PREFIX}")
else()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    set(_microide_openssl_target linux-x86_64)
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(_microide_openssl_target linux-aarch64)
  else()
    message(FATAL_ERROR "No OpenSSL target for ${CMAKE_SYSTEM_PROCESSOR}")
  endif()
  set(_microide_openssl_env "CC=${CMAKE_C_COMPILER}")
  set(_microide_openssl_flags "")
  set(_microide_libssh_toolchain
      "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}")
endif()

ExternalProject_Add(microide_openssl
  URL https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
  URL_HASH SHA256=809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  PREFIX "${CMAKE_BINARY_DIR}/mobile-ssh-build/openssl"
  CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env ${_microide_openssl_env}
                    perl <SOURCE_DIR>/Configure ${_microide_openssl_target} ${_microide_openssl_flags}
                    -fPIC -ffunction-sections -fdata-sections
                    no-shared no-tests no-apps no-docs no-engine no-legacy no-module
                    --prefix=${MICROIDE_SSH_PREFIX} --libdir=lib
  BUILD_COMMAND ${CMAKE_COMMAND} -E env ${_microide_openssl_env} make -j${_microide_jobs} build_libs
  INSTALL_COMMAND ${CMAKE_COMMAND} -E env ${_microide_openssl_env} make install_dev
  BUILD_BYPRODUCTS "${MICROIDE_SSH_PREFIX}/lib/libcrypto.a"
  LOG_CONFIGURE TRUE LOG_BUILD TRUE LOG_INSTALL TRUE LOG_OUTPUT_ON_FAILURE TRUE)

set(_microide_libssh_library "${MICROIDE_SSH_PREFIX}/lib/${CMAKE_SHARED_LIBRARY_PREFIX}ssh${CMAKE_SHARED_LIBRARY_SUFFIX}")
ExternalProject_Add(microide_libssh
  DEPENDS microide_openssl
  URL https://www.libssh.org/files/0.12/libssh-0.12.2.tar.xz
      https://src.fedoraproject.org/repo/pkgs/rpms/libssh/libssh-0.12.2.tar.xz/sha512/92b95d64772906fc0fe497fed4dc34a160f2397f71ef3871dc1ea0fe1e8e3c00df699ed0efdc0b754feb23e2140bda17be41d16aee48ff715487384023fdd467/libssh-0.12.2.tar.xz
  URL_HASH SHA256=49560f677d96e3706a904ac2de1116e25f3680937d51e5c92198fcba4a1c1e9f
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  PREFIX "${CMAKE_BINARY_DIR}/mobile-ssh-build/libssh"
  PATCH_COMMAND ${CMAKE_COMMAND} "-DPATCHES=${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/libssh-bionic.patch"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyPatches.cmake
  CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env PKG_CONFIG_LIBDIR=${MICROIDE_SSH_PREFIX}/lib/pkgconfig PKG_CONFIG_PATH=
                    ${CMAKE_COMMAND} -S <SOURCE_DIR> -B <BINARY_DIR> -G ${CMAKE_GENERATOR}
                    ${_microide_libssh_toolchain}
                    -DCMAKE_BUILD_TYPE=Release
                    -DCMAKE_INSTALL_PREFIX=${MICROIDE_SSH_PREFIX}
                    -DCMAKE_INSTALL_LIBDIR=lib
                    -DOPENSSL_ROOT_DIR=${MICROIDE_SSH_PREFIX}
                    -DOPENSSL_USE_STATIC_LIBS=ON
                    -DBUILD_SHARED_LIBS=ON
                    "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,--exclude-libs,ALL -Wl,--gc-sections"
                    -DWITH_EXAMPLES=OFF -DUNIT_TESTING=OFF -DCLIENT_TESTING=OFF -DSERVER_TESTING=OFF
                    -DWITH_GSSAPI=OFF -DWITH_ZLIB=OFF -DWITH_SERVER=OFF -DWITH_PCAP=OFF -DWITH_SFTP=OFF
                    -DWITH_NACL=OFF -DWITH_SYMBOL_VERSIONING=OFF
  BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> -j${_microide_jobs}
  INSTALL_COMMAND ${CMAKE_COMMAND} --install <BINARY_DIR>
  BUILD_BYPRODUCTS "${_microide_libssh_library}"
  LOG_CONFIGURE TRUE LOG_BUILD TRUE LOG_INSTALL TRUE LOG_OUTPUT_ON_FAILURE TRUE)

add_library(microide_ssh SHARED IMPORTED GLOBAL)
set_target_properties(microide_ssh PROPERTIES
  IMPORTED_LOCATION "${_microide_libssh_library}"
  INTERFACE_INCLUDE_DIRECTORIES "${MICROIDE_SSH_PREFIX}/include")
add_dependencies(microide_ssh microide_libssh)

set(MICROIDE_MOBILE_SOURCES
  src/mobile/BridgeSupport.cpp
  src/mobile/CancelSignal.cpp
  src/mobile/HostLookup.cpp
  src/mobile/KeyCheck.cpp
  src/mobile/LinkAsk.cpp
  src/mobile/LinkTerminalHost.cpp
  src/mobile/MobileBridge.cpp
  src/mobile/NotesBridge.cpp
  src/mobile/NoteRewrite.cpp
  src/mobile/NoteView.cpp
  src/mobile/ShownText.cpp
  src/mobile/PhoneNotes.cpp
  src/mobile/RecordedTerminalHost.cpp
  src/mobile/SshKeys.cpp
  src/mobile/SocketDial.cpp
  src/mobile/SshChannelPump.cpp
  src/mobile/SshLink.cpp
  src/mobile/TerminalBridge.cpp
  src/mobile/TerminalKeys.cpp
  src/mobile/TerminalScreen.cpp
  src/editor/LineRegexSearch.cpp
  src/editor/RuntimeSyntaxRegistry.cpp
  src/editor/SyntaxHighlighter.cpp
  src/workspace/markdown/MarkdownBlocks.cpp
  src/workspace/markdown/MarkdownRuns.cpp
  src/workspace/markdown/MarkdownScope.cpp
  src/workspace/markdown/MarkdownSyntax.cpp
  $<TARGET_OBJECTS:microide_runtime_syntax_generated>
)

if(NOT ANDROID)
  if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=")
    set(MICROIDE_MOBILE_TESTS_SANITIZED 1)
  else()
    set(MICROIDE_MOBILE_TESTS_SANITIZED 0)
  endif()
  add_executable(microide_mobile_tests
    tests/MobileTestMain.cpp
    tests/MobileNotesTests.cpp
    tests/MobileSshTests.cpp
    tests/MobileTerminalTests.cpp
    tests/perf/AllocationCounter.cpp
    tests/TestRunner.cpp
    tests/TestRunnerCli.cpp
    tests/TestSupport.cpp
    tests/support/TestPaths.cpp
    ${MICROIDE_MOBILE_SOURCES}
    $<TARGET_OBJECTS:microide_mobile_core>
    $<TARGET_OBJECTS:microide_kernel>
  )
  target_include_directories(microide_mobile_tests PRIVATE src tests)
  target_link_libraries(microide_mobile_tests PRIVATE ${MICROIDE_KERNEL_LIBS} microide_ssh)
  target_compile_definitions(microide_mobile_tests PRIVATE
    MICROIDE_VERSION="${PROJECT_VERSION}"
    MICROIDE_TESTING=1
    MICROIDE_PERF_HARNESS_BUILD=$<IF:${MICROIDE_MOBILE_TESTS_SANITIZED},0,1>)
  add_dependencies(microide_mobile_tests microide-server)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microide_mobile_tests PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
    if(MICROIDE_WARNINGS_AS_ERRORS)
      target_compile_options(microide_mobile_tests PRIVATE -Werror)
    endif()
  endif()
  add_test(NAME microide_mobile_tests COMMAND microide_mobile_tests)
  return()
endif()

set_target_properties(microide_kernel microide_mobile_core PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
add_library(microide_mobile SHARED
  ${MICROIDE_MOBILE_SOURCES}
  src/mobile/JniBridge.cpp
  src/mobile/JniTerminal.cpp
  $<TARGET_OBJECTS:microide_mobile_core>
  $<TARGET_OBJECTS:microide_kernel>
)
target_include_directories(microide_mobile PRIVATE src)
target_compile_definitions(microide_mobile PRIVATE MICROIDE_VERSION="${PROJECT_VERSION}")
target_link_libraries(microide_mobile PRIVATE ${MICROIDE_KERNEL_LIBS} microide_ssh)
target_link_options(microide_mobile PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL
  -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/microide_mobile.map)
set_target_properties(microide_mobile PROPERTIES
  LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/microide_mobile.map
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
target_link_libraries(microide_mobile PRIVATE log)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microide_mobile PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers ${MICROIDE_EXTRA_WARNINGS})
  if(MICROIDE_WARNINGS_AS_ERRORS)
    target_compile_options(microide_mobile PRIVATE -Werror)
  endif()
endif()

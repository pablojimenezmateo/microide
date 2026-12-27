cmake_minimum_required(VERSION 3.28)
project(microide_probe LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(MICROIDE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)

add_library(microide_probe SHARED
  Probe.cpp
  ${MICROIDE_ROOT}/src/platform/FsOps.cpp
  ${MICROIDE_ROOT}/src/util/DurableFile.cpp
  ${MICROIDE_ROOT}/src/util/StringUtil.cpp
)
target_include_directories(microide_probe PRIVATE ${MICROIDE_ROOT}/src)
target_compile_options(microide_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)

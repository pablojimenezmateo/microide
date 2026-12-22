#include "support/TestPaths.h"

namespace microide::tests {

std::string ServerBinary() { return MICROIDE_SERVER_BINARY; }

std::filesystem::path TestRoot() { return std::filesystem::path(MICROIDE_TEST_SOURCE_DIR).lexically_normal(); }

}

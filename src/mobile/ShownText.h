#pragma once

#include <string>
#include <string_view>

namespace microide::mobile {

[[nodiscard]] std::string ShownText(std::string_view bytes);

[[nodiscard]] std::string WithShownEdit(std::string_view bytes, std::string_view shown, std::string_view edited);

}

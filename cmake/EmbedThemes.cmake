set(_body "")
foreach(_id IN LISTS THEME_IDS)
  file(READ "${THEME_DIR}/${_id}.theme" _text)
  string(FIND "${_text}" ")microidetheme\"" _clash)
  if(NOT _clash EQUAL -1)
    message(FATAL_ERROR "${_id}.theme contains the raw-string delimiter")
  endif()
  string(APPEND _body "    {\"${_id}\", R\"microidetheme(${_text})microidetheme\"},\n")
endforeach()
file(WRITE "${OUTPUT}.tmp"
"#include \"render/BuiltinThemeText.h\"

namespace microide::render {

namespace {

constexpr BuiltinThemeText kBuiltinThemes[] = {
${_body}};

}

std::span<const BuiltinThemeText> BuiltinThemeTexts() {
  return kBuiltinThemes;
}

}
")
file(COPY_FILE "${OUTPUT}.tmp" "${OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUTPUT}.tmp")

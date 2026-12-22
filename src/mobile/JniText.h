#pragma once

#include <jni.h>

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "mobile/MobileBridge.h"
#include "mobile/Utf16.h"
#include "util/StringUtil.h"

namespace microide::mobile {

inline std::string Utf8(JNIEnv* env, jstring text) {
  if (text == nullptr) {
    return {};
  }
  std::vector<jchar> units(static_cast<std::size_t>(env->GetStringLength(text)));
  env->GetStringRegion(text, 0, static_cast<jsize>(units.size()), units.data());
  std::string out;
  out.reserve(units.size());
  for (std::size_t index = 0; index < units.size();) {
    util::AppendUtf8(out, DecodeUtf16(std::span<const jchar>(units), index));
  }
  return out;
}

inline jstring JavaString(JNIEnv* env, char* utf8) {
  std::vector<jchar> units;
  if (utf8 != nullptr) {
    ForEachCodepoint(utf8, [&](char32_t codepoint) {
      jchar encoded[2];
      units.insert(units.end(), encoded, encoded + EncodeUtf16(codepoint, encoded));
    });
  }
  mi_free(utf8);
  return env->NewString(units.data(), static_cast<jsize>(units.size()));
}

}

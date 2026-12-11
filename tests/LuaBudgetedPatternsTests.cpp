#include "TestSupport.h"

#if MICROIDE_HAS_LUA_PLUGINS

#include <lua.hpp>

#include <random>
#include <string>
#include <vector>

#include "plugin/LuaBudgetedPatterns.h"

namespace microide::tests {

namespace {

constexpr const char* kProbe = R"lua(
local function ser(...)
  local t = table.pack(...)
  local o = {}
  for i = 1, t.n do o[#o + 1] = type(t[i]) .. ":" .. tostring(t[i]) end
  return table.concat(o, "|")
end
function probe(s, p, init, r)
  local out = {}
  out[#out + 1] = ser(pcall(string.find, s, p, init))
  out[#out + 1] = ser(pcall(string.find, s, p, init, true))
  out[#out + 1] = ser(pcall(string.match, s, p, init))
  local ok, it = pcall(string.gmatch, s, p, init)
  if ok then
    for _ = 1, 40 do
      local res = table.pack(pcall(it))
      out[#out + 1] = ser(table.unpack(res, 1, res.n))
      if not res[1] or res[2] == nil then break end
    end
  else
    out[#out + 1] = "gmatch:" .. tostring(it)
  end
  out[#out + 1] = ser(pcall(string.gsub, s, p, r))
  out[#out + 1] = ser(pcall(string.gsub, s, p, r, 2))
  out[#out + 1] = ser(pcall(string.gsub, s, p, {a = "T", b = false, ["1"] = 7}))
  out[#out + 1] = ser(pcall(string.gsub, s, p, function(x, y)
    if x == "b" then return nil end
    return tostring(x) .. "!" .. tostring(y)
  end))
  return table.concat(out, "\n")
end
)lua";

class ProbeState {
 public:
  explicit ProbeState(bool budgeted) : state_(luaL_newstate()) {
    *static_cast<void**>(lua_getextraspace(state_)) = nullptr;
    luaL_openlibs(state_);
    if (budgeted) {
      plugin::InstallBudgetedPatternFunctions(state_);
    }
    loaded_ = luaL_dostring(state_, kProbe) == LUA_OK;
  }
  ~ProbeState() { lua_close(state_); }
  ProbeState(const ProbeState&) = delete;
  ProbeState& operator=(const ProbeState&) = delete;

  bool loaded() const { return loaded_; }

  std::string Run(const std::string& subject, const std::string& pattern, int init,
                  const std::string& replacement) {
    lua_getglobal(state_, "probe");
    lua_pushlstring(state_, subject.data(), subject.size());
    lua_pushlstring(state_, pattern.data(), pattern.size());
    lua_pushinteger(state_, init);
    lua_pushlstring(state_, replacement.data(), replacement.size());
    const bool ok = lua_pcall(state_, 4, 1, 0) == LUA_OK;
    std::size_t size = 0;
    const char* text = lua_tolstring(state_, -1, &size);
    std::string out = (ok ? "" : "error:") + std::string(text != nullptr ? text : "", size);
    lua_pop(state_, 1);
    return out;
  }

 private:
  lua_State* state_;
  bool loaded_ = false;
};

void TestBudgetedPatternsMatchStockLua() {
  ProbeState stock(false);
  ProbeState budgeted(true);
  Expect(stock.loaded() && budgeted.loaded(), "the probe script loads in both states");
  const std::vector<std::string> atoms = {
      "a", "b", "1", " ", ".", "%a", "%d", "%s", "%w", "%p", "%l", "%u", "%x", "%c", "%g", "%A",
      "%b()", "%bab", "%f[%w]", "%f[%W]", "%f[a]", "[ab]", "[^a]", "[%a-]", "[a-c]", "[]]", "[^]]",
      "(", ")", "()", "*", "+", "-", "?", "^", "$", "%1", "%2", "%0", "%", "[", "]", "%%", "%.",
      "%(", "x", std::string(1, '\0')};
  const std::string subject_chars = std::string("ab1 (x)-.%[]AB\t\0\xE2", 18);
  const std::vector<std::string> replacements = {"%0", "%1", "[%1]", "%%", "x%2", "%", "%a", "",
                                                 "%0%0"};
  std::mt19937 rng(20261210);
  int mismatches = 0;
  std::string first_mismatch;
  const int rounds = IsThreadSanitizerBuild() ? 1500 : 20000;
  for (int i = 0; i < rounds; ++i) {
    std::string pattern;
    for (int k = static_cast<int>(rng() % 6); k > 0; --k) {
      pattern += atoms[rng() % atoms.size()];
    }
    std::string subject;
    for (int k = static_cast<int>(rng() % 10); k > 0; --k) {
      subject += subject_chars[rng() % subject_chars.size()];
    }
    const int init = static_cast<int>(rng() % 14) - 6;
    const std::string& replacement = replacements[rng() % replacements.size()];
    if (stock.Run(subject, pattern, init, replacement) !=
        budgeted.Run(subject, pattern, init, replacement)) {
      if (mismatches++ == 0) {
        first_mismatch = "subject=[" + subject + "] pattern=[" + pattern + "] init=" +
                         std::to_string(init) + " replacement=[" + replacement + "]";
      }
    }
  }
  Expect(mismatches == 0, "string.find/match/gmatch/gsub with a time budget answer as stock Lua does; " +
                              std::to_string(mismatches) + " differ, first: " + first_mismatch);
}

}

void RegisterLuaBudgetedPatternsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "LuaBudgetedPatterns/MatchStockLuaOnRandomPatterns",
          TestBudgetedPatternsMatchStockLua);
}

}

#else

namespace microide::tests {
void RegisterLuaBudgetedPatternsTests(std::vector<TestCase>&) {}
}

#endif

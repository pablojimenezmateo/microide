#include "TestSupport.h"
#include "support/TestPaths.h"

#include <cstdint>
#include <optional>
#include <string>

#include "util/JsonValue.h"
#include "util/StringUtil.h"
#include "workspace/control/ControlProtocol.h"
#include "workspace/control/ControlSpec.h"
#include "workspace/ManPage.h"

namespace microide::tests {
namespace {

using microide::workspace::ControlChannelHelpText;
using microide::workspace::RenderManPage;
using microide::workspace::ControlQueryVerbs;
using microide::workspace::ControlRequest;
using microide::workspace::ControlResponse;
using microide::workspace::ControlSpecKeys;
using microide::workspace::ParseControlRequest;
using microide::workspace::SerializeControlEvent;
using microide::workspace::SerializeControlResponse;
using microide::workspace::SerializeControlResponseWithin;
using microide::util::JsonValue;

std::string ControlRoundTripBody(std::size_t choice) {
  static const char* const kBodies[] = {
      "",
      "plain feedback",
      "with \"quotes\" and \\backslash\\",
      "line1\nline2\r\nline3",
      "tab\there and \x01 control",
      "\xc3\xa9 non-ascii \xe4\xb8\xad \xf0\x9f\x98\x80",
      "trailing backslash \\",
      "json-looking {\"id\":7,\"ok\":false}",
      "very long ................................................................",
  };
  return kBodies[choice % (sizeof(kBodies) / sizeof(kBodies[0]))];
}

void TestControlResponseSurvivesItsOwnWireFormat() {
  std::uint64_t seed = 0xCBBB9D5DC1059ED8ULL;
  const auto next = [&seed]() {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<std::size_t>(seed >> 33);
  };
  for (int iteration = 0; iteration < 300; ++iteration) {
    ControlResponse response;
    if (next() % 4 != 0) {
      response.id = static_cast<std::int64_t>(next()) - 1000;
    }
    response.ok = (next() % 2) == 0;
    response.feedback = ControlRoundTripBody(next());
    response.error = ControlRoundTripBody(next());
    if (next() % 3 == 0) {
      util::JsonObject object;
      object["text"] = util::JsonValue(ControlRoundTripBody(next()));
      object["count"] = util::JsonValue(static_cast<std::int64_t>(next() % 1000));
      response.result = util::JsonValue(std::move(object));
    }

    const std::string line = SerializeControlResponse(response);
    Expect(line.find('\n') == std::string::npos,
           "a response must be one line — the socket layer frames on newlines");

    const std::optional<util::JsonValue> parsed = util::ParseJson(line);
    Expect(parsed.has_value() && parsed->IsObject(),
           "a serialized response must parse back as a JSON object");
    const util::JsonValue& value = *parsed;
    Expect(value["ok"].IsBool() && value["ok"].AsBool(!response.ok) == response.ok,
           "ok must survive the round trip");
    if (response.id.has_value()) {
      Expect(value["id"].AsInt(*response.id + 1) == *response.id, "id must survive");
    }
    if (!response.feedback.empty()) {
      Expect(value["feedback"].AsString() == response.feedback,
             "feedback must survive the round trip byte for byte");
    }
    if (!response.error.empty()) {
      Expect(value["error"].AsString() == response.error,
             "error must survive the round trip byte for byte");
    }
  }
}

void TestControlRequestParserIsTotal() {
  static const char* const kHostileLines[] = {
      "", " ", "\n", "{", "}", "[]", "null", "true", "42", "\"string\"",
      "{}", "{\"id\":1}", "{\"command\":\"\"}", "{\"query\":\"\"}",
      "{\"command\":\"open\",\"query\":\"tabs\"}",
      "{\"command\":null}", "{\"query\":null}", "{\"id\":null,\"command\":\"open\"}",
      "{\"id\":\"not-a-number\",\"command\":\"open\"}",
      "{\"id\":9223372036854775807,\"command\":\"open\"}",
      "{\"id\":-9223372036854775808,\"command\":\"open\"}",
      "{\"id\":1.5,\"command\":\"open\"}",
      "{\"command\":123}", "{\"command\":[\"open\"]}", "{\"command\":{\"a\":1}}",
      "{\"command\":\"open \\u0000 nul\"}",
      "{\"command\":\"\\ud800\"}",
      "{\"args\":{\"a\":1},\"query\":\"tabs\"}",
      "{\"query\":\"tabs\",\"args\":[1,2,3]}",
      "{\"query\":\"tabs\",\"args\":\"not-an-object\"}",
      "  {\"command\":\"open\"}  ",
      "{\"command\":\"open\"}trailing",
      "{\"command\":\"open\"}\n{\"command\":\"save\"}",
  };
  for (const char* line : kHostileLines) {
    const ControlRequest request = ParseControlRequest(line);
    if (!request.valid) {
      Expect(!request.parse_error.empty(),
             "an invalid request must say why — the client prints this");
      continue;
    }
    Expect(request.is_command() != request.is_query(),
           "a valid request carries exactly one of command / query");
  }

  std::uint64_t seed = 0x629A292A367CD507ULL;
  const auto next = [&seed]() {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<std::size_t>(seed >> 33);
  };
  static const char kAlphabet[] = "{}[]\",:\\ \t\n0123456789abctruefalsnl\x01\x7f\xc3\xa9";
  for (int iteration = 0; iteration < 2000; ++iteration) {
    std::string line;
    const std::size_t length = next() % 40;
    for (std::size_t i = 0; i < length; ++i) {
      line.push_back(kAlphabet[next() % (sizeof(kAlphabet) - 1)]);
    }
    const ControlRequest request = ParseControlRequest(line);
    Expect(!request.valid || (request.is_command() != request.is_query()),
           "a valid request carries exactly one of command / query");
    Expect(request.valid || !request.parse_error.empty(),
           "an invalid request must report a reason");
  }
}

void TestParseCommandRequest() {
  const ControlRequest request = ParseControlRequest(R"({"id":7,"command":"debug-step-over"})");
  Expect(request.valid, "command request should be valid");
  Expect(request.is_command(), "should be a command request");
  Expect(request.id.has_value() && *request.id == 7, "id should round-trip");
  Expect(request.command == "debug-step-over", "command string should round-trip");
}

void TestParseQueryRequest() {
  const ControlRequest request = ParseControlRequest(R"({"query":"debug-state"})");
  Expect(request.valid, "query request should be valid");
  Expect(request.is_query(), "should be a query request");
  Expect(!request.id.has_value(), "missing id should stay empty");
  Expect(request.query == "debug-state", "query verb should round-trip");
}

void TestParseRejectsMalformed() {
  Expect(!ParseControlRequest("not json").valid, "garbage should be rejected");
  Expect(!ParseControlRequest("[]").valid, "non-object should be rejected");
  Expect(!ParseControlRequest(R"({})").valid, "missing command/query should be rejected");
  Expect(!ParseControlRequest(R"({"command":"x","query":"y"})").valid,
         "both command and query should be rejected");
  Expect(!ParseControlRequest(R"({"command":""})").valid, "empty command should be rejected");
  Expect(!ParseControlRequest(R"({"id":"x","command":"y"})").valid,
         "non-integer id should be rejected");
}

void TestSerializeResponseRoundTrips() {
  ControlResponse response;
  response.id = 3;
  response.ok = true;
  response.feedback = "done";
  const std::string line = SerializeControlResponse(response);
  const auto parsed = util::ParseJson(line);
  Expect(parsed.has_value() && parsed->IsObject(), "response should serialize to a JSON object");
  Expect((*parsed)["id"].AsInt() == 3, "id should serialize");
  Expect((*parsed)["ok"].AsBool() == true, "ok should serialize");
  Expect((*parsed)["feedback"].AsString() == "done", "feedback should serialize");
  Expect(line.find('\n') == std::string::npos, "serialized response must be a single line");
}

void TestTextThatIsNotUtf8IsSentWithReplacementCharacters() {
  ControlResponse response;
  response.ok = true;
  response.result = JsonValue(std::string("caf\xE9 \xF0\x9F"));
  const std::string line = SerializeControlResponse(response);
  Expect(util::IsValidUtf8(line), "a reply is JSON a strict client reads");
  const auto parsed = util::ParseJson(line);
  Expect(parsed.has_value() && (*parsed)["result"].AsString().starts_with("caf\xEF\xBF\xBD "),
         "with U+FFFD where the bytes were no text");
  Expect(util::IsValidUtf8(SerializeControlEvent(JsonValue(std::string("\"\xFF")))), "and so is an event");
}

void TestOversizedResponseBecomesAnErrorReply() {
  ControlResponse response;
  response.id = 9800;
  response.ok = true;
  response.result = JsonValue(std::string(4096, 'x'));
  const std::string fits = SerializeControlResponseWithin(response, 1u << 20);
  Expect(fits == SerializeControlResponse(response), "a reply under the cap is sent as it is");

  const std::string capped = SerializeControlResponseWithin(response, 1024);
  Expect(capped.size() < 1024, "the replacement fits under the cap");
  const auto parsed = util::ParseJson(capped);
  Expect(parsed.has_value() && parsed->IsObject(), "the replacement is a JSON object");
  Expect((*parsed)["id"].AsInt() == 9800, "the replacement answers the same request id");
  Expect((*parsed)["ok"].AsBool() == false, "the replacement is an error");
  Expect((*parsed)["error"].AsString().find("over the control channel's") != std::string::npos,
         "the error says the reply was too large: " + (*parsed)["error"].AsString());
}

void TestAnOversizedReplyNamesWhereItsBytesAre() {
  util::JsonObject editor;
  editor["path"] = JsonValue(std::string("a.txt"));
  editor["text"] = JsonValue(std::string(4096, 'x'));
  util::JsonArray editors;
  editors.push_back(JsonValue(util::JsonObject{}));
  editors.push_back(JsonValue(std::move(editor)));
  util::JsonObject result;
  result["focus"] = JsonValue(std::string("editor"));
  result["editors"] = JsonValue(std::move(editors));
  ControlResponse response;
  response.id = 9801;
  response.ok = true;
  response.result = JsonValue(std::move(result));
  const std::string capped = SerializeControlResponseWithin(response, 1024);
  const auto parsed = util::ParseJson(capped);
  const std::string error = parsed.has_value() ? (*parsed)["error"].AsString() : std::string();
  Expect(capped.size() < 1024 && error.find("result.editors[1].text") != std::string::npos,
         "the error names the field that holds most of the reply, so a sighting says what grew (soak "
         "558195272304): " + error);
}

void TestHelpTextListsVerbsAndSpecKeys() {
  const std::string help = ControlChannelHelpText();
  Expect(!help.empty(), "help text should be non-empty");
  for (const std::string_view verb : ControlQueryVerbs()) {
    Expect(help.find(verb) != std::string::npos,
           "help text should document every query verb");
  }
  for (const std::string_view key : ControlSpecKeys()) {
    Expect(help.find(key) != std::string::npos, "help text should document every spec key");
  }
}

void TestHelpTextLeadsWithControlSend() {
  const std::string help = ControlChannelHelpText();
  Expect(help.find("control-send") != std::string::npos,
         "help text should document the control-send client");
  Expect(help.find("debug-run") != std::string::npos,
         "help text should document ad-hoc debug-run");
  Expect(help.find("socat") == std::string::npos,
         "help text must not carry the broken socat recipe");
  Expect(help.find("set-setting debug.enabled true") == std::string::npos,
         "the debug.enabled prelude is obsolete now that the channel auto-enables");
}

void TestManPageMatchesGenerator() {
  const std::filesystem::path repo_root =
      TestRoot().parent_path();
  const std::filesystem::path man_path = repo_root / "docs" / "microide.1";
  const std::string committed = ReadFile(man_path);
  Expect(!committed.empty(), "docs/microide.1 should exist and be non-empty");
  Expect(committed == RenderManPage(),
         "docs/microide.1 is stale -- run tools/gen-man.sh to regenerate it");
}

void TestDocsHaveNoSocatRecipe() {
  const std::filesystem::path repo_root =
      TestRoot().parent_path();
  for (const std::filesystem::path& doc :
       {repo_root / "docs" / "microide.1",
        repo_root / "dev-docs" / "control" / "control-channel.md"}) {
    const std::string text = ReadFile(doc);
    Expect(!text.empty(), "doc should exist and be non-empty");
    Expect(text.find("socat") == std::string::npos,
           "doc must not carry the broken socat recipe");
    Expect(text.find("control-send") != std::string::npos,
           "doc should point at the control-send client");
  }
}

}

void RegisterControlProtocolTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ControlProtocol/ParseCommandRequest", TestParseCommandRequest);
  AddTest(tests, "ControlProtocol/ParseQueryRequest", TestParseQueryRequest);
  AddTest(tests, "ControlProtocol/ParseRejectsMalformed", TestParseRejectsMalformed);
  AddTest(tests, "ControlProtocol/SerializeResponseRoundTrips", TestSerializeResponseRoundTrips);
  AddTest(tests, "ControlProtocol/TextThatIsNotUtf8IsSentWithReplacementCharacters",
          TestTextThatIsNotUtf8IsSentWithReplacementCharacters);
  AddTest(tests, "ControlProtocol/OversizedResponseBecomesAnErrorReply", TestOversizedResponseBecomesAnErrorReply);
  AddTest(tests, "ControlProtocol/AnOversizedReplyNamesWhereItsBytesAre", TestAnOversizedReplyNamesWhereItsBytesAre);
  AddTest(tests, "ControlProtocol/HelpTextListsVerbsAndSpecKeys",
          TestHelpTextListsVerbsAndSpecKeys);
  AddTest(tests, "ControlProtocol/HelpTextLeadsWithControlSend",
          TestHelpTextLeadsWithControlSend);
  AddTest(tests, "ControlProtocol/ManPageMatchesGenerator", TestManPageMatchesGenerator);
  AddTest(tests, "ControlProtocol/DocsHaveNoSocatRecipe", TestDocsHaveNoSocatRecipe);
  AddTest(tests, "ControlProtocol/ResponseSurvivesItsOwnWireFormat",
          TestControlResponseSurvivesItsOwnWireFormat);
  AddTest(tests, "ControlProtocol/RequestParserIsTotal", TestControlRequestParserIsTotal);
}

}

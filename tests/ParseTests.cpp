#include "TestSupport.h"

#include <cmath>
#include <limits>

#include "util/Parse.h"

namespace microide::tests {
namespace {

void TestParseIntRejectsEmptyWhitespaceAndTrailingJunk() {
  Expect(!microide::util::ParseInt("").has_value(), "parse int should reject empty input");
  Expect(!microide::util::ParseInt(" 12").has_value(),
         "parse int should reject leading whitespace");
  Expect(!microide::util::ParseInt("12 ").has_value(),
         "parse int should reject trailing whitespace");
  Expect(!microide::util::ParseInt("12x").has_value(),
         "parse int should reject trailing junk");
}

void TestParseIntRejectsOverflow() {
  Expect(!microide::util::ParseInt("999999999999999999999").has_value(),
         "parse int should reject overflow");
}

void TestParseInt64ParsesSignedValues() {
  const auto parsed = microide::util::ParseInt64("-42");
  Expect(parsed.has_value() && *parsed == -42, "parse int64 should preserve signed values");
}

void TestParseSizeRejectsNegativeOverflowAndWhitespace() {
  Expect(!microide::util::ParseSize("-1").has_value(),
         "parse size should reject negative values");
  Expect(!microide::util::ParseSize("184467440737095516160").has_value(),
         "parse size should reject overflow");
  Expect(!microide::util::ParseSize("7 ").has_value(),
         "parse size should reject trailing whitespace");
}

void TestParseFloatParsesFiniteValuesAndRejectsInvalidInput() {
  const auto parsed = microide::util::ParseFloat("3.5");
  Expect(parsed.has_value() && std::fabs(*parsed - 3.5f) < 0.0001f,
         "parse float should decode finite decimal values");
  Expect(!microide::util::ParseFloat("").has_value(), "parse float should reject empty input");
  Expect(!microide::util::ParseFloat(" nan").has_value(),
         "parse float should reject leading whitespace");
  Expect(!microide::util::ParseFloat("nan").has_value(),
         "parse float should reject non-finite values");
  Expect(!microide::util::ParseFloat(" 3.5").has_value(),
         "parse float should reject leading whitespace before a finite value");
  Expect(!microide::util::ParseFloat("+3.5").has_value(),
         "parse float should reject a leading '+'");
  Expect(!microide::util::ParseFloat("0x1p4").has_value(),
         "parse float should reject hex-float notation");
  Expect(microide::util::ParseFloat("-3.5").has_value(),
         "parse float still accepts a leading '-'");
}

void TestParseRealAcceptsSubnormalsAndRejectsOverflow() {
  const auto tiny = microide::util::ParseDouble("1e-310");
  Expect(tiny.has_value() && *tiny > 0.0 && *tiny < 1e-300,
         "parse double should accept subnormal magnitudes");
  const auto tiny_float = microide::util::ParseFloat("1e-40");
  Expect(tiny_float.has_value() && *tiny_float > 0.0f,
         "parse float should accept subnormal magnitudes");
  Expect(!microide::util::ParseDouble("1e400").has_value(),
         "parse double should reject overflow to infinity");
  Expect(!microide::util::ParseFloat("1e400").has_value(),
         "parse float should reject overflow to infinity");
}

void TestParseRealTellsUnderflowFromOverflowByMagnitude() {
  const auto zero = microide::util::ParseDouble("1e-400");
  Expect(zero.has_value() && *zero == 0.0 && !std::signbit(*zero), "1e-400 underflows to +0");
  const auto negative_zero = microide::util::ParseDouble("-1E-400");
  Expect(negative_zero.has_value() && *negative_zero == 0.0 && std::signbit(*negative_zero),
         "-1E-400 underflows to -0");
  Expect(microide::util::ParseDouble("12345e-410") == 0.0, "a long mantissa with a far negative exponent underflows");
  Expect(microide::util::ParseDouble("0.000001e-400") == 0.0, "leading zeros after the point count toward underflow");
  Expect(!microide::util::ParseDouble("0.00001e405").has_value(),
         "leading zeros after the point do not hide an overflow");
  Expect(!microide::util::ParseDouble("123456789e305").has_value(), "integer digits count toward overflow");
  Expect(microide::util::ParseDouble("1e-99999999999999999999999") == 0.0,
         "an exponent past int64 still underflows to zero");
  Expect(!microide::util::ParseDouble("1e+99999999999999999999999").has_value(),
         "an exponent past int64 still overflows");
  Expect(microide::util::ParseFloat("1e-50") == 0.0f, "parse float underflows to zero");
  Expect(!microide::util::ParseFloat("-1e39").has_value(), "parse float rejects a negative overflow");
}

}

void RegisterParseTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Parse/RealTellsUnderflowFromOverflowByMagnitude",
          TestParseRealTellsUnderflowFromOverflowByMagnitude);
  AddTest(tests, "Parse/IntRejectsEmptyWhitespaceAndTrailingJunk",
          TestParseIntRejectsEmptyWhitespaceAndTrailingJunk);
  AddTest(tests, "Parse/IntRejectsOverflow", TestParseIntRejectsOverflow);
  AddTest(tests, "Parse/Int64ParsesSignedValues", TestParseInt64ParsesSignedValues);
  AddTest(tests, "Parse/SizeRejectsNegativeOverflowAndWhitespace",
          TestParseSizeRejectsNegativeOverflowAndWhitespace);
  AddTest(tests, "Parse/FloatParsesFiniteValuesAndRejectsInvalidInput",
          TestParseFloatParsesFiniteValuesAndRejectsInvalidInput);
  AddTest(tests, "Parse/RealAcceptsSubnormalsAndRejectsOverflow",
          TestParseRealAcceptsSubnormalsAndRejectsOverflow);
}

}

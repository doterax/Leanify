#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../log.h"
#include "../utils.h"
#include "../options.h"

// The document is minified token by token instead of being parsed into a DOM and dumped again: a DOM round trip
// reorders object keys, collapses duplicate keys and squeezes every number through a double, which is not lossless.
// nlohmann::json is only used to check that the input is valid JSON(C) before it is touched.

namespace {

// ---------------------------------------------------------------------------
// Exact (lossless) number rewriting
// ---------------------------------------------------------------------------

// A JSON number as an exact decimal: (-1)^negative * digits * 10^exponent, with |digits| free of leading and
// trailing zeros (empty for zero).
struct Decimal {
  bool negative = false;
  std::string digits;
  long long exponent = 0;
};

// |token| must be a valid JSON number (guaranteed by the validation in the constructor).
Decimal ParseDecimal(const std::string& token) {
  Decimal d;
  size_t i = 0;
  if (token[i] == '-') {
    d.negative = true;
    i++;
  }
  std::string mantissa;
  long long frac_digits = 0;
  for (; i < token.size() && isdigit(static_cast<unsigned char>(token[i])); i++)
    mantissa += token[i];
  if (i < token.size() && token[i] == '.') {
    for (i++; i < token.size() && isdigit(static_cast<unsigned char>(token[i])); i++) {
      mantissa += token[i];
      frac_digits++;
    }
  }
  long long exp = 0;
  if (i < token.size() && (token[i] == 'e' || token[i] == 'E')) {
    i++;
    bool exp_negative = false;
    if (token[i] == '+' || token[i] == '-')
      exp_negative = token[i++] == '-';
    for (; i < token.size(); i++) {
      // Saturate absurd exponents instead of overflowing; such numbers are left as they are anyway.
      if (exp < 1000000000LL)
        exp = exp * 10 + (token[i] - '0');
    }
    if (exp_negative)
      exp = -exp;
  }
  size_t first = mantissa.find_first_not_of('0');
  if (first == std::string::npos)
    return d;  // zero, keeps its sign
  size_t last = mantissa.find_last_not_of('0');
  d.digits = mantissa.substr(first, last - first + 1);
  d.exponent = exp - frac_digits + static_cast<long long>(mantissa.size() - 1 - last);
  return d;
}

// Shortest JSON spelling of an exact decimal. Candidates: plain decimal ("0.00012", "1200"), integer mantissa with
// exponent ("12e-5"), scientific ("1.2e-4"). Ties prefer the plain decimal.
std::string FormatDecimal(const Decimal& d) {
  const std::string sign = d.negative ? "-" : "";
  if (d.digits.empty())
    return sign + "0";

  const long long n = static_cast<long long>(d.digits.size());
  std::string best;
  // Plain decimal only when it stays reasonably short; otherwise it can never win.
  if (d.exponent >= 0 && d.exponent <= 40) {
    best = sign + d.digits + std::string(static_cast<size_t>(d.exponent), '0');
  } else if (d.exponent < 0 && -d.exponent <= 40 + n) {
    long long int_len = n + d.exponent;
    if (int_len > 0)
      best = sign + d.digits.substr(0, int_len) + "." + d.digits.substr(int_len);
    else
      best = sign + "0." + std::string(static_cast<size_t>(-int_len), '0') + d.digits;
  }
  auto consider = [&best](const std::string& s) {
    if (best.empty() || s.size() < best.size())
      best = s;
  };
  if (d.exponent != 0)
    consider(sign + d.digits + "e" + std::to_string(d.exponent));
  if (n > 1) {
    long long sci_exp = d.exponent + n - 1;
    std::string s = sign + d.digits.substr(0, 1) + "." + d.digits.substr(1);
    if (sci_exp != 0)
      s += "e" + std::to_string(sci_exp);
    consider(s);
  }
  return best;
}

bool IsIntegerToken(const std::string& token) {
  return token.find_first_of(".eE") == std::string::npos;
}

// ---------------------------------------------------------------------------
// Lossy number shortening
// ---------------------------------------------------------------------------

bool WithinTolerance(double x, double candidate, double tolerance) {
  // True relative tolerance: scale on the larger absolute value. If both are zero the error is zero too.
  const double scale = std::max(std::abs(x), std::abs(candidate));
  return scale == 0.0 || std::abs(x - candidate) <= tolerance * scale;
}

// Shortest spelling of a number within |tolerance| of |token|'s value, or |current| if none is shorter.
std::string ShortenWithinTolerance(const std::string& token, const std::string& current, double tolerance) {
  const double x = std::strtod(token.c_str(), nullptr);
  if (!std::isfinite(x))
    return current;

  std::string best = current;
  auto consider = [&best](const char* spelled) {
    std::string s = FormatDecimal(ParseDecimal(spelled));
    if (s.size() < best.size())
      best = s;
  };
  char buf[400];

  // 1. Rounding to an integer.
  const double ri = std::round(x);
  if (WithinTolerance(x, ri, tolerance)) {
    std::snprintf(buf, sizeof(buf), "%.0f", ri);
    consider(buf);
  }
  // 2. Fewest significant digits within the tolerance.
  for (int prec = 1; prec <= 17; prec++) {
    std::snprintf(buf, sizeof(buf), "%.*e", prec - 1, x);
    if (WithinTolerance(x, std::strtod(buf, nullptr), tolerance)) {
      consider(buf);
      break;
    }
  }
  return best;
}

// ---------------------------------------------------------------------------
// Minifier
// ---------------------------------------------------------------------------

bool IsJsonWhitespace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool IsNumberChar(char c) {
  return isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E';
}

// The shortest spelling of |number| (as FormatDecimal writes it) that typed parsers still read as a float: an
// integer-looking result gets ".0" or, when it ends in zeros, an exponent ("100" -> "1e2").
std::string KeepFloat(const std::string& number) {
  if (!IsIntegerToken(number))
    return number;
  std::string best = number + ".0";
  const size_t first_digit = number[0] == '-' ? 1 : 0;
  size_t digits_end = number.size();
  while (digits_end > first_digit + 1 && number[digits_end - 1] == '0')
    digits_end--;
  if (digits_end < number.size()) {
    std::string exponent = number.substr(0, digits_end) + "e" + std::to_string(number.size() - digits_end);
    if (exponent.size() < best.size())
      best = exponent;
  }
  return best;
}

std::string RewriteNumber(const std::string& token, double tolerance) {
  // Number types are kept: typed parsers (Python, Go, Rust, ...) read "1000" as an integer and "1e3" or "1.0" as a
  // float. So integer tokens are kept as they are, and a float token stays a float ("1.0" is not shortened to "1",
  // "100.0" becomes "1e2"). Only --json-lossy may round a float to an integer, when that is within the tolerance.
  if (IsIntegerToken(token))
    return token;
  std::string out = KeepFloat(FormatDecimal(ParseDecimal(token)));
  if (out.size() > token.size())
    out = token;
  if (tolerance > 0.0)
    out = ShortenWithinTolerance(token, out, tolerance);
  return out;
}

std::string Minify(const char* p, const char* end, double tolerance) {
  std::string out;
  out.reserve(end - p);
  // A UTF-8 BOM is not part of the data.
  if (end - p >= 3 && memcmp(p, "\xEF\xBB\xBF", 3) == 0)
    p += 3;
  while (p < end) {
    const char c = *p;
    if (IsJsonWhitespace(c)) {
      p++;
    } else if (c == '/' && p + 1 < end && p[1] == '/') {
      while (p < end && *p != '\n')
        p++;
    } else if (c == '/' && p + 1 < end && p[1] == '*') {
      static constexpr char kClose[] = "*/";
      const char* close = std::search(p + 2, end, kClose, kClose + 2);
      p = close == end ? end : close + 2;
    } else if (c == '"') {
      const char* start = p++;
      while (p < end && *p != '"') {
        if (*p == '\\')
          p++;
        p++;
      }
      p = std::min(p + 1, end);
      out.append(start, p);
    } else if (c == '-' || isdigit(static_cast<unsigned char>(c))) {
      const char* start = p;
      while (p < end && IsNumberChar(*p))
        p++;
      out += RewriteNumber(std::string(start, p), tolerance);
    } else {
      out += c;
      p++;
    }
  }
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Json class implementation
// ---------------------------------------------------------------------------

Json::Json(void* p, size_t s, int depth) : Format(p, s, depth) {
  // ignore_comments = true accepts // and /* */ style JSONC comments. accept() never throws: out-of-range numbers
  // such as 1e400 simply make the document "invalid", and it is then left untouched.
  const char* raw = reinterpret_cast<const char*>(fp_);
  is_valid_ = nlohmann::json::accept(raw, raw + size_, /*ignore_comments=*/true);
}

size_t Json::Leanify(size_t size_leanified /*= 0*/) {
  if (!is_valid_)
    return Format::Leanify(size_leanified);

  const char* raw = reinterpret_cast<const char*>(fp_);
  const std::string output = Minify(raw, raw + size_, GetOptions().json_lossy_tolerance);

  fp_ -= size_leanified;

  if (output.size() < size_) {
    VerbosePrint("JSON leanified: ", size_, " -> ", output.size());
    size_ = output.size();
    std::memcpy(fp_, output.data(), size_);
  } else {
    memmove(fp_, fp_ + size_leanified, size_);
  }

  return size_;
}

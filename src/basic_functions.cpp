#include "basic_catalog.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <regex>
#include <sstream>
#include <utility>

#include <huxerui/validation.h>

#include "date_time.h"
#include "specification/plural_rules.h"

namespace huxerui::a2ui::detail {
namespace {

FunctionResult Validation(bool valid) {
  return Json(Json::Object{{"valid", Json(valid)}});
}

std::string_view TextArgument(const Json& args, std::string_view key) {
  return String(Member(args, key));
}

double NumberArgument(const Json& args, std::string_view key, double fallback = 0) {
  return Member(args, key).Number().value_or(fallback);
}

FunctionExecution RequiredValue(const FunctionContext&, const Json& args) {
  const auto& value = Member(args, "value");
  if (const auto* text = value.String()) return Validation(Required{}(*text).status == ValidationStatus::Valid);
  return Validation(!value.IsNull() && (!value.Elements() || !value.Elements()->empty()) &&
                    (!value.Members() || !value.Members()->empty()));
}

FunctionExecution Length(const FunctionContext&, const Json& args) {
  const auto length = std::ranges::count_if(TextArgument(args, "value"), [](unsigned char c) {
    return (c & 0xc0) != 0x80;
  });
  return Validation(length >= NumberArgument(args, "min") &&
                    length <= NumberArgument(args, "max", std::numeric_limits<double>::infinity()));
}

FunctionExecution Numeric(const FunctionContext&, const Json& args) {
  const auto value = Member(args, "value").Number();
  return Validation(value && *value >= NumberArgument(args, "min", -std::numeric_limits<double>::infinity()) &&
                    *value <= NumberArgument(args, "max", std::numeric_limits<double>::infinity()));
}

FunctionExecution Email(const FunctionContext&, const Json& args) {
  return Validation(EmailAddress{}(TextArgument(args, "value")).status == ValidationStatus::Valid);
}

bool SafePattern(std::string_view pattern) {
  enum class GroupContent { Literal, ChoiceOrRepeat };
  std::vector<GroupContent> groups;
  std::size_t characters = 0;
  bool escaped = false;
  bool in_class = false;
  bool complex_group = false;
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    const auto c = pattern[i];
    if ((static_cast<unsigned char>(c) & 0xc0) != 0x80 && ++characters > 256) return false;
    if (escaped) {
      if ((c >= '1' && c <= '9') || c == 'k' || c == 'p' || c == 'P') return false;
      escaped = false;
      continue;
    }
    if (c == '\\') {
      escaped = true;
      continue;
    }
    if (c == '[') in_class = true;
    if (in_class) {
      if (c == ']') in_class = false;
      continue;
    }
    if (c == '(') {
      if (pattern.substr(i).starts_with("(?") && !pattern.substr(i).starts_with("(?:") &&
          !pattern.substr(i).starts_with("(?=") && !pattern.substr(i).starts_with("(?!")) return false;
      groups.push_back(GroupContent::Literal);
      if (pattern.substr(i).starts_with("(?")) i += 2;
    } else if (c == ')') {
      if (groups.empty()) return false;
      complex_group = groups.back() == GroupContent::ChoiceOrRepeat;
      groups.pop_back();
      if (complex_group && !groups.empty()) groups.back() = GroupContent::ChoiceOrRepeat;
    } else {
      const bool repeats = c == '*' || c == '+' || c == '?' || c == '{';
      if (repeats && complex_group) return false;
      if (!groups.empty() && (repeats || c == '|')) groups.back() = GroupContent::ChoiceOrRepeat;
      complex_group = false;
    }
  }
  return !escaped && !in_class && groups.empty();
}

std::wstring WideText(std::string_view utf8) {
  std::wstring value;
  for (std::size_t i = 0; i < utf8.size();) {
    const auto lead = static_cast<unsigned char>(utf8[i++]);
    unsigned code = lead;
    if (lead >= 0x80) {
      const int length = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
      code = lead & (0x7f >> length);
      for (int byte = 1; byte < length; ++byte) code = (code << 6) | (static_cast<unsigned char>(utf8[i++]) & 0x3f);
    }
    if constexpr (sizeof(wchar_t) == 2) {
      if (code >= 0x10000) {
        value += static_cast<wchar_t>(0xd800 + ((code - 0x10000) >> 10));
        value += static_cast<wchar_t>(0xdc00 + ((code - 0x10000) & 0x3ff));
        continue;
      }
    }
    value += static_cast<wchar_t>(code);
  }
  return value;
}

FunctionExecution Regex(const FunctionContext&, const Json& args) {
  const auto pattern = TextArgument(args, "pattern");
  const auto text = TextArgument(args, "value");
  if (!SafePattern(pattern) || text.size() > 8192) {
    return Validation(false);
  }
  try {
    const std::wregex expression(WideText(pattern), std::regex::ECMAScript);
    return Validation(std::regex_search(WideText(text), expression));
  } catch (const std::regex_error&) {
    return Validation(false);
  }
}

std::locale FormattingLocale(std::string_view language_tag) {
  std::string locale(language_tag);
  std::ranges::replace(locale, '-', '_');
  for (const auto& candidate : {locale + ".UTF-8", locale, std::string(language_tag)}) {
    try {
      return std::locale(candidate.c_str());
    } catch (const std::runtime_error&) {
    }
  }
  return std::locale::classic();
}

std::string NumberText(double value, int decimals, bool grouping, const std::locale& locale) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::fixed << std::setprecision(decimals) << value;
  auto text = out.str();
  const auto& punct = std::use_facet<std::numpunct<char>>(locale);
  const auto dot = text.find('.');
  if (dot != std::string::npos) text[dot] = punct.decimal_point();
  if (!grouping) return text;
  const auto groups = punct.grouping();
  const auto separator = groups.empty() ? ',' : punct.thousands_sep();
  const auto end = dot == std::string::npos ? text.size() : dot;
  const std::size_t first = text.starts_with('-') ? 1 : 0;
  auto cursor = end;
  std::size_t next = 0;
  while (cursor > first) {
    const auto length = groups.empty() ? 3 : static_cast<unsigned char>(groups[std::min(next, groups.size() - 1)]);
    if (length == 0 || length >= 127 || cursor - first <= static_cast<unsigned>(length)) break;
    cursor -= length;
    text.insert(cursor, 1, separator);
    ++next;
  }
  return text;
}

int Decimals(const Json& args, int fallback) {
  return static_cast<int>(std::clamp(NumberArgument(args, "decimals", fallback), 0.0, 20.0));
}

FunctionExecution FormatNumber(const Json& args, const std::locale& locale) {
  const auto value = NumberArgument(args, "value");
  const auto precision = Decimals(args, std::trunc(value) == value ? 0 : 2);
  return FunctionResult(Json(NumberText(value, precision, Member(args, "grouping").Boolean().value_or(true), locale)));
}

FunctionExecution FormatCurrency(const Json& args, const std::locale& locale) {
  const auto code = TextArgument(args, "currency");
  if (code.size() != 3 || !std::ranges::all_of(code, [](char c) { return c >= 'A' && c <= 'Z'; })) {
    return FunctionResult(FunctionError{"EXPRESSION_ERROR", "Expected a three-letter currency code"});
  }
  const auto& international = std::use_facet<std::moneypunct<char, true>>(locale);
  const auto& local = std::use_facet<std::moneypunct<char>>(locale);
  auto symbol = std::string(code) + " ";
  if (std::string_view(international.curr_symbol()).starts_with(code) && !local.curr_symbol().empty()) {
    symbol = local.curr_symbol();
  } else if (code == "USD") symbol = "$";
  else if (code == "EUR") symbol = "€";
  else if (code == "GBP") symbol = "£";
  else if (code == "JPY") symbol = "¥";
  const auto value = NumberArgument(args, "value");
  const auto precision = Decimals(args, code == "JPY" || code == "KRW" ? 0 : 2);
  auto amount = NumberText(std::abs(value), precision, Member(args, "grouping").Boolean().value_or(true), locale);
  return FunctionResult(Json((std::signbit(value) ? "-" : "") + symbol + amount));
}

std::string Padded(int value, std::size_t width = 2) {
  const auto text = std::to_string(value);
  return std::string(width > text.size() ? width - text.size() : 0, '0') + text;
}

std::optional<std::string> DateToken(char token, std::size_t width, const DateTime& value, const std::locale& locale) {
  using namespace std::chrono;
  const auto date = value.date.value_or(year(1970) / January / 1);
  const hh_mm_ss time(value.time.value_or(seconds(0)));
  std::tm calendar{};
  calendar.tm_mon = static_cast<int>(unsigned(date.month())) - 1;
  calendar.tm_wday = static_cast<int>(weekday(sys_days(date)).c_encoding());
  calendar.tm_hour = int(time.hours().count());
  const auto localized = [&](const char* pattern) {
    std::ostringstream result;
    result.imbue(locale);
    result << std::put_time(&calendar, pattern);
    return result.str();
  };
  switch (token) {
    case 'y': return width == 2 ? Padded(int(date.year()) % 100) : Padded(int(date.year()), width);
    case 'M':
      if (width >= 3) return localized(width == 3 ? "%b" : "%B");
      return Padded(unsigned(date.month()), width);
    case 'd': return Padded(unsigned(date.day()), width);
    case 'E': return localized(width >= 4 ? "%A" : "%a");
    case 'a': return localized("%p");
    case 'H': return Padded(calendar.tm_hour, width);
    case 'h': return Padded(calendar.tm_hour % 12 ? calendar.tm_hour % 12 : 12, width);
    case 'm': return Padded(int(time.minutes().count()), width);
    case 's': return Padded(int(time.seconds().count()), width);
    default: return {};
  }
}

FunctionExecution FormatDate(const Json& args, const std::locale& locale) {
  using namespace std::chrono;
  const auto& input = Member(args, "value");
  auto value = ParseDateTime(String(input));
  if (const auto numeric = input.Number(); numeric && std::abs(*numeric) < 253402300800000.0) {
    const sys_time<milliseconds> time(milliseconds(static_cast<std::int64_t>(*numeric)));
    const auto day = floor<days>(time);
    value = DateTime{year_month_day(day), duration_cast<seconds>(time - day), minutes(0)};
  }
  if (!value) return FunctionResult(FunctionError{"EXPRESSION_ERROR", "Invalid date value"});
  auto pattern = TextArgument(args, "format");
  bool literal = false;
  std::string result;
  while (!pattern.empty()) {
    const auto c = pattern.front();
    if (c == '\'') {
      pattern.remove_prefix(1);
      if (pattern.starts_with('\'')) {
        result += '\'';
        pattern.remove_prefix(1);
      } else {
        literal = !literal;
      }
      continue;
    }
    if (literal || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
      result += c;
      pattern.remove_prefix(1);
      continue;
    }
    const auto end = pattern.find_first_not_of(c);
    const auto width = end == std::string_view::npos ? pattern.size() : end;
    const auto formatted = DateToken(c, width, *value, locale);
    if (!formatted) return FunctionResult(FunctionError{"EXPRESSION_ERROR", "Unsupported date pattern token"});
    result += *formatted;
    pattern.remove_prefix(width);
  }
  if (literal) return FunctionResult(FunctionError{"EXPRESSION_ERROR", "Unterminated date pattern quote"});
  return FunctionResult(Json(result));
}

std::string_view TakeUntil(std::string_view& pattern, std::string_view delimiter) {
  const auto end = pattern.find(delimiter);
  const auto item = pattern.substr(0, end);
  pattern.remove_prefix(end == std::string_view::npos ? pattern.size() : end + delimiter.size());
  return item;
}

double RuleNumber(std::string_view text) {
  unsigned long value = 0;
  std::from_chars(text.data(), text.data() + text.size(), value);
  return static_cast<double>(value);
}

struct PluralOperands {
  double n;
  double i;
  double v;
  double f;
};

PluralOperands Operands(double value) {
  PluralOperands result{std::abs(value), std::floor(std::abs(value)), 0, 0};
  std::ostringstream digits;
  digits.imbue(std::locale::classic());
  digits << std::fixed << std::setprecision(12) << result.n - result.i;
  auto fraction = digits.str().substr(2);
  if (const auto last = fraction.find_last_not_of('0'); last != std::string::npos) {
    fraction.resize(last + 1);
    result.v = static_cast<double>(fraction.size());
    result.f = RuleNumber(fraction);
  }
  return result;
}

bool PluralRelation(std::string_view rule, const PluralOperands& value) {
  const auto operand = TakeUntil(rule, " ");
  auto number = operand == "n" ? value.n : operand == "i" ? value.i :
      operand == "v" || operand == "w" ? value.v : operand == "f" || operand == "t" ? value.f : 0;
  if (rule.starts_with("% ")) {
    rule.remove_prefix(2);
    number = std::fmod(number, RuleNumber(TakeUntil(rule, " ")));
  }
  const bool negate = TakeUntil(rule, " ") == "!=";
  bool hit = false;
  while (!rule.empty()) {
    auto range = TakeUntil(rule, ",");
    const auto start = RuleNumber(TakeUntil(range, ".."));
    const auto end = range.empty() ? start : RuleNumber(range);
    if (number >= start && number <= end && std::trunc(number) == number) hit = true;
  }
  return hit != negate;
}

std::string_view PluralCategory(std::string_view locale, double value) {
  const auto find = [](std::string_view tag) {
    return std::lower_bound(std::begin(cardinal_locales), std::end(cardinal_locales), tag,
        [](const CardinalRule& item, std::string_view key) { return item.locale < key; });
  };
  auto selected = find(locale);
  if (selected == std::end(cardinal_locales) || selected->locale != locale) {
    locale = locale.substr(0, locale.find('-'));
    selected = find(locale);
    if (selected == std::end(cardinal_locales) || selected->locale != locale) return "other";
  }
  auto clauses = cardinal_rules[selected->rule];
  const auto operands = Operands(value);
  while (!clauses.empty()) {
    auto alternatives = TakeUntil(clauses, ";");
    const auto category = TakeUntil(alternatives, ":");
    while (!alternatives.empty()) {
      auto conditions = TakeUntil(alternatives, " or ");
      bool matches = true;
      while (!conditions.empty()) matches = PluralRelation(TakeUntil(conditions, " and "), operands) && matches;
      if (matches) return category;
    }
  }
  return "other";
}

} // namespace

std::map<std::string, FunctionHandler, std::less<>> BasicFunctions(
    std::shared_ptr<const BasicCatalogServices> services) {
  const auto locale = FormattingLocale(services->locale.LanguageTag());
  return {
    {"required", RequiredValue},
    {"regex", Regex},
    {"length", Length},
    {"numeric", Numeric},
    {"email", Email},
    {"formatNumber", [locale](const FunctionContext&, const Json& args) { return FormatNumber(args, locale); }},
    {"formatCurrency", [locale](const FunctionContext&, const Json& args) { return FormatCurrency(args, locale); }},
    {"formatDate", [locale](const FunctionContext&, const Json& args) { return FormatDate(args, locale); }},
    {"pluralize", [services](const FunctionContext&, const Json& args) -> FunctionExecution {
      const auto category = PluralCategory(services->locale.LanguageTag(), NumberArgument(args, "value"));
      const auto* text = args.Find(category);
      return FunctionResult(text ? *text : Member(args, "other"));
    }},
    {"openUrl", [services](const FunctionContext&, const Json& args) -> FunctionExecution {
      const auto uri = Uri::Parse(TextArgument(args, "url"));
      if (!uri) return FunctionResult(FunctionError{"EXECUTION_ERROR", "URL is invalid"});
      return services->open_url(*uri);
    }},
    {"and", [](const FunctionContext&, const Json& args) -> FunctionExecution {
      return FunctionResult(Json(std::ranges::all_of(Elements(Member(args, "values")), CoerceBoolean)));
    }},
    {"or", [](const FunctionContext&, const Json& args) -> FunctionExecution {
      return FunctionResult(Json(std::ranges::any_of(Elements(Member(args, "values")), CoerceBoolean)));
    }},
    {"not", [](const FunctionContext&, const Json& args) -> FunctionExecution {
      return FunctionResult(Json(!CoerceBoolean(Member(args, "value"))));
    }},
  };
}

} // namespace huxerui::a2ui::detail

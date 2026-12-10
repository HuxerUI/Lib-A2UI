#include <huxerui/a2ui.h>

#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace huxerui::a2ui {
namespace {

bool IsUtf8(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    const auto lead = static_cast<unsigned char>(text[i++]);
    if (lead < 0x80) continue;
    const auto length = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (lead < 0xc2 || lead > 0xf4 || text.size() - i < static_cast<std::size_t>(length - 1)) return false;
    auto code = static_cast<unsigned>(lead & (0x7f >> length));
    for (int n = 1; n < length; ++n) {
      const auto next = static_cast<unsigned char>(text[i++]);
      if ((next & 0xc0) != 0x80) return false;
      code = (code << 6) | (next & 0x3f);
    }
    if ((length == 3 && code < 0x800) || (length == 4 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) return false;
  }
  return true;
}

void AppendUtf8(std::string& text, unsigned code) {
  if (code < 0x80) {
    text += static_cast<char>(code);
  } else if (code < 0x800) {
    text += static_cast<char>(0xc0 | (code >> 6));
    text += static_cast<char>(0x80 | (code & 0x3f));
  } else {
    if (code >= 0x10000) {
      text += static_cast<char>(0xf0 | (code >> 18));
      text += static_cast<char>(0x80 | ((code >> 12) & 0x3f));
    } else {
      text += static_cast<char>(0xe0 | (code >> 12));
    }
    text += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
    text += static_cast<char>(0x80 | (code & 0x3f));
  }
}

class Parser {
public:
  Parser(std::string_view text, std::size_t maximum_depth) : text_(text), maximum_depth_(maximum_depth) {}

  JsonValue Parse() {
    auto value = Value(0);
    Space();
    if (!text_.empty()) Fail();
    return value;
  }

private:
  [[noreturn]] static void Fail() {
    throw std::invalid_argument("Invalid JSON document");
  }

  void Space() {
    const auto first = text_.find_first_not_of(" \t\r\n");
    text_.remove_prefix(first == std::string_view::npos ? text_.size() : first);
  }

  bool Take(char c) {
    if (text_.empty() || text_.front() != c) return false;
    text_.remove_prefix(1);
    return true;
  }

  void Require(char c) {
    if (!Take(c)) Fail();
  }

  void Literal(std::string_view spelling) {
    if (!text_.starts_with(spelling)) Fail();
    text_.remove_prefix(spelling.size());
  }

  static bool Digit(char c) {
    return c >= '0' && c <= '9';
  }

  void Digits() {
    if (text_.empty() || !Digit(text_.front())) Fail();
    do {
      text_.remove_prefix(1);
    } while (!text_.empty() && Digit(text_.front()));
  }

  JsonValue Number() {
    const auto all = text_;
    const bool negative = Take('-');
    if (!Take('0')) Digits();
    const bool fraction = Take('.');
    if (fraction) Digits();
    const bool exponent = Take('e') || Take('E');
    if (exponent) {
      if (!Take('+')) Take('-');
      Digits();
    }
    const char* end = all.data() + (all.size() - text_.size());
    if (!fraction && !exponent) {
      if (negative) {
        std::int64_t number;
        const auto result = std::from_chars(all.data(), end, number);
        if (result.ec == std::errc{}) return JsonValue(number);
      } else {
        std::uint64_t number;
        const auto result = std::from_chars(all.data(), end, number);
        if (result.ec == std::errc{}) return JsonValue(number);
      }
    }
    double number;
    std::istringstream stream(std::string(all.data(), end));
    stream.imbue(std::locale::classic());
    if (!(stream >> number) || !stream.eof() || !std::isfinite(number)) Fail();
    return JsonValue(number);
  }

  unsigned Hex() {
    if (text_.size() < 4) Fail();
    unsigned code;
    const auto end = text_.data() + 4;
    const auto result = std::from_chars(text_.data(), end, code, 16);
    if (result.ec != std::errc{} || result.ptr != end) Fail();
    text_.remove_prefix(4);
    return code;
  }

  std::string String() {
    Require('"');
    std::string result;
    while (!text_.empty()) {
      const auto next = text_.front();
      text_.remove_prefix(1);
      if (next == '"') return result;
      if (static_cast<unsigned char>(next) < 0x20) Fail();
      if (next != '\\') {
        result += next;
        continue;
      }
      if (text_.empty()) Fail();
      const auto escape = text_.front();
      text_.remove_prefix(1);
      switch (escape) {
        case '"': case '\\': case '/': result += escape; break;
        case 'b': result += '\b'; break;
        case 'f': result += '\f'; break;
        case 'n': result += '\n'; break;
        case 'r': result += '\r'; break;
        case 't': result += '\t'; break;
        case 'u': {
          auto code = Hex();
          if (code >= 0xd800 && code <= 0xdbff) {
            Literal("\\u");
            const auto low = Hex();
            if (low < 0xdc00 || low > 0xdfff) Fail();
            code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
          } else if (code >= 0xdc00 && code <= 0xdfff) {
            Fail();
          }
          AppendUtf8(result, code);
          break;
        }
        default: Fail();
      }
    }
    Fail();
  }

  JsonValue Array(std::size_t depth) {
    JsonValue::Array result;
    Space();
    if (!Take(']')) {
      do {
        result.push_back(Value(depth));
        Space();
      } while (Take(','));
      Require(']');
    }
    return JsonValue(std::move(result));
  }

  JsonValue Object(std::size_t depth) {
    JsonValue::Object result;
    Space();
    if (!Take('}')) {
      do {
        Space();
        auto name = String();
        Space();
        Require(':');
        if (!result.emplace(std::move(name), Value(depth)).second) Fail();
        Space();
      } while (Take(','));
      Require('}');
    }
    return JsonValue(std::move(result));
  }

  JsonValue Value(std::size_t depth) {
    Space();
    if (text_.empty()) Fail();
    if (text_.front() == '{' || text_.front() == '[') {
      if (depth == maximum_depth_) Fail();
      if (Take('{')) return Object(depth + 1);
      Require('[');
      return Array(depth + 1);
    }
    if (text_.front() == '"') return JsonValue(String());
    if (text_.front() == 'n') {
      Literal("null");
      return {};
    }
    if (text_.front() == 't') {
      Literal("true");
      return JsonValue(true);
    }
    if (text_.front() == 'f') {
      Literal("false");
      return JsonValue(false);
    }
    return Number();
  }

  std::string_view text_;
  std::size_t maximum_depth_;
};

void AppendString(std::string& out, std::string_view text) {
  static constexpr char hex[] = "0123456789abcdef";
  out += '"';
  for (const auto c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (byte < 0x20) {
      out += "\\u00";
      out += hex[byte >> 4];
      out += hex[byte & 0xf];
    } else {
      out += c;
    }
  }
  out += '"';
}

template <class Number>
void AppendNumber(std::string& out, Number number) {
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof buffer, number);
  out.append(buffer, result.ptr);
}

void AppendNumber(std::string& out, double number) {
  std::ostringstream stream;
  stream.imbue(std::locale::classic());
  stream << std::setprecision(std::numeric_limits<double>::max_digits10) << number;
  out += stream.str();
}

void AppendValue(std::string& out, const JsonValue& value) {
  if (const auto* object = value.Members()) {
    out += '{';
    bool first = true;
    for (const auto& [key, entry] : *object) {
      if (!std::exchange(first, false)) out += ',';
      AppendString(out, key);
      out += ':';
      AppendValue(out, entry);
    }
    out += '}';
  } else if (const auto* array = value.Elements()) {
    out += '[';
    bool first = true;
    for (const auto& entry : *array) {
      if (!std::exchange(first, false)) out += ',';
      AppendValue(out, entry);
    }
    out += ']';
  } else if (const auto* text = value.String()) {
    AppendString(out, *text);
  } else if (const auto boolean = value.Boolean()) {
    out += *boolean ? "true" : "false";
  } else if (const auto integer = value.SignedInteger()) {
    AppendNumber(out, *integer);
  } else if (const auto positive = value.UnsignedInteger()) {
    AppendNumber(out, *positive);
  } else if (const auto number = value.Number()) {
    AppendNumber(out, *number);
  } else {
    out += "null";
  }
}

} // namespace

struct JsonValue::Storage {
  std::variant<bool, std::int64_t, std::uint64_t, double, std::string, Array, Object> value;

  template <class T>
  explicit Storage(T input) : value(std::move(input)) {}
};

JsonValue::JsonValue(bool value) : storage_(std::make_shared<Storage>(value)) {}

JsonValue::JsonValue(std::int64_t value) : storage_(std::make_shared<Storage>(value)) {}

JsonValue::JsonValue(std::uint64_t value) : storage_(std::make_shared<Storage>(value)) {}

JsonValue::JsonValue(double value) {
  if (!std::isfinite(value)) throw std::invalid_argument("JSON numbers must be finite");
  storage_ = std::make_shared<Storage>(value);
}

JsonValue::JsonValue(std::string_view value) {
  if (!IsUtf8(value)) throw std::invalid_argument("JSON strings must be UTF-8");
  storage_ = std::make_shared<Storage>(std::string(value));
}

JsonValue::JsonValue(const char* value)
    : JsonValue(value ? std::string_view(value) : throw std::invalid_argument("JSON string pointer is null")) {}

JsonValue::JsonValue(Array values) : storage_(std::make_shared<Storage>(std::move(values))) {}

JsonValue::JsonValue(Object members) {
  for (const auto& entry : members) {
    if (!IsUtf8(entry.first)) throw std::invalid_argument("JSON keys must be UTF-8");
  }
  storage_ = std::make_shared<Storage>(std::move(members));
}

JsonValue JsonValue::Parse(std::string_view text, std::size_t maximum_depth) {
  return Parser(text, maximum_depth).Parse();
}

std::string JsonValue::ToJson() const {
  std::string out;
  AppendValue(out, *this);
  return out;
}

bool JsonValue::IsNull() const noexcept {
  return !storage_;
}

std::optional<bool> JsonValue::Boolean() const noexcept {
  if (storage_) {
    if (const auto* value = std::get_if<bool>(&storage_->value)) return *value;
  }
  return {};
}

std::optional<std::int64_t> JsonValue::SignedInteger() const noexcept {
  if (storage_) {
    if (const auto* value = std::get_if<std::int64_t>(&storage_->value)) return *value;
    if (const auto* value = std::get_if<std::uint64_t>(&storage_->value);
        value && *value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      return static_cast<std::int64_t>(*value);
    }
  }
  return {};
}

std::optional<std::uint64_t> JsonValue::UnsignedInteger() const noexcept {
  if (storage_) {
    if (const auto* value = std::get_if<std::uint64_t>(&storage_->value)) return *value;
    if (const auto* value = std::get_if<std::int64_t>(&storage_->value); value && *value >= 0) {
      return static_cast<std::uint64_t>(*value);
    }
  }
  return {};
}

std::optional<double> JsonValue::Number() const noexcept {
  if (const auto value = SignedInteger()) return static_cast<double>(*value);
  if (const auto value = UnsignedInteger()) return static_cast<double>(*value);
  if (storage_) {
    if (const auto* value = std::get_if<double>(&storage_->value)) return *value;
  }
  return {};
}

const std::string* JsonValue::String() const noexcept {
  return storage_ ? std::get_if<std::string>(&storage_->value) : nullptr;
}

const JsonValue::Array* JsonValue::Elements() const noexcept {
  return storage_ ? std::get_if<Array>(&storage_->value) : nullptr;
}

const JsonValue::Object* JsonValue::Members() const noexcept {
  return storage_ ? std::get_if<Object>(&storage_->value) : nullptr;
}

const JsonValue* JsonValue::Find(std::string_view name) const noexcept {
  const auto* members = Members();
  if (!members) return nullptr;
  const auto found = members->find(name);
  return found == members->end() ? nullptr : &found->second;
}

bool JsonValue::operator==(const JsonValue& other) const {
  if (storage_ == other.storage_) return true;
  if (!storage_ || !other.storage_) return false;
  if (storage_->value.index() == other.storage_->value.index()) return storage_->value == other.storage_->value;
  if (const auto left = SignedInteger(); left && other.SignedInteger()) return left == other.SignedInteger();
  if (const auto left = UnsignedInteger(); left && other.UnsignedInteger()) return left == other.UnsignedInteger();
  const auto matches_integer = [](double number, const JsonValue& integer) {
    if (std::trunc(number) != number) return false;
    if (const auto exact = integer.SignedInteger()) {
      return number >= -0x1p63 && number < 0x1p63 && static_cast<std::int64_t>(number) == *exact;
    }
    if (const auto exact = integer.UnsignedInteger()) {
      return number >= 0 && number < 0x1p64 && static_cast<std::uint64_t>(number) == *exact;
    }
    return false;
  };
  if (const auto* left = std::get_if<double>(&storage_->value)) return matches_integer(*left, other);
  if (const auto* right = std::get_if<double>(&other.storage_->value)) return matches_integer(*right, *this);
  return false;
}

} // namespace huxerui::a2ui

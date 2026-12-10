#include "date_time.h"

#include <charconv>
#include <cstdio>

namespace huxerui::a2ui::detail {
namespace {

int Digits(std::string_view text, std::size_t start, std::size_t length) {
  if (start + length > text.size()) return -1;
  const auto digits = text.substr(start, length);
  if (digits.find_first_not_of("0123456789") != std::string_view::npos) return -1;
  int value = 0;
  const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
  return parsed.ec == std::errc{} ? value : -1;
}

} // namespace

std::optional<DateTime> ParseDateTime(std::string_view text) {
  using namespace std::chrono;
  DateTime value;
  if (text.size() >= 10 && text[4] == '-' && text[7] == '-') {
    const auto date = year(Digits(text, 0, 4)) / month(Digits(text, 5, 2)) / day(Digits(text, 8, 2));
    if (int(date.year()) < 0 || !date.ok()) return {};
    value.date = date;
    text.remove_prefix(10);
    if (text.empty()) return value;
    if (text.front() != 'T' && text.front() != 't') return {};
    text.remove_prefix(1);
  }
  if (text.size() < 5 || text[2] != ':') return {};
  const auto hour = Digits(text, 0, 2);
  const auto minute = Digits(text, 3, 2);
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return {};
  text.remove_prefix(5);
  auto second = 0;
  if (text.starts_with(':')) {
    second = Digits(text, 1, 2);
    if (second < 0 || second > 59) return {};
    text.remove_prefix(3);
    if (text.starts_with('.')) {
      text.remove_prefix(1);
      const auto end = text.find_first_not_of("0123456789");
      if (end == 0 || text.empty()) return {};
      text.remove_prefix(end == std::string_view::npos ? text.size() : end);
    }
  }
  value.time = hours(hour) + minutes(minute) + seconds(second);
  if (text.empty()) return value;
  if (text == "Z" || text == "z") {
    value.offset = minutes(0);
    return value;
  }
  if (text.size() != 6 || (text.front() != '+' && text.front() != '-') || text[3] != ':') return {};
  const auto offset_hours = Digits(text, 1, 2);
  const auto offset_minutes = Digits(text, 4, 2);
  if (offset_hours < 0 || offset_hours > 23 || offset_minutes < 0 || offset_minutes > 59) return {};
  value.offset = (text.front() == '-' ? -1 : 1) * (hours(offset_hours) + minutes(offset_minutes));
  return value;
}

std::string DateText(std::chrono::year_month_day date) {
  char text[32];
  std::snprintf(text, sizeof text, "%04d-%02u-%02u", int(date.year()), unsigned(date.month()), unsigned(date.day()));
  return text;
}

std::string TimeText(std::chrono::seconds time) {
  const std::chrono::hh_mm_ss parts(time);
  char text[32];
  std::snprintf(text, sizeof text, "%02d:%02d:%02d", int(parts.hours().count()), int(parts.minutes().count()),
                int(parts.seconds().count()));
  return text;
}

std::string DateTimeText(const DateTime& value) {
  std::string text;
  if (value.date) text = DateText(*value.date);
  if (!value.time) return text;
  if (value.date) text += 'T';
  text += TimeText(*value.time);
  if (value.offset) {
    const auto count = value.offset->count();
    if (count == 0) return text + 'Z';
    const auto magnitude = count < 0 ? -count : count;
    char suffix[24];
    std::snprintf(suffix, sizeof suffix, "%c%02d:%02d", count < 0 ? '-' : '+',
                  int(magnitude / 60), int(magnitude % 60));
    text += suffix;
  }
  return text;
}

} // namespace huxerui::a2ui::detail

#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace huxerui::a2ui::detail {

/// @brief Calendar date or local clock time, optionally with an offset from UTC.
struct DateTime {
  /// Calendar date when present in the component value.
  std::optional<std::chrono::year_month_day> date;
  /// Wall-clock time since local midnight, at whole-second precision.
  std::optional<std::chrono::seconds> time;
  /// Explicit UTC offset in minutes. An absent offset represents a local time with no specified offset.
  std::optional<std::chrono::minutes> offset;
};

/// @brief Parses an ISO 8601 date, time, or combined value used by the Basic Catalog.
/// @param text Date or time text. Fractional seconds are accepted and discarded.
/// @return The parsed fields, or no value for malformed or out-of-range input.
std::optional<DateTime> ParseDateTime(std::string_view text);

/// @brief Formats a calendar date for the Basic Catalog data model.
/// @param date Valid date to format.
/// @return The date in YYYY-MM-DD form.
std::string DateText(std::chrono::year_month_day date);

/// @brief Formats a wall-clock time for the Basic Catalog data model.
/// @param time Whole seconds since local midnight, in the range [0, 86400).
/// @return The time in HH:MM:SS form.
std::string TimeText(std::chrono::seconds time);

/// @brief Formats the date and time fields present in a Basic Catalog value.
/// @param value Local date or time with an optional explicit UTC offset.
/// @return The ISO 8601 text, including the offset when both an offset and time are present.
std::string DateTimeText(const DateTime& value);

} // namespace huxerui::a2ui::detail

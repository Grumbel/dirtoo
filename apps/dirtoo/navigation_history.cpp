// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "navigation_history.hpp"

#include <algorithm>

namespace dirtoo::app {

void NavigationHistory::push(const fs::Location& location, bool record, int leaving_scroll_y,
                             fs::Location trail_source)
{
  if (!record) {
    return;
  }
  if (index_ >= 0 && index_ < static_cast<int>(stack_.size())) {
    stack_[static_cast<std::size_t>(index_)].scroll_y = leaving_scroll_y;
  }
  if (index_ >= 0 && index_ + 1 < static_cast<int>(stack_.size())) {
    stack_.erase(stack_.begin() + index_ + 1, stack_.end());
  }
  if (stack_.empty() || stack_.back().location.as_url() != location.as_url()) {
    stack_.push_back(NavigationEntry{location, 0, std::move(trail_source)});
    index_ = static_cast<int>(stack_.size()) - 1;
  } else {
    index_ = static_cast<int>(stack_.size()) - 1;
    // Re-visiting the same URL as the tip: keep existing scroll snapshot.
  }
  remember_unique(location);
}

fs::Location NavigationHistory::previous_directory() const
{
  if (index_ < 0) {
    return {};
  }
  const auto current = stack_[index_].location.with_filter_and_search({}, {});
  for (int i = index_; i >= 0; --i) {
    const auto& entry = stack_[i];
    const auto directory = entry.location.with_filter_and_search({}, {});
    if (directory != current) {
      return directory;
    }
    if (!entry.trail_source.empty()) {
      return entry.trail_source;
    }
  }
  return {};
}

void NavigationHistory::set_current_trail_source(const fs::Location& location)
{
  if (index_ >= 0) {
    stack_[index_].trail_source = location.with_filter_and_search({}, {});
  }
}

void NavigationHistory::update_current_scroll(int scroll_y)
{
  if (index_ >= 0 && index_ < static_cast<int>(stack_.size())) {
    stack_[static_cast<std::size_t>(index_)].scroll_y = scroll_y;
  }
}

bool NavigationHistory::can_go_back() const noexcept
{
  return index_ > 0;
}

bool NavigationHistory::can_go_forward() const noexcept
{
  return index_ >= 0 && index_ + 1 < static_cast<int>(stack_.size());
}

std::optional<NavigationEntry> NavigationHistory::go_back()
{
  if (!can_go_back()) {
    return std::nullopt;
  }
  --index_;
  return stack_[static_cast<std::size_t>(index_)];
}

std::optional<NavigationEntry> NavigationHistory::go_forward()
{
  if (!can_go_forward()) {
    return std::nullopt;
  }
  ++index_;
  return stack_[static_cast<std::size_t>(index_)];
}

std::optional<NavigationEntry> NavigationHistory::go_to_index(int index)
{
  if (index < 0 || index >= static_cast<int>(stack_.size())) {
    return std::nullopt;
  }
  index_ = index;
  return stack_[static_cast<std::size_t>(index_)];
}

void NavigationHistory::set_unique_locations(std::vector<fs::Location> locations)
{
  unique_ = std::move(locations);
  if (unique_.size() > kUniqueCap) {
    unique_.erase(unique_.begin(), unique_.end() - static_cast<std::ptrdiff_t>(kUniqueCap));
  }
}

void NavigationHistory::clear()
{
  stack_.clear();
  index_ = -1;
  unique_.clear();
}

void NavigationHistory::remember_unique(const fs::Location& location)
{
  const auto url = location.as_url();
  unique_.erase(std::remove_if(unique_.begin(), unique_.end(),
                               [&](const fs::Location& l) { return l.as_url() == url; }),
                unique_.end());
  unique_.push_back(location);
  if (unique_.size() > kUniqueCap) {
    unique_.erase(unique_.begin(), unique_.end() - static_cast<std::ptrdiff_t>(kUniqueCap));
  }
}

} // namespace dirtoo::app

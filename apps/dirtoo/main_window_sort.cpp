// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"
#include "set_membership.hpp"
#include "sort_settings.hpp"

#include <QHeaderView>
#include "dirtoo/collection/file_collection.hpp"

#include <algorithm>
#include <unordered_map>

namespace dirtoo::app {

void MainWindow::request_async_sort()
{
  // Search paints an explicit visible list. A content filter must not take
  // that path: its finished handler ignores search sessions, so the click
  // would update the indicator and leave discovery order in place.
  if (search_session_.active) {
    flush_search_batch();
  } else if (filter_runs_on_worker()) {
    collection_.sort_items_only();
    request_async_filter(/*keep_previous_visible=*/true);
    return;
  }
  if (list_workers_.sort() == nullptr) {
    collection_.apply_sort();
    refresh_list_preserving_selection();
    set_view_stale(false);
    return;
  }
  const quint64 gen = list_workers_.next_sort_generation();
  auto items = collection_.items(); // copy
  const auto key = collection_.sorter().key();
  const bool asc = collection_.sorter().ascending();
  const bool dirs_first = collection_.sorter().directories_first();
  const quint32 seed = collection_.sorter().random_seed();
  QMetaObject::invokeMethod(list_workers_.sort(), "sort_items", Qt::QueuedConnection,
                            Q_ARG(std::vector<dirtoo::fs::FileInfo>, items),
                            Q_ARG(dirtoo::collection::SortKey, key), Q_ARG(bool, asc),
                            Q_ARG(bool, dirs_first), Q_ARG(quint32, seed), Q_ARG(quint64, gen));
}

void MainWindow::on_sort_finished(quint64 generation, std::vector<fs::FileInfo> items)
{
  if (generation != list_workers_.sort_generation()) {
    return;
  }
  if (search_session_.active) {
    // The worker sorted a snapshot. Hits that arrived while it ran stay in
    // arrival order after the sorted rows; replacing the collection with the
    // snapshot would drop them.
    std::unordered_map<std::string, std::size_t> rank;
    rank.reserve(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
      rank.emplace(items[i].path().string(), i);
    }
    auto current = collection_.items();
    const bool missing = std::ranges::any_of(current, [&](const fs::FileInfo& fi) {
      return !rank.contains(fi.path().string());
    });
    std::ranges::stable_sort(current, [&](const fs::FileInfo& a, const fs::FileInfo& b) {
      const auto ia = rank.find(a.path().string());
      const auto ib = rank.find(b.path().string());
      const auto ra = ia == rank.end() ? rank.size() : ia->second;
      const auto rb = ib == rank.end() ? rank.size() : ib->second;
      return ra < rb;
    });
    if (filter_runs_on_worker()) {
      auto visible = collection_.visible_items();
      std::ranges::stable_sort(visible, [&](const fs::FileInfo& a, const fs::FileInfo& b) {
        const auto ia = rank.find(a.path().string());
        const auto ib = rank.find(b.path().string());
        const auto ra = ia == rank.end() ? rank.size() : ia->second;
        const auto rb = ib == rank.end() ? rank.size() : ib->second;
        return ra < rb;
      });
      collection_.replace_visible(std::move(visible));
    } else {
      collection_.replace_items_sorted(std::move(current));
    }
    refresh_list_preserving_selection();
    set_view_stale(false);
    set_status(QStringLiteral("%1 items").arg(collection_.visible_items().size()));
    request_thumbnails_for_visible();
    if (missing) {
      if (search_controller_.is_running()) {
        search_session_.resort_when_idle = true;
      } else {
        request_async_sort();
      }
    }
    return;
  }
  // match_/filter and show_hidden stay; only item order changes.
  collection_.replace_items_sorted(std::move(items));
  refresh_list_preserving_selection();
  set_view_stale(false);
  set_status(QStringLiteral("%1 items").arg(collection_.visible_items().size()));
  request_thumbnails_for_visible();
  if (pending_nav_scroll_.has_value()) {
    apply_pending_nav_scroll();
    // Sort is the last layout for a normal directory load.
    pending_nav_scroll_.reset();
  }
}

void MainWindow::apply_sort_key(collection::SortKey key, bool toggle_if_same)
{
  if (toggle_if_same && sort_key_ == key) {
    sort_ascending_ = !sort_ascending_;
  } else {
    sort_key_ = key;
    sort_ascending_ = true;
  }
  collection_.sorter().set_key(key);
  if (key == collection::SortKey::Random) {
    collection_.sorter().reshuffle();  // choosing "Random" (again) deals a new order
  }
  collection_.sorter().set_ascending(sort_ascending_);
  {
    AppSettings s = load_settings();
    s.sort_key = sort_key_to_settings_string(sort_key_);
    s.sort_ascending = sort_ascending_;
    save_settings(s);
  }
  update_sort_toolbar_label();
  if (tree_view_ != nullptr && tree_view_->header() != nullptr) {
    tree_view_->header()->setSortIndicatorShown(true);
    // Map SortKey → visible FileListColumn for indicator when possible.
    int section = static_cast<int>(FileListColumn::Name);
    switch (key) {
    case collection::SortKey::Size:
      section = static_cast<int>(FileListColumn::Size);
      break;
    case collection::SortKey::Width:
      section = static_cast<int>(FileListColumn::Width);
      break;
    case collection::SortKey::Height:
      section = static_cast<int>(FileListColumn::Height);
      break;
    case collection::SortKey::Resolution:
      section = static_cast<int>(FileListColumn::Dimensions);
      break;
    case collection::SortKey::AspectRatio:
      section = static_cast<int>(FileListColumn::AspectRatio);
      break;
    case collection::SortKey::Framerate:
      section = static_cast<int>(FileListColumn::Framerate);
      break;
    case collection::SortKey::Duration:
      section = static_cast<int>(FileListColumn::Duration);
      break;
    case collection::SortKey::Modified:
      section = static_cast<int>(FileListColumn::Modified);
      break;
    case collection::SortKey::Type:
    case collection::SortKey::Extension:
      section = static_cast<int>(FileListColumn::Type);
      break;
    default:
      section = static_cast<int>(FileListColumn::Name);
      break;
    }
    tree_view_->header()->setSortIndicator(
        section, sort_ascending_ ? Qt::AscendingOrder : Qt::DescendingOrder);
  }
  request_async_sort();
}

void MainWindow::update_sort_toolbar_label()
{
  if (sort_toolbar_btn_ == nullptr) {
    return;
  }
  QString title = QStringLiteral("Name");
  switch (sort_key_) {
  case collection::SortKey::Size:
    title = QStringLiteral("Size");
    break;
  case collection::SortKey::Modified:
    title = QStringLiteral("Modified");
    break;
  case collection::SortKey::Type:
  case collection::SortKey::Extension:
    title = QStringLiteral("Type");
    break;
  case collection::SortKey::Width:
    title = QStringLiteral("Width");
    break;
  case collection::SortKey::Height:
    title = QStringLiteral("Height");
    break;
  case collection::SortKey::Resolution:
    title = QStringLiteral("Dimensions");
    break;
  case collection::SortKey::AspectRatio:
    title = QStringLiteral("Aspect");
    break;
  case collection::SortKey::Duration:
    title = QStringLiteral("Duration");
    break;
  case collection::SortKey::Framerate:
    title = QStringLiteral("FPS");
    break;
  case collection::SortKey::Random:
    title = QStringLiteral("Random");
    break;
  default:
    title = QStringLiteral("Name");
    break;
  }
  sort_toolbar_btn_->setText(title);
}

void MainWindow::on_header_clicked(int section)
{
  using collection::SortKey;
  SortKey key = SortKey::Name;
  switch (static_cast<FileListColumn>(section)) {
  case FileListColumn::Name:
    key = SortKey::Name;
    break;
  case FileListColumn::Size:
  case FileListColumn::ContentsSize:
    key = SortKey::Size;
    break;
  case FileListColumn::Width:
    key = SortKey::Width;
    break;
  case FileListColumn::Height:
    key = SortKey::Height;
    break;
  case FileListColumn::Dimensions:
    key = SortKey::Resolution; // width * height
    break;
  case FileListColumn::AspectRatio:
    key = SortKey::AspectRatio;
    break;
  case FileListColumn::Framerate:
    key = SortKey::Framerate;
    break;
  case FileListColumn::Duration:
    key = SortKey::Duration;
    break;
  case FileListColumn::Modified:
  case FileListColumn::Accessed:
  case FileListColumn::Changed:
  case FileListColumn::Birth:
    // Extra time columns share Modified sort until dedicated SortKeys exist.
    key = SortKey::Modified;
    break;
  case FileListColumn::Type:
    key = SortKey::Type;
    break;
  case FileListColumn::Count:
    return;
  }
  apply_sort_key(key, /*toggle_if_same=*/true);
}

} // namespace dirtoo::app

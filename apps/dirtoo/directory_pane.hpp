// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "dirtoo/fs/file_info.hpp"
#include "navigation_history.hpp"
#include "location_chrome.hpp"
#include "filter_search_chrome.hpp"
#include "view_zoom.hpp"
#include "file_view_stack.hpp"
#include "dirtoo/collection/file_collection.hpp"

#include <QModelIndex>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <optional>

class QLabel;

namespace dirtoo::app {

class QuickFilterBar;
class ThumbnailCoordinator;

enum class PaneLayout { Single, Tiled, Trail };

/// Secondary directory browser, with its own location and history in Tiled mode.
class DirectoryPane : public QWidget {
  Q_OBJECT

public:
  explicit DirectoryPane(QWidget* parent);
  ~DirectoryPane() override;
  void set_layout(PaneLayout layout, const fs::Location& current,
                  const fs::Location& previous);
  [[nodiscard]] PaneLayout layout_mode() const noexcept { return layout_; }
  void set_trail_location(const fs::Location& current, const fs::Location& previous);
  [[nodiscard]] std::optional<int> trail_target_y(const QWidget* relative_to) const;
  void set_show_hidden(bool show);
  void refresh();
  void focus_view();
  void set_filter_visible(bool visible);
  void focus_filter();
  void clear_filter();
  void select_all();
  [[nodiscard]] ViewMode view_mode() const noexcept { return view_mode_; }
  void set_view_mode(ViewMode mode);
  void zoom_by(int step);
  void change_caption_detail(int step);
  void sync_view_preferences(const FileViewStack& source, const FileListModel& model,
                             int padding, int spacing);
  [[nodiscard]] LocationChrome& location_chrome() { return location_chrome_; }
  [[nodiscard]] const fs::Location& location() const { return displayed_; }
  [[nodiscard]] const NavigationHistory& history() const { return tiled_history_; }
  void go_to_history(int index);
  void go_parent();
  void activate_directory(const fs::Location& location);

signals:
  void layout_changed(PaneLayout layout);
  void directory_changed();
  void trail_target_geometry_changed();
  void filter_help_requested();
  void context_menu_requested(const QPoint& global_pos, const fs::Location& location,
                              const std::vector<fs::FileInfo>& selection);
  void tag_chip_menu_requested(const QString& tag, const QPoint& global_pos,
                               const QModelIndex& index);
  void trail_source_changed(const fs::Location& location);
  void trail_directory_activated(const fs::Location& location);
  void file_activated(const fs::FileInfo& file, const fs::Location& directory);

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

private:
  void navigate_from_location_bar(const fs::Location& location);
  void navigate(const fs::Location& location);
  void display(const fs::Location& location);
  void start_load();
  void apply_filter();
  void resolve_location_input(std::function<fs::Location()> resolve);
  void activate(const QModelIndex& index, bool directory_only);
  void refresh_treemap();
  void request_thumbnails();
  void request_context_menu(const QPoint& global_pos, const QModelIndexList& indexes);

  PaneLayout layout_ = PaneLayout::Single;
  NavigationHistory tiled_history_;
  fs::Location displayed_;
  quint64 generation_ = 0;
  quint64 address_request_ = 0;
  bool loading_ = false;
  bool show_hidden_ = false;

  LocationChrome location_chrome_{this};
  FilterSearchChrome filter_chrome_{this};
  QuickFilterBar* quick_filter_bar_ = nullptr;
  QTimer filter_timer_;
  quint64 filter_revision_ = 0;
  bool filtering_ = false;
  QLabel* status_ = nullptr;
  collection::FileCollection collection_;
  FileListModel* model_ = nullptr;
  FileViewStack views_{};
  ViewMode view_mode_ = ViewMode::Detail;
  ViewZoom zoom_;
  int icon_padding_ = 0;
  int icon_spacing_ = 0;
  ThumbnailCoordinator* thumbnails_ = nullptr;
  QTimer* thumbnail_timer_ = nullptr;
  bool treemap_loading_ = false;
};

} // namespace dirtoo::app

// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "dirtoo/fs/file_info.hpp"
#include "navigation_history.hpp"
#include "file_view_stack.hpp"
#include "dirtoo/collection/file_collection.hpp"

#include <QWidget>

#include <functional>

class QLabel;
class QLineEdit;
class QTimer;
class QToolButton;

namespace dirtoo::app {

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
  void set_trail_location(const fs::Location& previous);
  void set_show_hidden(bool show);
  void refresh();
  void focus_view();
  void sync_presentation(ViewMode mode, const FileViewStack& source,
                         const FileListModel& model);

signals:
  void layout_changed(PaneLayout layout);
  void trail_directory_activated(const fs::Location& location);
  void file_activated(const fs::FileInfo& file, const fs::Location& directory);

private:
  void navigate(const fs::Location& location);
  void display(const fs::Location& location);
  void start_load();
  void resolve_tiled_location(std::function<fs::Location()> resolve);
  void activate(const QModelIndex& index, bool directory_only);
  void activate_directory(const fs::Location& location);
  void refresh_treemap();
  void request_thumbnails();

  PaneLayout layout_ = PaneLayout::Single;
  NavigationHistory tiled_history_;
  fs::Location displayed_;
  quint64 generation_ = 0;
  quint64 address_request_ = 0;
  bool loading_ = false;
  bool show_hidden_ = false;

  QWidget* controls_ = nullptr;
  QToolButton* back_ = nullptr;
  QToolButton* forward_ = nullptr;
  QToolButton* up_ = nullptr;
  QLineEdit* address_ = nullptr;
  QLabel* status_ = nullptr;
  collection::FileCollection collection_;
  FileListModel* model_ = nullptr;
  FileViewStack views_{};
  ViewMode view_mode_ = ViewMode::Detail;
  ThumbnailCoordinator* thumbnails_ = nullptr;
  QTimer* thumbnail_timer_ = nullptr;
  bool treemap_loading_ = false;
};

} // namespace dirtoo::app

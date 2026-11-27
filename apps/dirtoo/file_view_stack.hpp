// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "view_mode.hpp"

#include <QStackedWidget>

#include <cstddef>
#include <vector>

class QLabel;
class QListView;
class QTreeView;
class QWidget;

namespace dirtoo::fs { class Location; }

namespace dirtoo::app {

class FileListModel;
struct ViewZoom;
class GraphicsFileView;
class TreemapView;

class FileViewPages : public QStackedWidget {
public:
  explicit FileViewPages(QWidget* parent);
  void show_loading(const fs::Location& location);
  void set_loading_progress(int entries_seen);
  void hide_loading();

protected:
  void resizeEvent(QResizeEvent* event) override;

private:
  QWidget* loading_page_;
  QLabel* loading_location_;
  QLabel* loading_progress_;
};

/// The same file presentation widgets are used by each directory pane.
struct FileViewStack {
  FileViewPages* stack;
  QTreeView* detail;
  QListView* list;
  GraphicsFileView* icons;
  TreemapView* treemap;

  [[nodiscard]] static FileViewStack create(QWidget* parent, FileListModel* model);
  void select(ViewMode mode) const;
  void apply_zoom(ViewMode mode, const ViewZoom& zoom, FileListModel* model,
                  int padding, int spacing) const;
  [[nodiscard]] std::vector<int> viewport_rows(ViewMode mode, std::size_t count) const;
};

} // namespace dirtoo::app

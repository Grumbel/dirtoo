// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "view_mode.hpp"

#include <cstddef>
#include <vector>

class QListView;
class QStackedWidget;
class QTreeView;
class QWidget;

namespace dirtoo::app {

class FileListModel;
struct ViewZoom;
class GraphicsFileView;
class TreemapView;

/// The same file presentation widgets are used by each directory pane.
struct FileViewStack {
  QStackedWidget* stack;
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

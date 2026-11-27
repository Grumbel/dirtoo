// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "file_view_stack.hpp"

#include "file_item_delegate.hpp"
#include "file_list_model.hpp"
#include "file_views.hpp"
#include "graphics_file_view.hpp"
#include "treemap_view.hpp"

#include <QHeaderView>
#include <QSet>

#include <algorithm>
#include <numeric>
#include <QStackedWidget>

namespace dirtoo::app {

FileViewStack FileViewStack::create(QWidget* parent, FileListModel* model)
{
  auto* stack = new QStackedWidget(parent);

  auto* detail = new FileTreeView(stack);
  detail->setModel(model);
  detail->setFrameShape(QFrame::NoFrame);
  detail->setRootIsDecorated(false);
  // Prefer uniform heights for large-dir scroll cost; toggle off when group/time-gap
  // separators need variable row height (see update_detail_row_heights).
  detail->setUniformRowHeights(true);
  detail->setAlternatingRowColors(true);
  detail->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  detail->setSelectionMode(QAbstractItemView::ExtendedSelection);
  detail->setSelectionBehavior(QAbstractItemView::SelectRows);
  detail->setSortingEnabled(false);
  detail->setItemDelegate(new FileItemDelegate(model, detail));
  detail->setContextMenuPolicy(Qt::CustomContextMenu);
  detail->setDragEnabled(true);
  detail->setAcceptDrops(true);
  detail->viewport()->setAcceptDrops(true);
  detail->setDropIndicatorShown(true);
  detail->setDragDropMode(QAbstractItemView::DragDrop);
  detail->setDefaultDropAction(Qt::CopyAction);
  detail->setDragDropOverwriteMode(false);
  detail->setIconSize(QSize(32, 32));
  detail->header()->setStretchLastSection(true);
  detail->header()->setSectionsClickable(true);
  detail->header()->setSortIndicatorShown(true);
  detail->setColumnWidth(0, 320);
  detail->setColumnWidth(1, 100);
  detail->setColumnWidth(2, 160);

  auto* list = new FileListView(stack);
  list->setModel(model);
  list->setFrameShape(QFrame::NoFrame);
  list->setViewMode(QListView::IconMode);
  list->setResizeMode(QListView::Adjust);
  list->setMovement(QListView::Static);
  list->setUniformItemSizes(true);

  list->setWordWrap(true);
  list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  list->setItemDelegate(new FileItemDelegate(model, list));
  list->setContextMenuPolicy(Qt::CustomContextMenu);
  list->setDragEnabled(true);
  list->setAcceptDrops(true);
  list->viewport()->setAcceptDrops(true);
  list->setDropIndicatorShown(true);
  list->setDragDropMode(QAbstractItemView::DragDrop);
  list->setDefaultDropAction(Qt::CopyAction);
  list->setDragDropOverwriteMode(false);

  auto* icons = new GraphicsFileView(stack);
  icons->set_model(model);
  icons->setFrameShape(QFrame::NoFrame);

  auto* treemap = new TreemapView(stack);
  treemap->set_thumbnail_model(model);

  for (auto* view : {static_cast<QWidget*>(detail), static_cast<QWidget*>(list),
                     static_cast<QWidget*>(icons), static_cast<QWidget*>(treemap)}) {
    stack->addWidget(view);
  }
  return {stack, detail, list, icons, treemap};
}

void FileViewStack::select(ViewMode mode) const
{
  switch (mode) {
  case ViewMode::Detail:
    stack->setCurrentWidget(detail);
    break;
  case ViewMode::List:
    stack->setCurrentWidget(list);
    break;
  case ViewMode::Icons:
  case ViewMode::RelativeIcons:
    stack->setCurrentWidget(icons);
    break;
  case ViewMode::Treemap:
    stack->setCurrentWidget(treemap);
    break;
  }
}

std::vector<int> FileViewStack::viewport_rows(ViewMode mode, std::size_t count) const
{
  if (mode == ViewMode::Treemap) {
    std::vector<int> rows(count);
    std::iota(rows.begin(), rows.end(), 0);
    return rows;
  }
  if (mode == ViewMode::Icons || mode == ViewMode::RelativeIcons) {
    return icons->viewport_model_rows();
  }

  QAbstractItemView* view = mode == ViewMode::Detail
                                ? static_cast<QAbstractItemView*>(detail)
                                : list;
  std::vector<int> rows;
  const QRect vp = view->viewport()->rect();
  QSet<int> row_set;
  int step_y = 24;
  int step_x = vp.width();
  if (mode == ViewMode::List && list != nullptr) {
    const QSize grid = list->gridSize();
    step_x = std::max(48, grid.width() > 0 ? grid.width() : 180);
    step_y = std::max(16, grid.height() > 0 ? grid.height() : 24);
  } else {
    const int hint = view->sizeHintForRow(0);
    step_y = std::max(8, hint > 0 ? hint : 24);
    step_x = std::max(64, vp.width() / 4);
  }
  for (int x = 4; x < vp.width() + step_x; x += step_x) {
    const int sx = std::min(x, std::max(0, vp.width() - 4));
    for (int y = 4; y < vp.height() + step_y; y += step_y) {
      const int sy = std::min(y, std::max(0, vp.height() - 4));
      const QModelIndex idx = view->indexAt(QPoint(sx, sy));
      if (idx.isValid()) {
        row_set.insert(idx.row());
      }
    }
  }
  if (row_set.isEmpty()) {
    const QModelIndex top = view->indexAt(vp.topLeft() + QPoint(4, 4));
    const QModelIndex bot = view->indexAt(vp.bottomLeft() + QPoint(4, -4));
    if (top.isValid()) {
      row_set.insert(top.row());
    }
    if (bot.isValid()) {
      row_set.insert(bot.row());
    }
  }
  rows.assign(row_set.begin(), row_set.end());
  std::sort(rows.begin(), rows.end());
  return rows;
}

} // namespace dirtoo::app

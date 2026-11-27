// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "file_view_stack.hpp"

#include "dirtoo/fs/location.hpp"
#include "file_item_delegate.hpp"
#include "file_list_model.hpp"
#include "file_views.hpp"
#include "graphics_file_view.hpp"
#include "treemap_view.hpp"
#include "view_zoom.hpp"

#include <QHeaderView>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>
#include <QSet>

#include <algorithm>
#include <numeric>

namespace dirtoo::app {

FileViewPages::FileViewPages(QWidget* parent)
  : QStackedWidget(parent),
    loading_page_(new QWidget(this)),
    loading_location_(new QLabel(loading_page_)),
    loading_progress_(new QLabel(loading_page_))
{
  loading_page_->setBackgroundRole(QPalette::Base);
  loading_page_->setAutoFillBackground(true);

  auto* title = new QLabel(tr("Loading…"), loading_page_);
  auto font = title->font();
  if (font.pixelSize() > 0) {
    font.setPixelSize(font.pixelSize() * 3 / 2);
  } else {
    font.setPointSizeF(font.pointSizeF() * 1.5);
  }
  font.setBold(true);
  title->setFont(font);

  for (auto* label : {title, loading_location_, loading_progress_}) {
    label->setAlignment(Qt::AlignCenter);
    label->setForegroundRole(QPalette::Text);
  }
  loading_location_->setTextFormat(Qt::PlainText);
  loading_location_->setWordWrap(true);
  loading_location_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

  auto* progress = new QProgressBar(loading_page_);
  progress->setRange(0, 0);
  progress->setTextVisible(false);
  progress->setMaximumWidth(200);

  auto* layout = new QVBoxLayout(loading_page_);
  layout->setContentsMargins(16, 12, 16, 12);
  layout->setSpacing(8);
  layout->addStretch();
  layout->addWidget(title);
  layout->addWidget(loading_location_);
  layout->addWidget(progress, 0, Qt::AlignHCenter);
  layout->addWidget(loading_progress_);
  layout->addStretch();

  // Keep the selected file view and its focus while the loading page covers it.
  loading_page_->hide();
  connect(this, &QStackedWidget::currentChanged, loading_page_, &QWidget::raise);
}

void FileViewPages::show_loading(const fs::Location& location)
{
  loading_location_->setText(QString::fromStdString(
      location.is_file() ? location.as_path().string()
                         : location.with_filter_and_search({}, {}).as_url()));
  loading_progress_->clear();
  loading_page_->setGeometry(contentsRect());
  loading_page_->raise();
  loading_page_->show();
}

void FileViewPages::set_loading_progress(int entries_seen)
{
  if (!loading_page_->isHidden()) {
    loading_progress_->setText(tr("%1 entries read").arg(entries_seen));
  }
}

void FileViewPages::hide_loading()
{
  loading_page_->hide();
}

void FileViewPages::resizeEvent(QResizeEvent* event)
{
  QStackedWidget::resizeEvent(event);
  loading_page_->setGeometry(contentsRect());
}

FileViewStack FileViewStack::create(QWidget* parent, FileListModel* model)
{
  auto* stack = new FileViewPages(parent);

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

void FileViewStack::apply_zoom(ViewMode mode, const ViewZoom& zoom, FileListModel* model,
                               int padding, int spacing) const
{
  if (mode == ViewMode::List) {
    // Windows 95 Explorer "List" view: small icon left of filename, columns
    // filled top-to-bottom then left-to-right.
    static constexpr int kSmall[] = {16, 24, 32, 48, 64, 96, 128};
    const int zi = std::clamp(zoom.list, 0, static_cast<int>(std::size(kSmall)) - 1);
    const int size = kSmall[zi];
    list->setViewMode(QListView::ListMode);
    list->setFlow(QListView::TopToBottom);
    list->setWrapping(true);
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Static);
    list->setUniformItemSizes(true);
    list->setWordWrap(false);
    list->setIconSize(QSize(size, size));
    list->setSpacing(2);
    // Row a little taller than the icon/filename; column wide enough for a name.
    // Wider columns so long basenames are less often elided in multi-column List.
    const int row_h = std::max(size, 16) + 8;
    const int col_w = std::max(size + 12 + 200, 220);
    list->setGridSize(QSize(col_w, row_h));
    if (model != nullptr) {
      // List layout: Decoration left, DisplayRole text to the right (not under icon).
      model->set_icon_style(false);
      model->set_icon_detail_level(1);
    }
    return;
  }

  if (mode == ViewMode::Detail) {
    static constexpr int kDetail[] = {16, 24, 32, 48, 64, 96, 128};
    const int zi = std::clamp(zoom.detail, 0, static_cast<int>(std::size(kDetail)) - 1);
    const int size = kDetail[zi];
    if (detail != nullptr) {
      detail->setIconSize(QSize(size, size));
    }
    return;
  }

  const int size = ViewZoom::kIconLevels[std::clamp(zoom.icons, 0, static_cast<int>(std::size(ViewZoom::kIconLevels)) - 1)];
  if (mode == ViewMode::Icons || mode == ViewMode::RelativeIcons) {
    list->setViewMode(QListView::IconMode);
    list->setFlow(QListView::LeftToRight);
    list->setWrapping(true);
    list->setResizeMode(QListView::Adjust);
    list->setUniformItemSizes(true);
  }
  list->setIconSize(QSize(size, size));
  // Match Python IconMode: tile = thumbnail size + 16px per caption line.
  // Image owns the full tile width; spacing is only the gap *between* tiles.
  const int text_rows = model != nullptr ? model->icon_text_rows() : 1;
  constexpr int kLineH = 16;
  constexpr int kCaptionPad = 4; // top of caption strip under the image
  const int caption_h = text_rows > 0 ? (kCaptionPad + text_rows * kLineH) : 0;
  // Optional extra width for long captions only (does not shrink the image band).
  // Prefer 0 so the square thumb can fill the tile edge-to-edge.
  const int pad = std::clamp(padding, 0, 240);
  const int gap = std::clamp(spacing, 0, 48);
  const int cell_w = std::max(size + pad, 48);
  const int cell_h = size + caption_h;
  list->setGridSize(QSize(cell_w, cell_h));
  list->setSpacing(gap);
  if (icons != nullptr) {
    icons->set_tile_size(QSize(cell_w, cell_h));
    icons->set_compact(false);
    icons->set_relative_size(mode == ViewMode::RelativeIcons);
    icons->relayout();
  }
  const int detail_size = std::max(16, size / 4);
  detail->setIconSize(QSize(detail_size, detail_size));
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

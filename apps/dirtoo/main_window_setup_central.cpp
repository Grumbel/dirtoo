// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"

#include "directory_pane.hpp"
#include "icon_tile_paint.hpp"
#include "size_format.hpp"
#include "set_paint.hpp"

#include "badge_icons.hpp"
#include "location_icons.hpp"
#include "location_url.hpp"
#include "location_menu_helpers.hpp"
#include "file_views.hpp"
#include "file_view_stack.hpp"
#include "file_context_menu.hpp"
#include "file_item_delegate.hpp"
#include "devices_controller.hpp"
#include "about_dialog.hpp"
#include "open_history.hpp"
#include "opened_files_store.hpp"
#include "operations_history.hpp"
#include "preferences_dialog.hpp"
#include "open_with.hpp"
#include <QActionGroup>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenuBar>
#include <QPointer>
#include <QScrollBar>
#include <QStackedWidget>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>
#include <QKeySequence>
#include <QPushButton>

namespace dirtoo::app {
namespace {

class TrailSplitterHandle : public QSplitterHandle {
public:
  explicit TrailSplitterHandle(QSplitter* splitter)
      : QSplitterHandle(Qt::Horizontal, splitter)
  {}

  QPointer<DirectoryPane> pane;

protected:
  void paintEvent(QPaintEvent* event) override
  {
    QSplitterHandle::paintEvent(event);
    if (pane != nullptr) {
      if (const auto y = pane->trail_target_y(this)) {
        QPainter painter(this);
        paint_trail_arrow(&painter, QPointF(width() / 2.0, *y), 12,
                          palette().color(QPalette::Highlight),
                          palette().color(QPalette::HighlightedText));
      }
    }
  }
};

class TrailSplitter : public QSplitter {
public:
  explicit TrailSplitter(QWidget* parent) : QSplitter(Qt::Horizontal, parent) {}

protected:
  QSplitterHandle* createHandle() override { return new TrailSplitterHandle(this); }
};

} // namespace

void MainWindow::setup_central_ui()
{
  auto* central = new QWidget(this);
  auto* central_layout = new QHBoxLayout(central);
  central_layout->setContentsMargins(0, 0, 0, 0);
  central_layout->setSpacing(0);

  main_splitter_ = new QSplitter(Qt::Horizontal, central);
  main_splitter_->setChildrenCollapsible(false);

  // Left: directory tree sidebar (chrome owned by SidebarController).
  auto* sidebar_host = sidebar_.create(main_splitter_);
  rebuild_sidebar_places();
  sidebar_.set_open_path_handler([this](const QString& path) {
    open_location(fs::Location::from_path(std::filesystem::path(path.toStdString())), true);
  });
  devices_.attach(sidebar_.devices_list(), this);
  connect(&devices_, &DevicesController::open_path, this, [this](const QString& path) {
    open_location(fs::Location::from_path(std::filesystem::path(path.toStdString())), true);
  });
  // set_status has optional timeout_ms; PMF would bind the 2-arg form and
  // fail Qt's signal/slot arity check against status_message(QString).
  connect(&devices_, &DevicesController::status_message, this,
          [this](const QString& text) { set_status(text); });
  devices_.refresh();

  main_splitter_->addWidget(sidebar_host);

  auto* pane_splitter = new TrailSplitter(main_splitter_);
  pane_splitter->setChildrenCollapsible(false);
  const auto add_indicator = [](QVBoxLayout* column) {
    auto* line = new QWidget(column->parentWidget());
    line->setFixedHeight(3);
    line->setBackgroundRole(QPalette::Highlight);
    column->addWidget(line);
    return line;
  };

  auto* left = new QWidget(pane_splitter);
  auto* left_layout = new QVBoxLayout(left);
  left_layout->setContentsMargins(0, 0, 0, 0);
  left_layout->setSpacing(0);
  auto* left_indicator = add_indicator(left_layout);
  directory_pane_ = new DirectoryPane(left);
  left_layout->addWidget(directory_pane_, 1);
  pane_splitter->addWidget(left);

  // Right: existing chrome + file views.
  auto* right = new QWidget(pane_splitter);
  auto* layout = new QVBoxLayout(right);
  // Flush to window edges so the view scrollbar sits on the window border
  // (dirtoo-py form margins are 0).
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto* right_indicator = add_indicator(layout);
  right_indicator->hide();

  const auto mark_left = [this, left_line = QPointer(left_indicator), right_indicator](bool active) {
    if (left_line) {
      left_line->setAutoFillBackground(active);
      right_indicator->setAutoFillBackground(!active);
      if (left_pane_active_ != active) {
        left_pane_active_ = active;
        sync_view_actions();
        update_history_actions();
      }
    }
  };
  const auto focus_in = [](QWidget* pane, QWidget* focus) {
    return focus && (focus == pane || pane->isAncestorOf(focus));
  };

  connect(directory_pane_, &DirectoryPane::layout_changed, right_indicator,
          [this, left, right_indicator, focus_in, mark_left](PaneLayout mode) {
            left->setVisible(mode != PaneLayout::Single);
            right_indicator->setVisible(mode != PaneLayout::Single);
            mark_left(mode != PaneLayout::Single && focus_in(left, QApplication::focusWidget()));
            update_history_actions();
          });
  connect(qApp, &QApplication::focusChanged, right_indicator,
          [left = QPointer(left), right = QPointer(right),
           pane = QPointer(directory_pane_), focus_in, mark_left](QWidget*, QWidget* focus) {
            if (!left || !right || !pane || pane->layout_mode() == PaneLayout::Single) {
              return;
            }
            if (focus_in(left, focus)) {
              mark_left(true);
            } else if (focus_in(right, focus)) {
              mark_left(false);
            }
          });

  {
  location_stack_host_ = location_chrome_.create_bar(central);
  location_chrome_.setup_completion();
  connect(&location_chrome_, &LocationChrome::location_activated, this,
          &MainWindow::on_breadcrumb_location);
  connect(&location_chrome_, &LocationChrome::location_activated_new_window, this,
          &MainWindow::on_breadcrumb_location_new_window);
  connect(&location_chrome_, &LocationChrome::path_entered, this, &MainWindow::on_location_entered);
  connect(&location_chrome_, &LocationChrome::urls_dropped, this, &MainWindow::on_breadcrumb_drop);
  connect(&location_chrome_, &LocationChrome::query_indicator_activated, this,
          [this] {
            show_filter_act_->setChecked(true);
            filter_search_.set_filter_visible(true);
            filter_search_.focus_filter(Qt::ShortcutFocusReason);
          });
  connect(&location_chrome_, &LocationChrome::bookmark_clicked, this,
          &MainWindow::on_toggle_bookmark);
  layout->addWidget(location_stack_host_);
  }

  // Search row: chrome owned by FilterSearchChrome (same expression language + Help).
  {
  auto* search_row = filter_search_.create_search_row(central);
  if (auto* edit = filter_search_.search_edit()) {
    edit->installEventFilter(this);
  }
  connect(&filter_search_, &FilterSearchChrome::search_submitted, this,
          &MainWindow::on_search_submitted);
  connect(&filter_search_, &FilterSearchChrome::help_requested, this,
          &MainWindow::on_show_filter_help);
  layout->addWidget(search_row);
  }

  message_area_ = new MessageArea(central);
  layout->addWidget(message_area_);

  model_ = new FileListModel(this);
  model_->set_icon_detail_level(3);
  dirtoo::filter::MediaMetaCache::instance().open();
  model_->set_collection(&collection_);
  connect(model_, &FileListModel::urls_dropped, this, &MainWindow::on_urls_dropped_to);
  opened_files_store().seed_from_open_history_if_empty();
  connect(&opened_files_store(), &OpenedFilesStore::membership_changed, model_,
          &FileListModel::notify_opened_changed);
  connect(&opened_files_store(), &OpenedFilesStore::store_cleared, model_,
          &FileListModel::refresh_opened_roles);

  const auto views = FileViewStack::create(right, model_);
  view_stack_ = views.stack;
  tree_view_ = views.detail;
  icon_view_ = views.list;
  graphics_view_ = views.icons;
  treemap_view_ = views.treemap;

  {
    auto* del = static_cast<FileItemDelegate*>(tree_view_->itemDelegate());
    connect(del, &FileItemDelegate::tag_chip_clicked, this, [this](const QString& tag) {
      const QString expr = QStringLiteral("tag:%1").arg(tag);
      if (filter_search_.filter_text() == expr) {
        return;
      }
      filter_search_.set_filter_text(expr);
      filter_search_.set_filter_visible(true);
    });
    connect(del, &FileItemDelegate::tag_chip_menu_requested, this, &MainWindow::show_tag_chip_menu);
    connect(del, &FileItemDelegate::group_header_clicked, this, &MainWindow::on_group_header_activated);
  }
  connect(tree_view_, &QTreeView::activated, this, &MainWindow::on_item_activated);
  tree_view_->viewport()->installEventFilter(this);
  tree_view_->installEventFilter(this);
  connect(tree_view_, &QWidget::customContextMenuRequested, this, &MainWindow::on_context_menu);
  connect(tree_view_->header(), &QHeaderView::sectionClicked, this, &MainWindow::on_header_clicked);
  connect(tree_view_->verticalScrollBar(), &QScrollBar::valueChanged, this,
        [this](int) { request_thumbnails_for_visible(); });

  {
    auto* del = static_cast<FileItemDelegate*>(icon_view_->itemDelegate());
    connect(del, &FileItemDelegate::tag_chip_clicked, this, [this](const QString& tag) {
      const QString expr = QStringLiteral("tag:%1").arg(tag);
      if (filter_search_.filter_text() == expr) {
        return;
      }
      filter_search_.set_filter_text(expr);
      filter_search_.set_filter_visible(true);
    });
    connect(del, &FileItemDelegate::tag_chip_menu_requested, this, &MainWindow::show_tag_chip_menu);
    connect(del, &FileItemDelegate::group_header_clicked, this, &MainWindow::on_group_header_activated);
  }
  connect(icon_view_, &QListView::activated, this, &MainWindow::on_item_activated);
  icon_view_->viewport()->installEventFilter(this);
  icon_view_->installEventFilter(this);
  connect(icon_view_, &QWidget::customContextMenuRequested, this, &MainWindow::on_context_menu);
  connect(icon_view_->verticalScrollBar(), &QScrollBar::valueChanged, this,
        [this](int) { request_thumbnails_for_visible(); });
  connect(icon_view_->horizontalScrollBar(), &QScrollBar::valueChanged, this,
        [this](int) { request_thumbnails_for_visible(); });

  graphics_view_->viewport()->installEventFilter(this);
  graphics_view_->installEventFilter(this);
  connect(graphics_view_, &GraphicsFileView::activated, this, &MainWindow::on_item_activated);
  connect(graphics_view_, &GraphicsFileView::middle_clicked, this, &MainWindow::on_view_middle_click);
  connect(graphics_view_, &GraphicsFileView::tag_chip_clicked, this, [this](const QString& tag) {
    // Prefer namespaced form for an exact match; unnamespaced local names still work
    // via tag: predicate (namespace ignored unless explicit).
    const QString expr = QStringLiteral("tag:%1").arg(tag);
    if (filter_search_.filter_text() == expr) {
      return;
    }
    filter_search_.set_filter_text(expr);
    filter_search_.set_filter_visible(true);
  });
  connect(graphics_view_, &GraphicsFileView::tag_chip_menu_requested, this,
          &MainWindow::show_tag_chip_menu);
  connect(graphics_view_, &GraphicsFileView::group_header_clicked, this,
          &MainWindow::on_group_header_activated);
  connect(graphics_view_, &GraphicsFileView::context_menu_requested, this,
        [this](const QPoint& global_pos, const QModelIndex&) {
          on_context_menu(graphics_view_->viewport()->mapFromGlobal(global_pos));
        });
  connect(graphics_view_, &GraphicsFileView::selection_changed, this,
        &MainWindow::on_selection_changed);
  connect(graphics_view_, &GraphicsFileView::files_dropped, this, &MainWindow::on_urls_dropped_to);
  connect(graphics_view_, &GraphicsFileView::visible_window_changed, this,
        [this] { request_thumbnails_for_visible(); });
  connect(graphics_view_->verticalScrollBar(), &QScrollBar::valueChanged, this,
        [this](int) { request_thumbnails_for_visible(); });
  connect(graphics_view_->horizontalScrollBar(), &QScrollBar::valueChanged, this,
        [this](int) { request_thumbnails_for_visible(); });

  connect(model_, &FileListModel::dataChanged, treemap_view_, [this] {
    if (view_mode_ == ViewMode::Treemap && treemap_view_ != nullptr) {
      treemap_view_->update();
    }
  });
  connect(treemap_view_, &TreemapView::path_activated, this, [this](const QString& path) {
    try {
      open_location(fs::Location::from_path(std::filesystem::path{path.toStdString()}));
    } catch (const std::exception& ex) {
      set_status(QString::fromUtf8(ex.what()));
    }
  });
  connect(treemap_view_, &TreemapView::path_hovered, this, [this](const QString& path, quint64 total) {
    set_status(QStringLiteral("%1 — %2").arg(path, format_byte_size(total)));
  });

  apply_icon_zoom();

  connect(tree_view_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        &MainWindow::on_selection_changed);
  connect(icon_view_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        &MainWindow::on_selection_changed);

  layout->addWidget(view_stack_, 1);

  connect(directory_pane_, &DirectoryPane::trail_source_changed, this,
          [this](const fs::Location& source) { nav_history_.set_current_trail_source(source); });
  connect(directory_pane_, &DirectoryPane::trail_directory_activated, this,
          [this](const fs::Location& target) {
            if (target != location_) {
              open_location_impl(target, true, directory_pane_->location());
              directory_pane_->focus_view();
            }
          });
  auto& left_chrome = directory_pane_->location_chrome();
  connect(&left_chrome, &LocationChrome::location_activated_new_window, this,
          &MainWindow::on_breadcrumb_location_new_window);
  connect(&left_chrome, &LocationChrome::urls_dropped, this, &MainWindow::on_breadcrumb_drop);
  connect(&left_chrome, &LocationChrome::bookmark_clicked, this, [this] {
    toggle_bookmark_at(directory_pane_->location());
  });
  connect(directory_pane_, &DirectoryPane::directory_changed, this, [this] {
    sync_pane_bookmarks();
    if (tiled_left_active()) {
      update_history_actions();
    }
  });
  connect(directory_pane_, &DirectoryPane::filter_help_requested,
          this, &MainWindow::on_show_filter_help);
  connect(directory_pane_, &DirectoryPane::file_activated, this, &MainWindow::activate_file);
  connect(directory_pane_, &DirectoryPane::context_menu_requested,
          this, &MainWindow::show_left_context_menu);
  connect(directory_pane_, &DirectoryPane::tag_chip_menu_requested,
          this, &MainWindow::show_tag_chip_menu);
  connect(show_hidden_act_, &QAction::toggled, directory_pane_, &DirectoryPane::set_show_hidden);

  quick_filter_bar_ = new QuickFilterBar(central);
  connect(quick_filter_bar_, &QuickFilterBar::filter_requested, this, [this](const QString& expr) {
    filter_search_.set_filter_visible(true);
    filter_search_.set_filter_text(expr);
  });
  connect(quick_filter_bar_, &QuickFilterBar::pin_current_requested, this, [this] {
    const QString expr = filter_search_.filter_text().trimmed();
    if (expr.isEmpty() || quick_filter_bar_ == nullptr) {
      return;
    }
    quick_filter_bar_->pin_expression(expr);
  });
  connect(quick_filter_bar_, &QuickFilterBar::sets_changed, this, [this] {
    clear_set_membership_cache();
    rebuild_quick_filters();
    if (graphics_view_ != nullptr) {
      graphics_view_->viewport()->update();
    }
    if (icon_view_ != nullptr) {
      icon_view_->viewport()->update();
    }
    if (tree_view_ != nullptr) {
      tree_view_->viewport()->update();
    }
  });
  layout->addWidget(quick_filter_bar_);

  // Filter row at bottom (parity with dirtoo-py BottomToolBarArea filter toolbar).
  {
  auto* filter_row = filter_search_.create_filter_row(central);
  if (auto* edit = filter_search_.filter_edit()) {
    edit->installEventFilter(this);
  }
  connect(&filter_search_, &FilterSearchChrome::filter_text_changed, this,
          &MainWindow::on_filter_changed);
  // help_requested already connected from search row setup (same signal).
  layout->addWidget(filter_row);
  }

  pane_splitter->addWidget(right);
  auto* trail_handle = static_cast<TrailSplitterHandle*>(pane_splitter->handle(1));
  trail_handle->pane = directory_pane_;
  connect(directory_pane_, &DirectoryPane::trail_target_geometry_changed,
          trail_handle, qOverload<>(&QWidget::update));
  connect(directory_pane_, &DirectoryPane::layout_changed, pane_splitter,
          [pane_splitter, normal_width = pane_splitter->handleWidth()](PaneLayout mode) {
            pane_splitter->setHandleWidth(mode == PaneLayout::Trail ? 22 : normal_width);
          });
  pane_splitter->setSizes({1, 1});
  left->hide();
  main_splitter_->addWidget(pane_splitter);
  main_splitter_->setStretchFactor(0, 0);
  main_splitter_->setStretchFactor(1, 1);
  main_splitter_->setSizes({220, 800});
  central_layout->addWidget(main_splitter_);
  setCentralWidget(central);

}


} // namespace dirtoo::app

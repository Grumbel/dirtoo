// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "directory_pane.hpp"

#include "archive_listing.hpp"
#include "async_io.hpp"
#include "directory_load_worker.hpp"
#include "file_item_delegate.hpp"
#include "file_list_model.hpp"
#include "file_views.hpp"
#include "filter_worker.hpp"
#include "fs_tree_scan_worker.hpp"
#include "graphics_file_view.hpp"
#include "mime_util.hpp"
#include "opened_files_store.hpp"
#include "quick_filter_bar.hpp"
#include "thumbnail_coordinator.hpp"
#include "treemap_view.hpp"

#include <QEvent>
#include <QHeaderView>
#include <QStyleOptionViewItem>
#include <QImage>
#include <QPixmap>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <expected>
#include <functional>
#include <tuple>
#include <utility>

namespace dirtoo::app {
namespace {

// Keep Qt's scroll area in charge of scrolling and mirror its slider state
// in the visible bar outside the view.
class PaneScrollBar : public QScrollBar {
public:
  explicit PaneScrollBar(std::function<void()> sync)
    : QScrollBar(Qt::Vertical), sync_(std::move(sync))
  {}

protected:
  void sliderChange(SliderChange change) override
  {
    QScrollBar::sliderChange(change);
    sync_();
  }

private:
  std::function<void()> sync_;
};

bool is_folder(const fs::FileInfo& file)
{
  return file.is_directory() || file.symlink_target_is_directory();
}

using ResolvedLocation = std::expected<fs::Location, QString>;

template<class Resolve>
ResolvedLocation resolve_location(Resolve resolve)
{
  try {
    return resolve();
  } catch (const std::exception& error) {
    return std::unexpected(QString::fromUtf8(error.what()));
  }
}

struct Listing {
  std::vector<fs::FileInfo> files;
  QString error;
};

Listing load_listing(const fs::Location& location)
{
  Listing result;
  if (location.is_archive()) {
    ArchiveListing archive;
    std::string error;
    if (archive.load(location.as_path(), &error)) {
      result.files = archive.fileinfos_for(location);
    } else {
      result.error = QString::fromStdString(error);
    }
  } else {
    DirectoryLoadWorker worker;
    QObject::connect(&worker, &DirectoryLoadWorker::loaded, &worker,
                     [&result](quint64, std::vector<fs::FileInfo> files) {
                       result.files = std::move(files);
                     }, Qt::DirectConnection);
    QObject::connect(&worker, &DirectoryLoadWorker::failed, &worker,
                     [&result](quint64, QString error) { result.error = std::move(error); },
                     Qt::DirectConnection);
    worker.load(QString::fromStdString(location.as_path().string()), 0);
  }
  std::ranges::sort(result.files, {}, [](const fs::FileInfo& file) {
    return std::tuple(!is_folder(file), file.basename());
  });
  return result;
}

} // namespace

DirectoryPane::DirectoryPane(QWidget* parent) : QWidget(parent)
{
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);
  column->addWidget(location_chrome_.create_bar(this));
  location_chrome_.setup_completion();

  status_ = new QLabel(this);
  status_->setWordWrap(true);
  status_->setTextFormat(Qt::PlainText);
  column->addWidget(status_);
  model_ = new FileListModel(this);
  model_->set_collection(&collection_);
  views_ = FileViewStack::create(this, model_);
  connect(&opened_files_store(), &OpenedFilesStore::membership_changed, model_,
          &FileListModel::notify_opened_changed);
  connect(&opened_files_store(), &OpenedFilesStore::store_cleared, model_,
          &FileListModel::refresh_opened_roles);
  views_.stack->setAccessibleName(tr("Left directory"));
  auto* view_row = new QHBoxLayout;
  view_row->setDirection(QBoxLayout::LeftToRight);
  view_row->setSpacing(0);
  auto* scroll_bar = new QScrollBar(Qt::Vertical, this);
  scroll_bar->setAccessibleName(tr("Left directory vertical scrollbar"));
  scroll_bar->hide();
  view_row->addWidget(scroll_bar);
  view_row->addWidget(views_.stack, 1);
  column->addLayout(view_row, 1);
  auto sync_scroll_bar = [stack = views_.stack, scroll_bar] {
    auto* view = qobject_cast<QAbstractScrollArea*>(stack->currentWidget());
    if (view == nullptr) {
      scroll_bar->hide();
      return;
    }
    const auto* source = view->verticalScrollBar();
    const QSignalBlocker blocker(scroll_bar);
    scroll_bar->setRange(source->minimum(), source->maximum());
    scroll_bar->setPageStep(source->pageStep());
    scroll_bar->setSingleStep(source->singleStep());
    scroll_bar->setValue(source->value());
    scroll_bar->setVisible(source->minimum() != source->maximum());
  };
  connect(views_.stack, &QStackedWidget::currentChanged, scroll_bar, sync_scroll_bar);
  connect(scroll_bar, &QScrollBar::valueChanged, views_.stack,
          [stack = views_.stack](int value) {
            if (auto* view = qobject_cast<QAbstractScrollArea*>(stack->currentWidget())) {
              view->verticalScrollBar()->setValue(value);
            }
          });
  quick_filter_bar_ = new QuickFilterBar(this);
  column->addWidget(quick_filter_bar_);
  connect(quick_filter_bar_, &QuickFilterBar::filter_requested, this, [this](const QString& expr) {
    filter_chrome_.set_filter_visible(true);
    filter_chrome_.set_filter_text(expr);
  });
  connect(quick_filter_bar_, &QuickFilterBar::pin_current_requested, this, [this] {
    quick_filter_bar_->pin_expression(filter_chrome_.filter_text());
  });
  column->addWidget(filter_chrome_.create_filter_row(this));
  connect(&filter_chrome_, &FilterSearchChrome::filter_text_changed,
          quick_filter_bar_, &QuickFilterBar::set_active_expression);
  filter_chrome_.filter_edit()->setObjectName(QStringLiteral("left_filter_edit"));
  connect(filter_chrome_.filter_edit(), &QLineEdit::returnPressed,
          this, &DirectoryPane::focus_view);
  connect(&filter_chrome_, &FilterSearchChrome::help_requested,
          this, &DirectoryPane::filter_help_requested);
  filter_timer_.setSingleShot(true);
  filter_timer_.setInterval(180);
  connect(&filter_timer_, &QTimer::timeout, this, &DirectoryPane::apply_filter);
  connect(&filter_chrome_, &FilterSearchChrome::filter_text_changed,
          this, [this](const QString& text) {
            if (text.isEmpty()) {
              apply_filter();
            } else {
              ++filter_revision_;
              filter_timer_.start();
            }
          });
  views_.apply_zoom(view_mode_, zoom_, model_, icon_padding_, icon_spacing_);

  thumbnail_timer_ = new QTimer(this);
  thumbnail_timer_->setSingleShot(true);
  thumbnail_timer_->setInterval(120);
  connect(thumbnail_timer_, &QTimer::timeout, this, &DirectoryPane::request_thumbnails);
  for (auto* view : {static_cast<QAbstractScrollArea*>(views_.detail),
                     static_cast<QAbstractScrollArea*>(views_.list),
                     static_cast<QAbstractScrollArea*>(views_.icons)}) {
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setVerticalScrollBar(new PaneScrollBar([stack = views_.stack, view, sync_scroll_bar] {
      if (stack->currentWidget() == view) {
        sync_scroll_bar();
      }
    }));
    view->setAcceptDrops(false);
    view->viewport()->setAcceptDrops(false);
    view->viewport()->installEventFilter(this);
    connect(view->verticalScrollBar(), &QScrollBar::valueChanged, thumbnail_timer_,
            [this] { thumbnail_timer_->start(); });
    connect(view->horizontalScrollBar(), &QScrollBar::valueChanged, thumbnail_timer_,
            [this] { thumbnail_timer_->start(); });
  }
  sync_scroll_bar();
  connect(views_.stack, &QStackedWidget::currentChanged,
          this, &DirectoryPane::trail_target_geometry_changed);
  connect(views_.icons, &GraphicsFileView::visible_window_changed, thumbnail_timer_,
          [this] { thumbnail_timer_->start(); });
  connect(model_, &FileListModel::dataChanged, views_.treemap, [this] { views_.treemap->update(); });

  connect(&location_chrome_, &LocationChrome::location_activated,
          this, &DirectoryPane::navigate_from_location_bar);
  connect(location_chrome_.edit(), &QLineEdit::textEdited, this, [this] { ++address_request_; });
  connect(&location_chrome_, &LocationChrome::path_entered, this, [this](const QString& text) {
    resolve_location_input([input = text.toStdString()] { return fs::Location::from_human(input); });
  });
  for (auto* view : {static_cast<QAbstractItemView*>(views_.detail),
                     static_cast<QAbstractItemView*>(views_.list)}) {
    auto* delegate = static_cast<FileItemDelegate*>(view->itemDelegate());
    connect(delegate, &FileItemDelegate::tag_chip_menu_requested,
            this, &DirectoryPane::tag_chip_menu_requested);
    connect(view, &QWidget::customContextMenuRequested, this, [this, view](const QPoint& pos) {
      QModelIndexList rows;
      if (const auto index = view->indexAt(pos); index.isValid()) {
        auto* selection = view->selectionModel();
        if (!selection->isSelected(index)) {
          selection->setCurrentIndex(index,
              QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        }
        rows = selection->selectedRows();
      }
      view->setFocus(Qt::MouseFocusReason);
      request_context_menu(view->viewport()->mapToGlobal(pos), rows);
    });
  }
  connect(views_.icons, &GraphicsFileView::context_menu_requested, this,
          [this](const QPoint& pos, const QModelIndex& index) {
            QModelIndexList rows;
            if (index.isValid()) {
              for (int row : views_.icons->selected_rows()) {
                rows.push_back(model_->index(row, 0));
              }
            }
            views_.icons->setFocus(Qt::MouseFocusReason);
            request_context_menu(pos, rows);
          });
  connect(views_.icons, &GraphicsFileView::tag_chip_menu_requested,
          this, &DirectoryPane::tag_chip_menu_requested);
  views_.treemap->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(views_.treemap, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
    views_.treemap->setFocus(Qt::MouseFocusReason);
    request_context_menu(views_.treemap->mapToGlobal(pos), {});
  });

  const auto click = [this](const QModelIndex& index) {
    if (layout_ == PaneLayout::Trail) {
      activate(index, true);
    }
  };
  const auto open = [this](const QModelIndex& index) { activate(index, false); };
  connect(views_.detail, &QTreeView::clicked, this, click);
  connect(views_.list, &QListView::clicked, this, click);
  connect(views_.icons, &GraphicsFileView::clicked, this, click);
  connect(views_.detail, &QTreeView::activated, this, open);
  connect(views_.list, &QListView::activated, this, open);
  connect(views_.icons, &GraphicsFileView::activated, this, open);
  connect(views_.treemap, &TreemapView::path_activated, this, [this](const QString& path) {
    activate_directory(fs::Location::from_path_unchecked(path.toStdString()));
  });
  connect(views_.treemap, &TreemapView::path_clicked, this, [this](const QString& path) {
    if (layout_ == PaneLayout::Trail) {
      activate_directory(fs::Location::from_path_unchecked(path.toStdString()));
    }
  });
}

DirectoryPane::~DirectoryPane()
{
  // Destroy the views before their shared model and backing collection.
  delete views_.stack;
}

void DirectoryPane::set_layout(PaneLayout layout, const fs::Location& current,
                               const fs::Location& previous)
{
  ++address_request_;
  layout_ = layout;
  if (layout != PaneLayout::Trail) {
    model_->set_trail_target({});
  }
  setVisible(layout != PaneLayout::Single);
  switch (layout) {
  case PaneLayout::Single:
    display({});
    break;
  case PaneLayout::Tiled:
    if (tiled_history_.index() < 0) {
      navigate(current);
    } else {
      display(tiled_history_.stack()[tiled_history_.index()].location);
    }
    break;
  case PaneLayout::Trail:
    set_trail_location(current, previous);
    break;
  }
  emit layout_changed(layout);
}

void DirectoryPane::set_trail_location(const fs::Location& current,
                                       const fs::Location& previous)
{
  if (layout_ != PaneLayout::Trail) {
    return;
  }

  display(previous);
  QString target;
  if (current.is_file() || (current.is_archive() && current.entry_path().empty())) {
    target = QString::fromStdString(current.as_path().string());
  } else if (current.is_archive()) {
    target = QString::fromStdString(current.with_filter_and_search({}, {}).as_url());
  }
  model_->set_trail_target(target);
  emit trail_target_geometry_changed();
}

bool DirectoryPane::eventFilter(QObject* watched, QEvent* event)
{
  if (layout_ == PaneLayout::Trail && event->type() == QEvent::Paint) {
    emit trail_target_geometry_changed();
  }
  return QWidget::eventFilter(watched, event);
}

std::optional<int> DirectoryPane::trail_target_y(const QWidget* relative_to) const
{
  const auto target = model_->trail_target_index();
  if (layout_ != PaneLayout::Trail || !target.isValid()) {
    return std::nullopt;
  }

  auto* view = qobject_cast<QAbstractScrollArea*>(views_.stack->currentWidget());
  QRect icon;
  if (view == views_.icons) {
    icon = views_.icons->icon_rect(target.row());
  } else if (auto* items = qobject_cast<QAbstractItemView*>(view)) {
    QStyleOptionViewItem option;
    option.initFrom(items);
    option.rect = items->visualRect(target);
    if (!option.rect.isEmpty()) {
      option.decorationSize = items->iconSize();
      const auto* delegate = static_cast<FileItemDelegate*>(items->itemDelegate());
      icon = delegate->thumb_rect_for(option, target);
    }
  }
  if (icon.isEmpty() || !view->viewport()->rect().contains(icon.center())) {
    return std::nullopt;
  }
  return relative_to->mapFromGlobal(view->viewport()->mapToGlobal(icon.center())).y();
}

void DirectoryPane::set_show_hidden(bool show)
{
  if (show_hidden_ != show) {
    show_hidden_ = show;
    collection_.set_show_hidden(show, false);
    apply_filter();
    refresh_treemap();
  }
}

void DirectoryPane::focus_view()
{
  views_.stack->currentWidget()->setFocus(Qt::OtherFocusReason);
}

void DirectoryPane::set_filter_visible(bool visible)
{
  filter_chrome_.set_filter_visible(visible);
}

void DirectoryPane::focus_filter()
{
  filter_chrome_.set_filter_visible(true);
  filter_chrome_.focus_filter(Qt::ShortcutFocusReason);
}

void DirectoryPane::clear_filter()
{
  if (!filter_chrome_.filter_text().isEmpty()) {
    filter_chrome_.clear_filter();
  } else if (filter_chrome_.filter_edit()->hasFocus()) {
    focus_view();
  }
}

void DirectoryPane::apply_filter()
{
  filter_timer_.stop();
  const auto revision = ++filter_revision_;
  const auto expression = filter_chrome_.filter_text();
  if (expression.isEmpty()) {
    collection_.clear_filter();
    model_->refresh();
    thumbnail_timer_->start();
    return;
  }
  if (filtering_ || collection_.items().empty()) {
    return;
  }

  filtering_ = true;
  run_io(this, [items = collection_.items(), expression, show_hidden = show_hidden_]() mutable {
    FilterWorker worker;
    std::vector<fs::FileInfo> visible;
    QObject::connect(&worker, &FilterWorker::filtered, &worker,
                     [&visible](quint64, std::vector<fs::FileInfo> files, bool) {
                       visible = std::move(files);
                     }, Qt::DirectConnection);
    worker.filter_items(std::move(items), expression, show_hidden, collection::GroupMode::None, 0);
    return visible;
  }, [this, revision](std::vector<fs::FileInfo> visible) {
    filtering_ = false;
    if (revision != filter_revision_) {
      if (!filter_timer_.isActive() && !filter_chrome_.filter_text().isEmpty()) {
        apply_filter();
      }
      return;
    }
    collection_.replace_visible(std::move(visible));
    model_->refresh();
    thumbnail_timer_->start();
  });
}

void DirectoryPane::select_all()
{
  auto* view = views_.stack->currentWidget();
  if (view == views_.icons) {
    views_.icons->select_all();
  } else if (auto* items = qobject_cast<QAbstractItemView*>(view)) {
    items->selectAll();
  }
}

void DirectoryPane::request_context_menu(const QPoint& global_pos, const QModelIndexList& indexes)
{
  if (displayed_.empty()) {
    return;
  }
  std::vector<fs::FileInfo> selected;
  selected.reserve(indexes.size());
  for (const auto& index : indexes) {
    if (const auto* item = model_->file_at(index.row())) {
      selected.push_back(*item);
    }
  }
  emit context_menu_requested(global_pos, displayed_, selected);
}

void DirectoryPane::refresh()
{
  if (!displayed_.empty() && (displayed_.is_file() || displayed_.is_archive())) {
    ++generation_;
    start_load();
  }
}

void DirectoryPane::navigate(const fs::Location& location)
{
  tiled_history_.push(location, true);
  display(location);
}

void DirectoryPane::display(const fs::Location& location)
{
  const auto directory = location.with_filter_and_search({}, {});
  if (!directory.empty() && displayed_ == directory) {
    return;
  }

  displayed_ = directory;
  quick_filter_bar_->set_current_directory(
      directory.empty() ? QString{} : QString::fromStdString(directory.as_path().string()));
  location_chrome_.set_location(directory);
  emit directory_changed();
  ++generation_;
  ++filter_revision_;
  collection_.clear();
  model_->refresh();
  views_.treemap->clear();
  if (thumbnails_) {
    thumbnails_->cancel_all();
    thumbnails_->clear_aliases();
    model_->clear_pending_thumbnails();
  }
  refresh_treemap();
  if (displayed_.empty()) {
    views_.stack->hide_loading();
    status_->setText(layout_ == PaneLayout::Trail ? tr("No previous directory") : QString{});
    status_->show();
  } else if (!displayed_.is_file() && !displayed_.is_archive()) {
    views_.stack->hide_loading();
    status_->setText(tr("This location has no directory listing"));
    status_->show();
  } else {
    start_load();
  }
}

void DirectoryPane::start_load()
{
  views_.stack->show_loading(displayed_);
  status_->hide();

  // Keep at most one outstanding filesystem read per pane, even when rapidly
  // stepping through history while a directory is slow to respond.
  if (loading_) {
    return;
  }
  loading_ = true;
  run_io(this, [location = displayed_] { return load_listing(location); },
         [this, generation = generation_](Listing listing) {
           loading_ = false;
           if (generation != generation_) {
             if (!displayed_.empty() && (displayed_.is_file() || displayed_.is_archive())) {
               start_load();
             }
             return;
           }
           views_.stack->hide_loading();
           status_->setText(listing.error);
           status_->setVisible(!listing.error.isEmpty());
           collection_.set_items_unsorted(std::move(listing.files));
           if (!filter_chrome_.filter_text().isEmpty()) {
             apply_filter();
           }
           model_->refresh();
           thumbnail_timer_->start();
         });
}

void DirectoryPane::resolve_location_input(std::function<fs::Location()> resolve)
{
  const auto request = ++address_request_;
  run_io(this, [resolve = std::move(resolve)] { return resolve_location(resolve); },
         [this, request, generation = generation_](const ResolvedLocation& location) {
           if (layout_ == PaneLayout::Single || generation != generation_ ||
               request != address_request_) {
             return;
           }
           if (location) {
             navigate_from_location_bar(*location);
             location_chrome_.show_buttons();
           } else {
             status_->setText(location.error());
             status_->show();
           }
         });
}

void DirectoryPane::activate(const QModelIndex& index, bool directory_only)
{
  if (!index.isValid() || layout_ == PaneLayout::Single) {
    return;
  }
  const auto* info = model_->file_at(index.row());
  if (!info) {
    return;
  }
  const auto file = *info;
  if (is_folder(file)) {
    activate_directory(file.location());
  } else if (!directory_only) {
    if (displayed_.is_file() && !file.is_broken_symlink() && fs::looks_like_archive(file.path())) {
      run_io(this, [path = file.path()] {
        return resolve_location([&] { return fs::Location::from_archive(path); });
      }, [this, generation = generation_, layout = layout_](const ResolvedLocation& archive) {
        if (generation != generation_ || layout != layout_) {
          return;
        }
        if (!archive) {
          status_->setText(archive.error());
          status_->show();
        } else if (layout_ == PaneLayout::Trail) {
          emit trail_directory_activated(*archive);
        } else if (layout_ == PaneLayout::Tiled) {
          navigate(*archive);
        }
      });
    } else {
      emit file_activated(file, displayed_);
    }
  }
}

void DirectoryPane::navigate_from_location_bar(const fs::Location& location)
{
  if (layout_ == PaneLayout::Trail) {
    emit trail_source_changed(location);
    display(location);
    focus_view();
  } else {
    activate_directory(location);
  }
}

void DirectoryPane::activate_directory(const fs::Location& location)
{
  if (layout_ == PaneLayout::Trail) {
    emit trail_directory_activated(location);
  } else if (layout_ == PaneLayout::Tiled) {
    navigate(location);
    focus_view();
  }
}

void DirectoryPane::set_view_mode(ViewMode mode)
{
  const bool changed = view_mode_ != mode;
  view_mode_ = mode;
  const bool icons = mode == ViewMode::Icons || mode == ViewMode::RelativeIcons;
  model_->set_icon_style(icons);
  if (icons && model_->icon_detail_level() <= 1) {
    model_->set_icon_detail_level(3);
  }
  views_.select(mode);
  views_.apply_zoom(mode, zoom_, model_, icon_padding_, icon_spacing_);
  if (changed) {
    refresh_treemap();
  }
  thumbnail_timer_->start();
}

void DirectoryPane::zoom_by(int step)
{
  const int max_zoom = view_mode_ == ViewMode::Icons || view_mode_ == ViewMode::RelativeIcons
                           ? ViewZoom::kIconLevelCount - 1 : 6;
  auto& index = zoom_.for_mode(view_mode_);
  index = std::clamp(index + step, 0, max_zoom);
  views_.apply_zoom(view_mode_, zoom_, model_, icon_padding_, icon_spacing_);
}

void DirectoryPane::change_caption_detail(int step)
{
  model_->set_icon_detail_level(model_->icon_detail_level() + step);
  views_.apply_zoom(view_mode_, zoom_, model_, icon_padding_, icon_spacing_);
}

void DirectoryPane::sync_view_preferences(const FileViewStack& source, const FileListModel& model,
                                          int padding, int spacing)
{
  if (model_->crop_thumbnails() != model.crop_thumbnails()) {
    model_->set_crop_thumbnails(model.crop_thumbnails());
  }
  for (int column = 0; column < model.columnCount(); ++column) {
    views_.detail->setColumnHidden(column, source.detail->isColumnHidden(column));
  }
  if (icon_padding_ != padding || icon_spacing_ != spacing) {
    icon_padding_ = padding;
    icon_spacing_ = spacing;
    views_.apply_zoom(view_mode_, zoom_, model_, icon_padding_, icon_spacing_);
  }
}

void DirectoryPane::go_to_history(int index)
{
  if (auto entry = tiled_history_.go_to_index(index)) {
    display(entry->location);
    emit directory_changed();
  }
}

void DirectoryPane::go_parent()
{
  // Same rule as the main pane: Up clears the filter first, then navigates.
  if (!filter_chrome_.filter_text().isEmpty()) {
    filter_chrome_.clear_filter();
    return;
  }
  if (!displayed_.empty()) {
    resolve_location_input([location = displayed_] { return location.parent(); });
  }
}

void DirectoryPane::refresh_treemap()
{
  if (view_mode_ != ViewMode::Treemap || !displayed_.is_file() || displayed_.empty() ||
      treemap_loading_) {
    return;
  }
  treemap_loading_ = true;
  run_io(this, [path = displayed_.as_path(), show_hidden = show_hidden_] {
    auto& cache = app_fs_tree_cache();
    tree::ScanOptions options;
    options.include_hidden = show_hidden;
    try {
      auto snapshot = cache.snapshot(path);
      if (!snapshot) {
        snapshot = cache.scan(path, options);
      }
      return snapshot;
    } catch (const std::exception& error) {
      qWarning() << "Left treemap scan failed:" << error.what();
      return std::shared_ptr<const tree::FsTreeNode>{};
    }
  }, [this, location = displayed_, show_hidden = show_hidden_](std::shared_ptr<const tree::FsTreeNode> snapshot) {
    treemap_loading_ = false;
    if (location != displayed_ || show_hidden != show_hidden_) {
      refresh_treemap();
    } else if (view_mode_ == ViewMode::Treemap) {
      views_.treemap->set_root(std::move(snapshot));
    }
  });
}

void DirectoryPane::request_thumbnails()
{
  const auto& visible = collection_.visible_items();
  if (layout_ == PaneLayout::Single || visible.empty()) {
    return;
  }
  auto rows = views_.viewport_rows(view_mode_, std::min<std::size_t>(visible.size(), 128));
  if (rows.empty()) {
    return;
  }
  if (rows.size() > 256) {
    rows.erase(rows.begin() + 128, rows.end() - 128);
  }
  if (!thumbnails_) {
    thumbnails_ = new ThumbnailCoordinator(this);
    connect(thumbnails_, &ThumbnailCoordinator::thumbnail_ready, this,
            [this](const fs::Location& location, const QString& path) {
              const QString key = QString::fromStdString(location.as_path().string());
              const auto alias = thumbnails_->aliases().value(key, key);
              run_io(this, [path] { return QImage(path); }, [this, alias](const QImage& image) {
                if (image.isNull()) {
                  model_->set_thumbnail_failed(alias);
                } else {
                  model_->set_thumbnail(alias, QIcon(QPixmap::fromImage(image)));
                }
              });
            });
    connect(thumbnails_, &ThumbnailCoordinator::thumbnail_failed, this,
            [this](const fs::Location& location, const QString& error) {
              const QString key = QString::fromStdString(location.as_path().string());
              const auto alias = thumbnails_->aliases().value(key, key);
              const bool show_error = mime_expects_thumbnail(mime_from_extension(location.as_path()))
                  && !error.contains(QStringLiteral("No thumbnailer available"), Qt::CaseInsensitive);
              model_->set_thumbnail_failed(alias, show_error ? error : QString{});
            });
  }
  thumbnails_->request_rows(visible, rows, model_, {});
}

} // namespace dirtoo::app

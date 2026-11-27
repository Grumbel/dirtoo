// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"

#include "async_io.hpp"
#include "fs_tree_scan_worker.hpp"
#include "activity_monitor.hpp"
#include "size_format.hpp"
#include <QTimer>
#include "activity_monitor.hpp"
#include "archive_member_cache.hpp"

#include "file_context_menu.hpp"
#include "properties_dialog.hpp"
#include "open_with.hpp"
#include "about_dialog.hpp"
#include "size_format.hpp"
#include "clipboard.hpp"
#include <QFileDialog>
#include <QMimeDatabase>
#include <QScrollBar>
#include <QTextStream>
#include <QFile>
#include <QDesktopServices>
#include <QUrl>
#include <filesystem>
#include <set>
#include "opened_files_store.hpp"
#include "mime_util.hpp"

namespace dirtoo::app {

void MainWindow::on_item_activated(const QModelIndex& index)
{
  // Copy FileInfo by value immediately. Async filter/sort can replace the
  // visible list between the click and this slot; holding a pointer/row would
  // open the wrong folder or file (especially under an active filter).
  if (model_ == nullptr) {
    return;
  }
  const fs::FileInfo* fi_ptr = model_->file_at(index.row());
  if (fi_ptr == nullptr) {
    return;
  }
  const auto file = *fi_ptr;
  activate_file(file, location_);
}

void MainWindow::activate_file(const fs::FileInfo& fi, const fs::Location& directory)
{
  // Symlinks: FileInfo uses symlink_status, so a link to a directory is not
  // is_directory(). Use the target type captured at listing time (worker
  // thread); if it changed since, open_location / the launcher reports it.
  if (fi.is_symlink() && !directory.is_archive()) {
    if (fi.is_broken_symlink()) {
      const QString msg =
          QStringLiteral("Broken symlink: %1").arg(QString::fromStdString(fi.basename()));
      set_status(msg);
      if (message_area_ != nullptr) {
        message_area_->show_error(msg);
      }
      return;
    }
    if (fi.symlink_target_is_directory()) {
      // Prefer the path through the symlink so the location bar shows the link path.
      open_location(fs::Location::from_path(fi.path()));
      return;
    }
    if (fs::looks_like_archive(fi.path())) {
      open_location(fs::Location::from_archive(fi.path(), {}));
      return;
    }
    if (!open_default(OpenTarget{fi.path(), false})) {
      const QString msg = QStringLiteral("Could not open %1")
                              .arg(QString::fromStdString(fi.basename()));
      set_status(msg);
      if (message_area_ != nullptr) {
        message_area_->show_error(msg);
      }
    } else if (model_ != nullptr) {
      model_->flash_launch(QString::fromStdString(fi.path().string()));
      set_status(QStringLiteral("Opening %1…").arg(QString::fromStdString(fi.basename())));
    }
    return;
  }

  if (fi.is_directory()) {
    // join() leaves any ?filter= / ?search= tip (path segments only).
    if (directory.is_archive() || directory.is_file()) {
      open_location(directory.join(fi.basename()));
    } else {
      open_location(fi.location());
    }
  } else if (directory.is_archive()) {
    // Extract single member then open with the default application.
    // Cache under XDG cache (dirtoo-open); pruned by age/size at startup.
    const auto member = directory.entry_path().empty()
                            ? std::filesystem::path{fi.basename()}
                            : directory.entry_path() / fi.basename();
    const auto archive_file = directory.as_path();
    const auto cache_root = archive_member_cache_root("dirtoo-open");
    const auto dest = archive_member_dest_dir(cache_root, archive_file);
    const QString name = QString::fromStdString(fi.basename());
    const QString model_key = QString::fromStdString(fi.path().string());
    // Reads the archive (possibly on a slow drive) — extract off the GUI thread.
    set_status(QStringLiteral("Extracting %1…").arg(name));
    run_io(
        this,
        [archive_file, member, dest] {
          return ensure_archive_member_extracted(archive_file, member, dest);
        },
        [this, name, model_key](std::optional<std::filesystem::path> extracted) {
          if (!extracted) {
            QMessageBox::warning(this, QStringLiteral("Archive"),
                                 QStringLiteral("Could not extract %1 from the archive.").arg(name));
            return;
          }
          if (fs::looks_like_archive(*extracted)) {
            open_location(fs::Location::from_archive(*extracted, {}));
          } else if (open_default(OpenTarget{*extracted, false})) {
            if (model_ != nullptr) {
              model_->flash_launch(model_key);
            }
            set_status(QStringLiteral("Opening %1…").arg(name));
          }
        });
  } else if (fs::looks_like_archive(fi.path())) {
    open_location(fs::Location::from_archive(fi.path(), {}));
  } else {
    if (!open_default(OpenTarget{fi.path(), false})) {
      const QString msg = QStringLiteral("Could not open %1")
                              .arg(QString::fromStdString(fi.basename()));
      set_status(msg);
      if (message_area_ != nullptr) {
        message_area_->show_error(msg);
      }
    } else if (model_ != nullptr) {
      model_->flash_launch(QString::fromStdString(fi.path().string()));
      set_status(QStringLiteral("Opening %1…").arg(QString::fromStdString(fi.basename())));
    }
  }
}

std::vector<fs::FileInfo> MainWindow::selected_fileinfos() const
{
  if (model_ == nullptr) {
    return {};
  }
  if ((view_mode_ == ViewMode::Icons || view_mode_ == ViewMode::RelativeIcons) && graphics_view_ != nullptr) {
    std::vector<fs::FileInfo> out;
    for (int row : graphics_view_->selected_rows()) {
      if (const auto* fi = model_->file_at(row)) {
        out.push_back(*fi);
      }
    }
    return out;
  }
  auto* view = current_view();
  if (view == nullptr || view->selectionModel() == nullptr) {
    return {};
  }
  // selectedRows avoids the column×row explosion of selectedIndexes() on Detail
  // view (e.g. 10 columns × N selected → 10N indexes and a long sort/unique).
  return model_->files_at(view->selectionModel()->selectedRows(0));
}


void MainWindow::on_toggle_show_abspath(bool checked)
{
  show_abspath_ = checked;
  if (model_ != nullptr) {
    model_->set_show_abspath(checked);
  }
  if (graphics_view_ != nullptr) {
    graphics_view_->viewport()->update();
  }
}

void MainWindow::refresh_list()
{
  model_->refresh();
  update_status_selection();
}

void MainWindow::update_last_selected_path()
{
  if (model_ == nullptr) {
    return;
  }
  int row = -1;
  if (view_mode_ == ViewMode::Icons && graphics_view_ != nullptr) {
    row = graphics_view_->cursor_row();
    if (row < 0) {
      const auto rows = graphics_view_->selected_rows();
      if (!rows.empty()) {
        row = rows.back();
      }
    }
  } else if (QAbstractItemView* view = current_view()) {
    const QModelIndex cur = view->currentIndex();
    if (cur.isValid()) {
      row = cur.row();
    }
  }
  if (row < 0 || row >= model_->rowCount()) {
    return;
  }
  if (const auto* fi = model_->file_at(row)) {
    if (!fi->path().empty()) {
      last_selected_path_ = QString::fromStdString(fi->path().string());
    }
  }
}

void MainWindow::ensure_row_visible(int row)
{
  if (model_ == nullptr || row < 0 || row >= model_->rowCount()) {
    return;
  }
  const QModelIndex idx = model_->index(row, 0);
  if (view_mode_ == ViewMode::Icons && graphics_view_ != nullptr) {
    // Keep multi-selection; force scroll (set_cursor_row follow policy would not).
    graphics_view_->select_row(row, /*clear_others=*/false);
    graphics_view_->set_cursor_row(row, /*ensure_visible=*/false);
    graphics_view_->scroll_row_into_view(row);
    return;
  }
  if (QAbstractItemView* view = current_view()) {
    view->setCurrentIndex(idx);
    view->scrollTo(idx, QAbstractItemView::PositionAtCenter);
  }
}

void MainWindow::restore_selection_by_paths(const QStringList& paths, const QString& priority_path)
{
  if (model_ == nullptr || paths.isEmpty()) {
    return;
  }
  QHash<QString, int> row_of;
  row_of.reserve(model_->rowCount());
  for (int r = 0; r < model_->rowCount(); ++r) {
    if (const auto* fi = model_->file_at(r); fi != nullptr && !fi->path().empty()) {
      row_of.insert(QString::fromStdString(fi->path().string()), r);
    }
  }

  int priority_row = -1;
  if (!priority_path.isEmpty()) {
    const auto it = row_of.constFind(priority_path);
    if (it != row_of.cend()) {
      priority_row = it.value();
    }
  }

  if (view_mode_ == ViewMode::Icons && graphics_view_ != nullptr) {
    bool first = true;
    int any_row = -1;
    for (const QString& p : paths) {
      const auto it = row_of.constFind(p);
      if (it == row_of.cend()) {
        continue;
      }
      graphics_view_->select_row(it.value(), /*clear_others=*/first);
      first = false;
      any_row = it.value();
    }
    if (priority_row >= 0) {
      ensure_row_visible(priority_row);
    } else if (any_row >= 0) {
      ensure_row_visible(any_row);
    }
    return;
  }

  QAbstractItemView* view = current_view();
  if (view == nullptr || view->selectionModel() == nullptr) {
    return;
  }
  view->selectionModel()->clearSelection();
  int any_row = -1;
  for (const QString& p : paths) {
    const auto it = row_of.constFind(p);
    if (it == row_of.cend()) {
      continue;
    }
    const int r = it.value();
    any_row = r;
    const QModelIndex idx = model_->index(r, 0);
    view->selectionModel()->select(idx, QItemSelectionModel::Select | QItemSelectionModel::Rows);
  }
  if (priority_row >= 0) {
    const QModelIndex idx = model_->index(priority_row, 0);
    view->setCurrentIndex(idx);
    view->scrollTo(idx, QAbstractItemView::PositionAtCenter);
  } else if (any_row >= 0) {
    const QModelIndex idx = model_->index(any_row, 0);
    view->setCurrentIndex(idx);
    view->scrollTo(idx, QAbstractItemView::PositionAtCenter);
  }
}

void MainWindow::refresh_list_preserving_selection()
{
  QStringList paths;
  for (const auto& fi : selected_fileinfos()) {
    if (!fi.path().empty()) {
      paths << QString::fromStdString(fi.path().string());
    }
  }
  const QString priority = last_selected_path_;
  refresh_list();
  if (!paths.isEmpty()) {
    restore_selection_by_paths(paths, priority);
  }
}

void MainWindow::on_properties()
{
  const auto selected = selected_fileinfos();
  if (selected.empty()) {
    set_status(QStringLiteral("Nothing selected"));
    return;
  }
  show_properties_dialog(this, selected);
}

void MainWindow::on_selection_changed()
{
  update_status_selection();
  update_last_selected_path();
}

void MainWindow::update_status_selection()
{
  // Left: filename (or multi-selection summary). Right: directory size stats
  // (sum of listed item sizes — same idea as dirtoo-py controller._update_info).
  const auto& all = collection_.items();
  const auto& visible = collection_.visible_items();
  const auto selected = selected_fileinfos();

  std::uint64_t visible_bytes = 0;
  for (const auto& fi : visible) {
    visible_bytes += fi.size();
  }
  std::uint64_t total_bytes = 0;
  for (const auto& fi : all) {
    total_bytes += fi.size();
  }

  QString info = QStringLiteral("%1 visible (%2)")
                     .arg(visible.size())
                     .arg(format_byte_size(visible_bytes));
  if (all.size() != visible.size()) {
    info += QStringLiteral(", %1 total (%2)")
                .arg(all.size())
                .arg(format_byte_size(total_bytes));
  }

  if (!selected.empty()) {
    std::uint64_t selected_bytes = 0;
    for (const auto& fi : selected) {
      selected_bytes += fi.size();
    }
    info += QStringLiteral(", %1 selected (%2)")
                .arg(selected.size())
                .arg(format_byte_size(selected_bytes));
  }

  // Thumbnail activity stays listed while any model Pending remains *or*
  // Thumbnailer1 still has in-flight Queue handles. Idle used to flash between
  // cancel_all/clear_pending and the next request_rows, and between Prepare
  // chunks, because the task was cleared as soon as pending hit 0.
  if (model_ != nullptr) {
    const auto all = model_->thumbnail_counts();
    const int inflight = thumbs_.in_flight_count();
    const bool busy = all.pending > 0 || inflight > 0;
    if (busy) {
      // Status fraction: among visible rows when possible (avoids a denominator
      // that only grows while scrolling); fall back to global Pending work.
      QStringList vis_paths;
      vis_paths.reserve(static_cast<int>(visible.size()));
      for (const auto& fi : visible) {
        if (!fi.path().empty()) {
          vis_paths << QString::fromStdString(fi.path().string());
        }
      }
      const auto vis = model_->thumbnail_counts_for(vis_paths);
      const int vis_tracked = vis.ready + vis.pending + vis.failed;
      int ready = all.ready;
      int total = all.ready + all.pending;
      if (vis_tracked > 0 && vis.pending > 0) {
        ready = vis.ready;
        total = vis_tracked;
      } else if (inflight > all.pending) {
        total = all.ready + inflight;
      }
      info += QStringLiteral(", thumbs %1/%2").arg(ready).arg(total);
      ActivityMonitor::instance().set_task(QStringLiteral("thumbs"),
                                           QStringLiteral("Thumbnails"), ready, total);
    } else {
      // Debounce Idle so brief gaps (Prepare chunk timer, re-queue) do not flash.
      QTimer::singleShot(250, this, [this] {
        if (model_ == nullptr) {
          return;
        }
        if (model_->thumbnail_counts().pending == 0 && thumbs_.in_flight_count() == 0) {
          ActivityMonitor::instance().clear_task(QStringLiteral("thumbs"));
        }
      });
    }
  }

  if (status_info_label_ != nullptr) {
    status_info_label_->setText(QStringLiteral("  ") + info);
  }

  if (selected.empty()) {
    // Clear left so transient set_status messages (Loading…, etc.) can show;
    // steady state with no selection leaves the right panel as the summary.
    if (status_label_ != nullptr) {
      status_label_->setText(QString());
    }
  } else if (selected.size() == 1) {
    const auto& fi = selected.front();
    QString left = QString::fromStdString(fi.path().string());
    if (fi.is_symlink()) {
      // Captured at listing time — selection changes must not readlink/stat.
      if (!fi.symlink_target().empty()) {
        left += QStringLiteral(" → ");
        left += QString::fromStdString(fi.symlink_target().string());
      }
      if (fi.is_broken_symlink()) {
        left += QStringLiteral(" (broken)");
      }
    }
    set_status(left);
  } else {
    set_status(QStringLiteral("%1 selected").arg(selected.size()));
  }
}

void MainWindow::on_urls_dropped(const QList<QUrl>& urls, Qt::DropAction action)
{
  on_urls_dropped_to(urls, action, {});
}

void MainWindow::on_select_all()
{
  if (view_mode_ == ViewMode::Icons && graphics_view_ != nullptr) {
    // Must mark all model rows, not only live viewport tiles.
    graphics_view_->select_all();
    return;
  }
  if (QAbstractItemView* view = current_view()) {
    view->selectAll();
  }
}

void MainWindow::on_save_file_list()
{
  if (model_ == nullptr) {
    return;
  }
  const QString path = QFileDialog::getSaveFileName(
      this, QStringLiteral("Save File List As"),
      QString::fromStdString(location_.as_path().string()) + QStringLiteral("/filelist.txt"),
      QStringLiteral("Text files (*.txt);;All files (*)"));
  if (path.isEmpty()) {
    return;
  }
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
    QMessageBox::warning(this, QStringLiteral("Save File List"),
                         QStringLiteral("Could not write %1").arg(path));
    return;
  }
  QTextStream out(&file);
  const int rows = model_->rowCount();
  for (int r = 0; r < rows; ++r) {
    if (const auto* fi = model_->file_at(r)) {
      out << QString::fromStdString(fi->path().string()) << QChar('\n');
    }
  }
  set_status(QStringLiteral("Saved %1 paths to %2").arg(rows).arg(path));
}

void MainWindow::on_open_with()
{
  const auto selected = selected_fileinfos();
  if (selected.empty()) {
    set_status(QStringLiteral("Nothing selected"));
    return;
  }
  std::vector<std::filesystem::path> paths;
  for (const auto& fi : selected) {
    paths.push_back(fi.path());
  }
  // Prefer a listed default app when available; otherwise prompt for a command.
  // MIME from name + listing type: content sniffing would block the GUI thread.
  const auto& primary = selected.front();
  const QString mime =
      mime_for_entry(primary.path(), primary.is_directory() || primary.symlink_target_is_directory());
  const auto apps = apps_for_mime(mime);
  if (!apps.empty()) {
    if (launch_desktop_app(apps.front(), paths)) {
      return;
    }
  }
  open_with_command_dialog(this, paths);
}

void MainWindow::on_open_terminal()
{
  std::filesystem::path dir = location_.as_path();
  const auto selected = selected_fileinfos();
  if (selected.size() == 1 && selected.front().is_directory()) {
    dir = selected.front().path();
  }
  if (!open_in_terminal(dir)) {
    set_status(QStringLiteral("Could not launch a terminal emulator"));
  }
}

void MainWindow::on_toggle_hidden(bool checked)
{
  const QString expr = filter_search_.filter_text();
  if (filter_expression_needs_content_io(expr)) {
    collection_.set_show_hidden(checked, false);
  if (sidebar_.places().model() != nullptr) {
    sidebar_.set_show_hidden(checked);
  }
    request_async_filter();
    return;
  }
  collection_.set_show_hidden(checked);
  if (sidebar_.places().model() != nullptr) {
    sidebar_.set_show_hidden(checked);
  }
  refresh_list();
  request_thumbnails_for_visible();
}

void MainWindow::on_about()
{
  show_about_dialog(this);
}

void MainWindow::on_view_middle_click(const QModelIndex& index)
{
  const fs::FileInfo* fi = model_->file_at(index.row());
  if (fi == nullptr) {
    return;
  }
  if (fi->is_directory()) {
    if (location_.is_archive()) {
      open_new_window(location_.join(fi->basename()));
    } else {
      open_new_window(fi->location());
    }
  } else if (fs::looks_like_archive(fi->path()) && !location_.is_archive()) {
    open_new_window(fs::Location::from_archive(fi->path(), {}));
  }
}

void MainWindow::on_show_leap()
{
  if (leap_widget_ != nullptr) {
    leap_widget_->show_and_focus();
  }
}

void MainWindow::jump_to_row(int row)
{
  if (model_ == nullptr || row < 0 || row >= model_->rowCount()) {
    return;
  }
  const QModelIndex idx = model_->index(row, 0);
  if (view_mode_ == ViewMode::Icons && graphics_view_ != nullptr) {
    graphics_view_->select_row(row, true);
    // select_row materializes the item when needed; centre it in the viewport.
    const auto items = graphics_view_->scene()->selectedItems();
    if (!items.isEmpty()) {
      graphics_view_->ensureVisible(items.front(), 32, 32);
    } else if (row == 0) {
      graphics_view_->verticalScrollBar()->setValue(0);
    } else if (row >= model_->rowCount() - 1) {
      graphics_view_->verticalScrollBar()->setValue(
          graphics_view_->verticalScrollBar()->maximum());
    }
    return;
  }
  auto* view = current_view();
  if (view == nullptr || view->selectionModel() == nullptr) {
    return;
  }
  view->setCurrentIndex(idx);
  view->selectionModel()->select(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  view->scrollTo(idx, QAbstractItemView::PositionAtCenter);
}


void MainWindow::on_toggle_opened_state(bool checked)
{
  if (model_ != nullptr) {
    model_->set_show_opened_state(checked);
  }
  if (show_opened_state_act_ != nullptr && show_opened_state_act_->isChecked() != checked) {
    show_opened_state_act_->setChecked(checked);
  }
}

void MainWindow::on_mark_selection_opened()
{
  mark_items_opened(selected_fileinfos(), true);
}

void MainWindow::on_mark_selection_unopened()
{
  mark_items_opened(selected_fileinfos(), false);
}

void MainWindow::mark_items_opened(const std::vector<fs::FileInfo>& selected, bool opened)
{
  std::vector<std::filesystem::path> paths;
  for (const auto& fi : selected) {
    paths.push_back(fi.path());
  }
  if (paths.empty()) {
    return;
  }
  if (opened) {
    opened_files_store().mark_opened(paths);
    set_status(QStringLiteral("Marked %1 file(s) as opened").arg(paths.size()));
  } else {
    opened_files_store().mark_unopened(paths);
    set_status(QStringLiteral("Marked %1 file(s) as unopened").arg(paths.size()));
  }
}

void MainWindow::on_compute_folder_sizes()
{
  if (location_.is_archive() || location_.is_tag()) {
    set_status(QStringLiteral("Folder size scan is only available for ordinary directories"));
    return;
  }
  if (fs_tree_worker_ == nullptr) {
    return;
  }
  fs_tree_worker_->cancel();
  if (!fs_tree_activity_job_id_.isEmpty()) {
    ActivityMonitor::instance().end_job(fs_tree_activity_job_id_);
    fs_tree_activity_job_id_.clear();
  }

  const auto path = location_.as_path();
  const QString path_q = QString::fromUtf8(path.u8string().c_str());
  const quint64 gen = ++fs_tree_scan_generation_;
  const bool show_hidden = (show_hidden_act_ != nullptr) ? show_hidden_act_->isChecked() : true;

  fs_tree_activity_job_id_ = ActivityMonitor::instance().begin_job(
      QStringLiteral("fs-tree"), QStringLiteral("Scanning folder sizes…"));
  set_status(QStringLiteral("Scanning folder sizes…"));

  QMetaObject::invokeMethod(fs_tree_worker_, "scan", Qt::QueuedConnection,
                            Q_ARG(QString, path_q), Q_ARG(quint64, gen),
                            Q_ARG(bool, show_hidden), Q_ARG(bool, false), Q_ARG(int, -1));
}


void MainWindow::on_fs_tree_scan_partial(quint64 generation, quint64 nodes_ready)
{
  if (generation != fs_tree_scan_generation_) {
    return;
  }
  Q_UNUSED(nodes_ready);
  // Coalesce rapid partials into one model refresh.
  if (fs_tree_partial_refresh_timer_ == nullptr) {
    fs_tree_partial_refresh_timer_ = new QTimer(this);
    fs_tree_partial_refresh_timer_->setSingleShot(true);
    fs_tree_partial_refresh_timer_->setInterval(200);
    connect(fs_tree_partial_refresh_timer_, &QTimer::timeout, this, [this] {
      if (model_ != nullptr) {
        model_->refresh();
      }
    });
  }
  if (!fs_tree_partial_refresh_timer_->isActive()) {
    fs_tree_partial_refresh_timer_->start();
  }
}

void MainWindow::on_fs_tree_scan_progress(quint64 generation, quint64 nodes_seen,
                                         QString current_path)
{
  if (generation != fs_tree_scan_generation_) {
    return;
  }
  const QString label =
      QStringLiteral("Scanning folder sizes… %1 entries").arg(nodes_seen);
  if (!fs_tree_activity_job_id_.isEmpty()) {
    ActivityMonitor::instance().update_job(fs_tree_activity_job_id_, label, -1, -1);
  }
  // Keep status light — path can be long on network drives.
  Q_UNUSED(current_path);
}

void MainWindow::on_fs_tree_scan_finished(quint64 generation, QString path_key,
                                         quint64 total_size, int state)
{
  if (generation != fs_tree_scan_generation_) {
    return;
  }
  if (!fs_tree_activity_job_id_.isEmpty()) {
    ActivityMonitor::instance().end_job(fs_tree_activity_job_id_);
    fs_tree_activity_job_id_.clear();
  }
  Q_UNUSED(path_key);
  using dirtoo::tree::FsTreeNodeState;
  const auto st = static_cast<FsTreeNodeState>(state);
  QString note;
  if (st == FsTreeNodeState::Partial) {
    note = QStringLiteral(" (partial)");
  } else if (st == FsTreeNodeState::Failed) {
    note = QStringLiteral(" (incomplete)");
  }
  set_status(QStringLiteral("Folder total: %1%2").arg(format_byte_size(total_size), note));
  if (model_ != nullptr) {
    model_->refresh();
  }
  if (view_mode_ == ViewMode::Treemap) {
    refresh_treemap_from_cache();
  }
}

void MainWindow::on_fs_tree_scan_failed(quint64 generation, QString error)
{
  if (generation != fs_tree_scan_generation_) {
    return;
  }
  if (!fs_tree_activity_job_id_.isEmpty()) {
    ActivityMonitor::instance().end_job(fs_tree_activity_job_id_);
    fs_tree_activity_job_id_.clear();
  }
  set_status(QStringLiteral("Folder size scan failed: %1").arg(error));
}

} // namespace dirtoo::app

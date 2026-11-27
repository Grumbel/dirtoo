// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"
#include "set_membership.hpp"
#include "activity_monitor.hpp"

#include "archive_listing.hpp"
#include "file_view_stack.hpp"
#include "async_io.hpp"
#include "tag_paint.hpp"
#include <QSet>
#include <QCoreApplication>
#include <QEventLoop>
#include <QStringList>
#include <filesystem>

namespace dirtoo::app {

void MainWindow::verify_archive_listing_then_reload(bool soft)
{
  const auto path = location_.as_path();
  const auto stamp = archive_listing_.stamp();
  const quint64 gen = ++archive_verify_generation_;
  struct Check {
    bool changed = false;
    bool ok = true;
    ArchiveListing fresh;
    std::string error;
  };
  // The stat of the archive (possibly on a slow drive) and, when it changed,
  // the full TOC read must not run on the GUI thread.
  run_io(
      this,
      [path, stamp] {
        Check c;
        if (!ArchiveListing::stamp_matches(path, stamp)) {
          c.changed = true;
          c.ok = c.fresh.load(path, &c.error);
        }
        return c;
      },
      [this, path, soft, gen](Check c) {
        if (gen != archive_verify_generation_ || !location_.is_archive()
            || location_.as_path() != path) {
          return;  // navigated elsewhere meanwhile
        }
        if (c.changed) {
          if (c.ok) {
            archive_listing_ = std::move(c.fresh);
          } else {
            qWarning().noquote() << QStringLiteral("archive re-index failed: %1")
                                        .arg(QString::fromStdString(c.error));
            archive_listing_.clear();  // falls back to the extracted copy below
          }
        }
        archive_stamp_verified_ = true;
        reload_directory(soft);
      });
}

void MainWindow::dismiss_directory_load()
{
  list_workers_.next_dir_load_generation();
  view_stack_->hide_loading();
  ActivityMonitor::instance().clear_task(QStringLiteral("dir-load"));
  update_busy_indicator({});
}

void MainWindow::reload_directory(bool soft)
{
  if (search_session_.active) {
    // Keep recursive search results until the user navigates away or closes search.
    return;
  }
  if (!soft) {
    // A fresh, sorted listing: queued watcher changes and the "out of date"
    // mark are superseded (also for Reload while live updates are paused).
    reset_live_updates();
  }
  // Is the in-memory archive index still current? That needs a stat (and maybe
  // a re-read): do it on the I/O pool and re-enter here once it is known.
  if (location_.is_archive() && !archive_stamp_verified_
      && archive_listing_.ready_for(location_.as_path())) {
    verify_archive_listing_then_reload(soft);
    return;
  }
  archive_stamp_verified_ = false;
  if (location_.is_tag()) {
    load_tag_location_listing();
    return;
  }
  if (location_.is_set()) {
    load_set_location_listing();
    return;
  }
  qInfo().noquote() << QStringLiteral("reload_directory soft=%1 path=%2")
                           .arg(soft)
                           .arg(QString::fromStdString(location_.as_url()));
  dir_session_.soft_reload = soft;
  if (!soft) {
    // Navigation/explicit refresh supersedes any pending soft watcher tick.
    if (watcher_reload_timer_ != nullptr) {
      watcher_reload_timer_->stop();
    }
    cancel_all_thumbnails();
    clear_thumb_aliases();
    if (model_ != nullptr) {
      model_->clear_thumbnails();
    }
    // External dt-tag / other processes may have changed tags; drop paint cache.
    tag_paint_detail::clear_tag_chip_cache();
    filter::MediaMetaCache::instance().bump_generation();
  }

  // In-memory archive index: apply on UI thread (no directory walk, no I/O —
  // staleness was checked above).
  if (location_.is_archive() && archive_listing_.ok()) {
    dir_session_.soft_reload = false;
    auto items = archive_listing_.fileinfos_for(location_);
    if (model_ != nullptr) {
      model_->clear_child_counts();
      for (const auto& [path, n] : archive_listing_.child_counts_for(location_)) {
        model_->set_child_count(QString::fromStdString(path), static_cast<qint64>(n));
      }
    }
    collection_.sorter().set_ascending(sort_ascending_);
    collection_.set_items(std::move(items));
    if (!filter_search_.filter_text().isEmpty()) {
      if (filter_expression_needs_content_io(filter_search_.filter_text())
          || set_membership::pure_set_query(filter_search_.filter_text().toStdString()).has_value()
          || set_membership::pure_set_or_queries(filter_search_.filter_text().toStdString()).has_value()) {
        request_async_filter();
      } else {
        collection_.set_name_filter(filter_search_.filter_text().toStdString());
      }
    }
    refresh_list();
    apply_pending_nav_scroll();
    request_thumbnails_for_visible();
  rebuild_quick_filters();
    return;
  }

  fs::Location load_loc = location_;
  if (location_.is_archive()) {
    const auto resolved = archive_manager_.resolved_directory(location_);
    if (!resolved) {
      set_status(QStringLiteral("Archive not ready"));
      return;
    }
    load_loc = fs::Location::from_path(*resolved);
  }

  const quint64 gen = list_workers_.next_dir_load_generation();
  const QString path = QString::fromStdString(load_loc.as_path().string());
  const QString short_path = [&path] {
    if (path.size() <= 48) {
      return path;
    }
    return QStringLiteral("…") + path.right(45);
  }();
  const QString activity =
      soft ? QStringLiteral("Refreshing %1…").arg(short_path)
           : QStringLiteral("Loading %1…").arg(short_path);
  set_status(activity);
  ActivityMonitor::instance().set_task(QStringLiteral("dir-load"), activity, -1, -1);
  update_busy_indicator(activity);

  // Hard navigation: clear immediately so the old directory does not linger.
  // Soft (watcher): keep showing the previous listing until the worker finishes.
  if (!soft) {
    view_stack_->show_loading(location_);
    if (model_ != nullptr) {
      model_->clear_launch_flash();
    }
    collection_.clear();
    refresh_list();
    // No nested event loop here (a processEvents() "so the empty list paints"
    // would let timers, watcher ticks and other navigations re-enter this
    // function half way through). Everything below only posts queued calls to
    // the worker, so the GUI repaints as soon as we return.
  }

  if (list_workers_.dir_load() == nullptr) {
    dismiss_directory_load();
    return;
  }
  // Supersede any in-flight listing (especially important when soft refreshes stack up).
  QMetaObject::invokeMethod(list_workers_.dir_load(), "cancel", Qt::QueuedConnection);
  QMetaObject::invokeMethod(list_workers_.dir_load(), "load", Qt::QueuedConnection,
                            Q_ARG(QString, path), Q_ARG(quint64, gen));
}

void MainWindow::on_directory_loaded(quint64 generation, std::vector<fs::FileInfo> items)
{
  qInfo().noquote() << QStringLiteral("directory_loaded gen=%1 items=%2")
                           .arg(generation)
                           .arg(items.size());

  if (generation != list_workers_.dir_load_generation() || search_session_.active) {
    return;
  }
  view_stack_->hide_loading();
  ActivityMonitor::instance().clear_task(QStringLiteral("dir-load"));
  update_busy_indicator({});
  if (view_mode_ == ViewMode::Treemap) {
    refresh_treemap_from_cache();
  }
  // "New" badge: paths that appeared since we last listed this location.
  // Keep marks across soft watcher reloads (Python keeps _new until the item
  // is gone / the directory is left). Only clear when navigating away.
  if (model_ != nullptr) {
    model_->clear_child_counts();
    QSet<QString> next_paths;
    next_paths.reserve(static_cast<int>(items.size()));
    for (const auto& fi : items) {
      next_paths.insert(QString::fromStdString(fi.path().string()));
    }
    if (dir_session_.known_paths_location != location_) {
      // Different folder (or first load): no "new" stickers for the initial set.
      model_->clear_new_marks();
    } else if (!dir_session_.known_paths.empty()) {
      for (const QString& p : next_paths) {
        if (!dir_session_.known_paths.contains(p)) {
          model_->mark_new(p);
        }
      }
      // Drop thumbs for paths that vanished; drop "new" marks for those too.
      for (const QString& p : dir_session_.known_paths) {
        if (!next_paths.contains(p)) {
          model_->clear_thumbnail(p);
        }
      }
      model_->prune_new_marks(next_paths);
    }
    dir_session_.known_paths = next_paths;
    dir_session_.known_paths_location = location_;
  }
  collection_.sorter().set_ascending(sort_ascending_);
  const bool soft = dir_session_.soft_reload;
  dir_session_.soft_reload = false;
  const bool content_filter = filter_runs_on_worker();
  // Soft watcher refresh: merge into the existing collection — survivors keep
  // their place, newcomers go to the end — and do not re-sort. A watched
  // directory that keeps changing (downloads) must not shuffle under the user;
  // the order is restored on an explicit Reload or sort change, and the Reload
  // button shows when it is out of date.
  const bool keep_order = soft && !collection_.empty();
  if (keep_order) {
    // Avoid rebuild_visible when content matchers would hit the GUI thread.
    collection_.merge_items(std::move(items), !content_filter);
  } else {
    collection_.set_items_unsorted(std::move(items));
  }
  if (!filter_search_.filter_text().isEmpty()) {
    if (content_filter) {
      // Keep previous visible list until FilterWorker finishes (no empty flash).
      request_async_filter(/*keep_previous_visible=*/true);
      if (keep_order) {
        dir_session_.keep_order_filter_generation = list_workers_.filter_generation();
      }
    } else {
      collection_.set_name_filter(filter_search_.filter_text().toStdString());
    }
  }
  // Hard navigation paints ASAP (then again once sorted).
  if (!soft) {
    refresh_list();
    apply_pending_nav_scroll();
  }
  set_status(QStringLiteral("%1 items").arg(
      soft ? dir_session_.known_paths.size() : collection_.visible_items().size()));
  // Content filters own the visible list via FilterWorker; replace_items_sorted would
  // rebuild_visible with matchers (GUI I/O) or wipe the async filter result.
  if (keep_order) {
    if (!content_filter) {
      if (!collection_.items_in_sort_order()) {
        set_view_stale(true);
      }
      refresh_list_preserving_selection();
    }
  } else if (!content_filter) {
    request_async_sort();
  }
  request_thumbnails_for_visible();
  rebuild_quick_filters();
}

void MainWindow::on_directory_load_failed(quint64 generation, QString error)
{
  qWarning().noquote() << QStringLiteral("directory_load_failed gen=%1: %2")
                              .arg(generation)
                              .arg(error);

  if (generation != list_workers_.dir_load_generation()) {
    return;
  }
  view_stack_->hide_loading();
  ActivityMonitor::instance().clear_task(QStringLiteral("dir-load"));
  update_busy_indicator({});
  set_status(error);
  if (message_area_ != nullptr) {
    message_area_->show_error(error);
  }
}

void MainWindow::start_watcher_for_location()
{
  watcher_.stop();
  if (location_.is_tag() || location_.is_set()) {
    return;
  }
  if (location_.is_archive()) {
    // Watch the archive *file* (TOC / replacement) and the extract tree when
    // ready (member content under the cache).
    std::vector<std::filesystem::path> paths;
    paths.push_back(location_.as_path());
    if (const auto resolved = archive_manager_.resolved_directory(location_)) {
      paths.push_back(*resolved);
    }
    watcher_.set_location(fs::Location::from_archive(location_.as_path(), location_.entry_path()));
    watcher_.set_watch_paths(std::move(paths));
    watcher_.start();
    return;
  }
  watcher_.set_location(location_);
  watcher_.set_extra_paths({});
  watcher_.start();
}

void MainWindow::on_archive_ready(const fs::Location& archive_location,
                                  const std::filesystem::path& extracted_root)
{
  (void)extracted_root;
  QApplication::restoreOverrideCursor();
  // Refresh if we are still viewing this archive (or a path inside it).
  if (!location_.is_archive() || location_.as_path() != archive_location.as_path()) {
    return;
  }
  set_status(QStringLiteral("Archive ready — %1")
                             .arg(QString::fromStdString(archive_location.as_path().filename().string())));
  start_watcher_for_location();
  on_directory_changed();
}

void MainWindow::on_archive_failed(const fs::Location& archive_location, const QString& message)
{
  QApplication::restoreOverrideCursor();
  if (!location_.is_archive() || location_.as_path() != archive_location.as_path()) {
    return;
  }
  QMessageBox::warning(this, QStringLiteral("Archive"), message);
  set_status(message);
  // Fall back to parent directory so the user is not stuck on a failed archive view.
  open_location(fs::Location::from_path(archive_location.as_path().parent_path()), false);
}

void MainWindow::rebuild_quick_filters()
{
  if (quick_filter_bar_ == nullptr) {
    return;
  }
  QString cur;
  if (!location_.is_archive()) {
    cur = QString::fromStdString(location_.as_path().string());
  } else {
    cur = QString::fromStdString(location_.as_path().string()); // archive file path
  }
  quick_filter_bar_->set_current_directory(cur);
  quick_filter_bar_->rebuild_from_items(collection_.items());
  quick_filter_bar_->set_active_expression(filter_search_.filter_text());
}

void MainWindow::on_directory_load_progress(quint64 generation, int entries_seen)
{
  if (generation != list_workers_.dir_load_generation()) {
    return;
  }
  view_stack_->set_loading_progress(entries_seen);
  const QString label = QStringLiteral("Loading… %1 entries").arg(entries_seen);
  set_status(label);
  ActivityMonitor::instance().set_task(QStringLiteral("dir-load"), label, entries_seen, -1);
  update_busy_indicator(label);
}

} // namespace dirtoo::app

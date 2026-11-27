// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"

#include "location_menu_helpers.hpp"
#include "directory_pane.hpp"
#include "open_history.hpp"
#include "history_menu.hpp"
#include <QElapsedTimer>

namespace dirtoo::app {

void MainWindow::on_focus_location()
{
  auto& chrome = left_pane_active_ ? directory_pane_->location_chrome() : location_chrome_;
  chrome.focus_line_edit(Qt::ShortcutFocusReason);
}

MainWindow* MainWindow::open_new_window(const fs::Location& location)
{
  auto* win = new MainWindow;
  win->setAttribute(Qt::WA_DeleteOnClose);
  win->open_location(location);
  win->show();
  win->raise();
  win->activateWindow();
  return win;
}

void MainWindow::on_new_window()
{
  open_new_window(location_);
}

void MainWindow::on_breadcrumb_location_new_window(const fs::Location& location)
{
  open_new_window(location);
}

void MainWindow::on_breadcrumb_location(const fs::Location& location)
{
  open_location(location);
}


void MainWindow::show_location_buttons()
{
  location_chrome_.show_buttons();
}





void MainWindow::on_parent_new_window()
{
  open_new_window(location_.parent());
}

namespace {

/// Menus rebuilt on aboutToShow must be instant; report slow builds.
class MenuBuildTimer {
public:
  explicit MenuBuildTimer(const char* name)
      : name_(name)
  {
    timer_.start();
  }
  ~MenuBuildTimer()
  {
    const qint64 ms = timer_.elapsed();
    if (ms >= 50) {
      qWarning().noquote() << QStringLiteral("dirtoo: %1 menu took %2 ms to build")
                                  .arg(QLatin1String(name_))
                                  .arg(ms);
    } else {
      qDebug().noquote() << QStringLiteral("%1 menu built in %2 ms")
                                .arg(QLatin1String(name_))
                                .arg(ms);
    }
  }

private:
  const char* name_;
  QElapsedTimer timer_;
};

} // namespace

void MainWindow::on_rebuild_history_menu()
{
  const MenuBuildTimer timing("History");
  if (history_menu_ == nullptr) {
    return;
  }
  history_menu_->clear();
  history_menu_->addAction(theme_icon("go-previous", "arrow-left"), QStringLiteral("Back"), this,
                           &MainWindow::on_go_back);
  history_menu_->addAction(theme_icon("go-next", "arrow-right"), QStringLiteral("Forward"), this,
                           &MainWindow::on_go_forward);
  history_menu_->addSeparator();

  // Folder / location history — most recent first.
  std::vector<fs::Location> locs;
  int count = 0;
  for (auto it = nav_history_.unique_locations().rbegin();
       it != nav_history_.unique_locations().rend() && count < 35; ++it, ++count) {
    locs.push_back(*it);
  }
  add_location_menu_entries(
      history_menu_, locs, this,
      [this](const fs::Location& loc) { open_location(loc); },
      [this](const fs::Location& loc) { open_new_window(loc); });
}

void MainWindow::on_rebuild_recent_opens_menu()
{
  const MenuBuildTimer timing("Recently Opened");
  if (recent_opens_menu_ == nullptr) {
    return;
  }
  populate_recent_opens_menu(recent_opens_menu_, 30);
  recent_opens_menu_->addSeparator();
  recent_opens_menu_->addAction(theme_icon("view-history", "document-open-recent"),
                                QStringLiteral("Open History…"), this, [this] {
                                  show_open_history_dialog(this, [this](const QString& dir) {
                                    open_location(fs::Location::from_path(dir.toStdString()));
                                  });
                                });
}

void MainWindow::on_toggle_bookmark()
{
  toggle_bookmark_at(left_pane_active_ ? directory_pane_->location() : location_);
}

void MainWindow::toggle_bookmark_at(const fs::Location& location)
{
  if (location.empty()) {
    return;
  }
  const bool now = bookmarks_.toggle(location);
  if (message_area_ != nullptr) {
    if (now) {
      message_area_->show_info(QStringLiteral("Bookmark added"));
    } else {
      message_area_->show_info(QStringLiteral("Bookmark removed"));
    }
  }
  set_status(now ? QStringLiteral("Bookmarked") : QStringLiteral("Bookmark removed"));
  sync_pane_bookmarks();
  rebuild_sidebar_places();
}

void MainWindow::sync_pane_bookmarks()
{
  location_chrome_.set_bookmarked(!location_.empty() && bookmarks_.contains(location_));
  const auto& left = directory_pane_->location();
  directory_pane_->location_chrome().set_bookmarked(!left.empty() && bookmarks_.contains(left));
}

void MainWindow::on_rebuild_bookmarks_menu()
{
  const MenuBuildTimer timing("Bookmarks");
  if (bookmarks_menu_ == nullptr) {
    return;
  }
  bookmarks_menu_->clear();

  const auto& location = left_pane_active_ ? directory_pane_->location() : location_;
  if (location.empty()) {
    auto* act = bookmarks_menu_->addAction(QStringLiteral("No location to bookmark"));
    act->setEnabled(false);
  } else if (bookmarks_.contains(location)) {
    bookmarks_menu_->addAction(theme_icon("bookmark-remove", "list-remove"),
                               QStringLiteral("Remove Bookmark for This Location"), this,
                               &MainWindow::on_toggle_bookmark);
  } else {
    bookmarks_menu_->addAction(theme_icon("bookmark-new", "list-add"),
                               QStringLiteral("Bookmark This Location"), this,
                               &MainWindow::on_toggle_bookmark);
  }
  bookmarks_menu_->addSeparator();

  const auto entries = bookmarks_.entries();
  if (entries.empty()) {
    auto* act = bookmarks_menu_->addAction(QStringLiteral("(no bookmarks yet)"));
    act->setEnabled(false);
    return;
  }

  add_location_menu_entries(
      bookmarks_menu_, entries, this,
      [this](const fs::Location& loc) { open_location(loc); },
      [this](const fs::Location& loc) { open_new_window(loc); });
}

} // namespace dirtoo::app

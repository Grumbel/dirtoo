// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "directory_pane.hpp"
#include "file_list_model.hpp"
#include "file_views.hpp"
#include "graphics_file_view.hpp"
#include "treemap_view.hpp"
#include "navigation_history.hpp"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QStackedWidget>
#include <QThread>

using dirtoo::app::DirectoryPane;
using dirtoo::app::NavigationHistory;
using dirtoo::app::PaneLayout;
using dirtoo::fs::Location;

TEST_CASE("Trail history remembers the source of sibling navigation", "[navigation][trail]")
{
  const auto parent = Location::from_path_unchecked("/parent");
  const auto first = Location::from_path_unchecked("/parent/first");
  const auto second = Location::from_path_unchecked("/parent/second");
  const auto leaf = Location::from_path_unchecked("/parent/second/leaf");
  NavigationHistory history;

  history.push(parent, true);
  CHECK(history.previous_directory().empty());
  history.push(first, true);
  CHECK(history.previous_directory() == parent);
  history.push(second, true, 0, history.previous_directory());
  CHECK(history.previous_directory() == parent);
  history.push(second.with_filter("*.png"), true);
  CHECK(history.previous_directory() == parent);
  history.push(leaf, true);
  CHECK(history.previous_directory() == second);

  REQUIRE(history.go_back());
  CHECK(history.previous_directory() == parent);
  REQUIRE(history.go_back());
  REQUIRE(history.go_back());
  CHECK(history.previous_directory() == parent);
  REQUIRE(history.go_forward());
  CHECK(history.previous_directory() == parent);
}

TEST_CASE("Directory pane supports independent browsing and trail clicks", "[gui][trail]")
{
  int argc = 1;
  char program[] = "tests";
  char* argv[] = {program, nullptr};
  QApplication app(argc, argv);
  QTemporaryDir temp;
  REQUIRE(temp.isValid());
  QDir root(temp.path());
  REQUIRE(root.mkpath(QStringLiteral("left/child")));
  REQUIRE(root.mkpath(QStringLiteral("right/other")));

  const auto left = Location::from_path(root.filePath(QStringLiteral("left")).toStdString());
  const auto child = left.join("child");
  const auto right = Location::from_path(root.filePath(QStringLiteral("right")).toStdString());
  DirectoryPane pane(nullptr);
  auto* stack = pane.findChild<QStackedWidget*>();
  auto* list = pane.findChild<QListView*>();
  auto* address = pane.findChild<QLineEdit*>();
  REQUIRE(stack);
  REQUIRE(list);
  REQUIRE(address);

  const auto wait_for_row = [&](const QString& name) {
    QElapsedTimer timer;
    timer.start();
    const auto loaded = [&] {
      return list->model()->rowCount() == 1 && list->model()->index(0, 0).data().toString() == name;
    };
    while (!loaded() && timer.elapsed() < 5000) {
      QApplication::processEvents();
      QThread::msleep(1);
    }
    REQUIRE(loaded());
  };

  Location trail_target;
  QObject::connect(&pane, &DirectoryPane::trail_directory_activated, &pane,
                   [&](const Location& target) { trail_target = target; });

  pane.set_layout(PaneLayout::Tiled, left, {});
  CHECK_FALSE(address->isReadOnly());
  wait_for_row(QStringLiteral("child"));
  dirtoo::app::FileListModel source_model;
  QWidget source_parent;
  const auto source = dirtoo::app::FileViewStack::create(&source_parent, &source_model);
  source.list->setViewMode(QListView::ListMode);
  source.list->setGridSize(QSize(250, 42));
  pane.sync_presentation(dirtoo::app::ViewMode::List, source, source_model);
  CHECK(stack->currentWidget() == list);
  CHECK(list->gridSize() == source.list->gridSize());
  emit list->activated(list->model()->index(0, 0));
  CHECK(address->text() == QString::fromStdString(child.as_path().string()));
  CHECK(trail_target.empty());

  pane.set_layout(PaneLayout::Trail, right, left);
  CHECK(address->isReadOnly());
  wait_for_row(QStringLiteral("child"));
  const auto* detail = pane.findChild<QTreeView*>();
  REQUIRE(detail);
  source.detail->setColumnHidden(1, true);
  pane.sync_presentation(dirtoo::app::ViewMode::Detail, source, source_model);
  CHECK(stack->currentWidget() == detail);
  CHECK(detail->isColumnHidden(1));

  auto* icons = pane.findChild<dirtoo::app::GraphicsFileView*>();
  REQUIRE(icons);
  source.icons->set_tile_size(QSize(160, 192));
  pane.sync_presentation(dirtoo::app::ViewMode::Icons, source, source_model);
  CHECK(stack->currentWidget() == icons);
  CHECK(icons->tile_size() == source.icons->tile_size());
  QApplication::processEvents();
  auto* viewport = icons->viewport();
  QPoint tile(-1, -1);
  for (int y = 4; y < viewport->height() && tile.x() < 0; y += 8) {
    for (int x = 4; x < viewport->width(); x += 8) {
      if (icons->index_at(QPoint(x, y)).isValid()) {
        tile = QPoint(x, y);
        break;
      }
    }
  }
  REQUIRE(tile.x() >= 0);
  const auto global = viewport->mapToGlobal(tile);
  QMouseEvent press(QEvent::MouseButtonPress, tile, global,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, tile, global,
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(viewport, &press);
  QApplication::sendEvent(viewport, &release);
  CHECK(trail_target == child);
  pane.sync_presentation(dirtoo::app::ViewMode::RelativeIcons, source, source_model);
  CHECK(icons->relative_size());

  pane.sync_presentation(dirtoo::app::ViewMode::Treemap, source, source_model);
  CHECK(qobject_cast<dirtoo::app::TreemapView*>(stack->currentWidget()));
  CHECK(address->text() == QString::fromStdString(left.as_path().string()));

  pane.set_layout(PaneLayout::Single, right, left);
  CHECK(pane.isHidden());
  pane.set_layout(PaneLayout::Tiled, right, left);
  CHECK(address->text() == QString::fromStdString(child.as_path().string()));
}

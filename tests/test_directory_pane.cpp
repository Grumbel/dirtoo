// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "directory_pane.hpp"
#include "file_list_model.hpp"
#include "location_button_bar.hpp"
#include "file_views.hpp"
#include "graphics_file_view.hpp"
#include "treemap_view.hpp"
#include "navigation_history.hpp"
#include "location_menu_helpers.hpp"
#include "quick_filter_bar.hpp"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QSettings>
#include <QToolButton>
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

  const int current = history.index();
  history.set_current_trail_source(second);
  CHECK(history.index() == current);
  CHECK(history.previous_directory() == second);
  REQUIRE(history.go_back());
  CHECK(history.previous_directory() == parent);
  REQUIRE(history.go_forward());
  CHECK(history.previous_directory() == second);
}

TEST_CASE("Directory pane supports independent browsing and trail clicks", "[gui][trail]")
{
  int argc = 1;
  char program[] = "tests";
  char* argv[] = {program, nullptr};
  QApplication app(argc, argv);
  QTemporaryDir temp;
  REQUIRE(temp.isValid());
  const auto old_config = qgetenv("XDG_CONFIG_HOME");
  const auto restore_config = qScopeGuard([old_config] {
    if (old_config.isNull()) {
      qunsetenv("XDG_CONFIG_HOME");
    } else {
      qputenv("XDG_CONFIG_HOME", old_config);
    }
  });
  qputenv("XDG_CONFIG_HOME", temp.filePath(QStringLiteral("config")).toUtf8());
  QDir root(temp.path());
  REQUIRE(root.mkpath(QStringLiteral("left/child")));
  REQUIRE(root.mkpath(QStringLiteral("right/other")));

  const auto left = Location::from_path(root.filePath(QStringLiteral("left")).toStdString());
  const auto child = left.join("child");
  const auto right = Location::from_path(root.filePath(QStringLiteral("right")).toStdString());
  DirectoryPane pane(nullptr);
  auto* stack = pane.findChild<QStackedWidget*>();
  auto* list = pane.findChild<QListView*>();
  auto* address = pane.location_chrome().edit();
  REQUIRE(stack);
  REQUIRE(list);
  REQUIRE(address);
  REQUIRE(pane.location_chrome().buttons());

  const auto wait_for = [](const auto& condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 5000) {
      QApplication::processEvents();
      QThread::msleep(1);
    }
    REQUIRE(condition());
  };
  const auto wait_for_row = [&](const QString& name) {
    wait_for([&] {
      return list->model()->rowCount() == 1 && list->model()->index(0, 0).data().toString() == name;
    });
  };
  auto* filter = pane.findChild<QLineEdit*>(QStringLiteral("left_filter_edit"));
  REQUIRE(filter);
  const auto check_filter = [&] {
    filter->setText(QStringLiteral("*.png"));
    wait_for([&] { return list->model()->rowCount() == 0; });
    pane.clear_filter();
    wait_for_row(QStringLiteral("child"));
  };

  auto* quick_filters = pane.findChild<dirtoo::app::QuickFilterBar*>();
  REQUIRE(quick_filters);
  dirtoo::app::QuickFilterBar peer;
  peer.set_current_directory(QString::fromStdString(left.as_path().string()));
  const auto button = [](const dirtoo::app::QuickFilterBar& bar, const QString& label) -> QToolButton* {
    for (auto* candidate : bar.findChildren<QToolButton*>()) {
      if (!candidate->isHidden() && candidate->text() == label) {
        return candidate;
      }
    }
    return nullptr;
  };
  const auto expression = QStringLiteral("*.png");

  int menu_requests = 0;
  Location menu_location;
  std::vector<dirtoo::fs::FileInfo> menu_selection;
  QObject::connect(&pane, &DirectoryPane::context_menu_requested, &pane,
                   [&](const QPoint&, const Location& location,
                       const std::vector<dirtoo::fs::FileInfo>& selection) {
                     ++menu_requests;
                     menu_location = location;
                     menu_selection = selection;
                   });
  Location trail_target;
  QObject::connect(&pane, &DirectoryPane::trail_directory_activated, &pane,
                   [&](const Location& target) { trail_target = target; });

  pane.set_layout(PaneLayout::Tiled, left, {});
  QLabel* loading_path = nullptr;
  for (auto* label : stack->findChildren<QLabel*>()) {
    if (label->text() == QString::fromStdString(left.as_path().string())) {
      loading_path = label;
      break;
    }
  }
  REQUIRE(loading_path);
  CHECK(loading_path->isVisibleTo(stack));
  pane.set_view_mode(dirtoo::app::ViewMode::List);
  CHECK(loading_path->isVisibleTo(stack));
  wait_for_row(QStringLiteral("child"));
  CHECK_FALSE(loading_path->isVisibleTo(stack));
  dirtoo::app::FileListModel source_model;
  QWidget source_parent;
  const auto source = dirtoo::app::FileViewStack::create(&source_parent, &source_model);
  source.select(dirtoo::app::ViewMode::Detail);
  pane.set_view_mode(dirtoo::app::ViewMode::List);
  CHECK(stack->currentWidget() == list);
  const auto list_zoom = list->iconSize();
  pane.zoom_by(1);
  CHECK(list->iconSize().width() > list_zoom.width());
  const auto zoomed_list = list->iconSize();
  CHECK(source.stack->currentWidget() == source.detail);
  emit list->activated(list->model()->index(0, 0));
  CHECK(address->text() == QString::fromStdString(child.as_path().string()));
  CHECK(trail_target.empty());

  pane.set_layout(PaneLayout::Trail, right, left);
  wait_for_row(QStringLiteral("child"));
  check_filter();
  auto* pin = button(*quick_filters, QStringLiteral("Pin filter"));
  REQUIRE(pin);
  wait_for([&] { return pin->isEnabled(); });
  filter->setText(expression);
  pin->click();
  pane.clear_filter();
  REQUIRE(button(peer, expression));
  wait_for([&] { return button(*quick_filters, expression) != nullptr; });
  auto* chip = button(*quick_filters, expression);
  chip->click();
  CHECK(filter->text() == expression);
  CHECK(chip->isChecked());
  CHECK_FALSE(button(peer, expression)->isChecked());
  wait_for([&] { return list->model()->rowCount() == 0; });
  chip->click();
  wait_for_row(QStringLiteral("child"));
  dirtoo::app::QuickFilterBar::finish_saving_pins();
  const QSettings saved_pins(temp.filePath(QStringLiteral("config/dirtoo/quick_filters.ini")),
                             QSettings::IniFormat);
  CHECK(saved_pins.value(QStringLiteral("pins/1/expression")).toString() == expression);
  auto* detail = pane.findChild<QTreeView*>();
  REQUIRE(detail);
  source.detail->setColumnHidden(1, true);
  pane.sync_view_preferences(source, source_model, 0, 0);
  pane.set_view_mode(dirtoo::app::ViewMode::Detail);
  CHECK(stack->currentWidget() == detail);
  CHECK(detail->isColumnHidden(1));
  QApplication::processEvents();
  const auto row = detail->model()->index(0, 0);
  CHECK_FALSE(row.data(dirtoo::app::IsTrailTargetRole).toBool());
  pane.set_trail_location(child.with_filter("*.png"), left);
  CHECK(row.data(dirtoo::app::IsTrailTargetRole).toBool());
  CHECK_FALSE(detail->selectionModel()->isSelected(row));
  pane.set_trail_location(right, left);
  CHECK_FALSE(row.data(dirtoo::app::IsTrailTargetRole).toBool());
  emit detail->customContextMenuRequested(detail->visualRect(row).center());
  REQUIRE(menu_requests == 1);
  REQUIRE(menu_selection.size() == 1);
  CHECK(menu_selection.front().location() == child);
  CHECK(menu_location == left);
  emit detail->customContextMenuRequested(detail->viewport()->rect().bottomLeft());
  CHECK(menu_requests == 2);
  CHECK(menu_selection.empty());

  auto* icons = pane.findChild<dirtoo::app::GraphicsFileView*>();
  REQUIRE(icons);
  pane.set_view_mode(dirtoo::app::ViewMode::Icons);
  CHECK(stack->currentWidget() == icons);
  const auto source_tile_size = source.icons->tile_size();
  const auto left_tile_size = icons->tile_size();
  pane.zoom_by(1);
  CHECK(icons->tile_size().width() > left_tile_size.width());
  CHECK(source.icons->tile_size() == source_tile_size);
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
  QContextMenuEvent context(QContextMenuEvent::Mouse, tile, global);
  QApplication::sendEvent(viewport, &context);
  CHECK(menu_requests == 3);
  REQUIRE(menu_selection.size() == 1);
  CHECK(menu_selection.front().location() == child);
  Location trail_source;
  QObject::connect(&pane, &DirectoryPane::trail_source_changed, &pane,
                   [&](const Location& source) { trail_source = source; });
  trail_target = {};
  emit pane.location_chrome().location_activated(right);
  CHECK(pane.location() == right);
  CHECK(trail_source == right);
  CHECK_FALSE(button(*quick_filters, expression));
  CHECK(trail_target.empty());
  pane.set_trail_location(child, left);
  pane.set_view_mode(dirtoo::app::ViewMode::List);
  wait_for_row(QStringLiteral("child"));
  CHECK(list->model()->index(0, 0).data(dirtoo::app::IsTrailTargetRole).toBool());
  pane.set_view_mode(dirtoo::app::ViewMode::RelativeIcons);
  CHECK(icons->relative_size());

  pane.set_view_mode(dirtoo::app::ViewMode::Treemap);
  CHECK(qobject_cast<dirtoo::app::TreemapView*>(stack->currentWidget()));
  CHECK(address->text() == QString::fromStdString(left.as_path().string()));

  pane.set_layout(PaneLayout::Single, right, left);
  CHECK(pane.isHidden());
  pane.set_layout(PaneLayout::Tiled, right, left);
  CHECK(address->text() == QString::fromStdString(child.as_path().string()));
  pane.set_view_mode(dirtoo::app::ViewMode::List);
  CHECK(list->iconSize() == zoomed_list);
  emit pane.location_chrome().location_activated(left);
  CHECK(pane.location() == left);
  CHECK(pane.history().can_go_back());
  wait_for_row(QStringLiteral("child"));
  check_filter();
  wait_for([&] { return button(*quick_filters, expression) != nullptr; });
  button(*quick_filters, expression)->click();
  wait_for([&] { return list->model()->rowCount() == 0; });
  pane.clear_filter();
  wait_for_row(QStringLiteral("child"));
  CHECK_FALSE(list->model()->index(0, 0).data(dirtoo::app::IsTrailTargetRole).toBool());
}

TEST_CASE("History/bookmark menu labels keep filter and search queries", "[gui][history]")
{
  using dirtoo::app::location_menu_label;
  const auto base = dirtoo::fs::Location::from_path("/tmp/dirtoo-test-menu");
  REQUIRE(location_menu_label(base) == QStringLiteral("/tmp/dirtoo-test-menu"));

  const auto filtered = base.with_filter("*.png");
  const QString label = location_menu_label(filtered);
  REQUIRE(label.contains(QStringLiteral("filter=")));
  REQUIRE(label != location_menu_label(base));

  const auto searched = base.with_filter_and_search("", "readme");
  REQUIRE(location_menu_label(searched).contains(QStringLiteral("search=")));
}

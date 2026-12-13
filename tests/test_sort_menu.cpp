// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sort_menu_actions.hpp"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QMenu>
#include <QToolButton>

TEST_CASE("Sort menus reflect restored settings and changes from either menu", "[gui][sort]")
{
  using dirtoo::collection::SortKey;
  int argc = 1;
  char name[] = "tests";
  char* argv[] = {name, nullptr};
  QApplication app(argc, argv);
  QToolButton button;
  QMenu popup;
  QMenu menu;
  dirtoo::app::SortMenuActions toolbar, menubar;
  SortKey key = SortKey::Size;
  int changes = 0;
  auto sync = [&](bool ascending) {
    toolbar.sync(key, ascending);
    menubar.sync(key, ascending);
  };
  auto select = [&](SortKey next) {
    ++changes;
    key = next;
    sync(true);
  };
  auto order = [&](bool ascending) {
    ++changes;
    sync(ascending);
  };
  toolbar.populate(popup, &button, select, order);
  menubar.populate(menu, nullptr, select, order);
  auto action = [](QMenu& source, const QString& title) -> QAction* {
    for (auto* item : source.actions()) {
      if (item->text() == title) {
        return item;
      }
    }
    FAIL("Missing action " << title.toStdString());
  };

  sync(false);
  CHECK(changes == 0);
  CHECK(button.text() == QStringLiteral("Size"));
  CHECK(action(popup, "Size")->isChecked());
  CHECK_FALSE(action(popup, "Name")->isChecked());
  CHECK(action(menu, "By Size")->isChecked());
  CHECK(action(menu, "Reverse Order")->isChecked());
  CHECK(action(popup, "Descending")->isChecked());

  action(popup, "Ascending")->trigger();
  CHECK_FALSE(action(popup, "Descending")->isChecked());
  CHECK_FALSE(action(menu, "Reverse Order")->isChecked());
  action(menu, "Reverse Order")->trigger();
  CHECK_FALSE(action(popup, "Ascending")->isChecked());
  CHECK(action(popup, "Descending")->isChecked());

  action(menu, "By Extension")->trigger();
  CHECK(button.text() == QStringLiteral("Extension"));
  CHECK(action(popup, "Extension")->isChecked());
  CHECK_FALSE(action(popup, "Size")->isChecked());
  CHECK(action(popup, "Ascending")->isChecked());
  action(popup, "Permissions")->trigger();
  CHECK(action(menu, "By Permissions")->isChecked());
  CHECK(changes == 4);
}

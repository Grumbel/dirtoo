// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sort_menu_actions.hpp"
#include "theme_icons.hpp"

#include <QActionGroup>
#include <QMenu>
#include <QToolButton>

namespace dirtoo::app {

void SortMenuActions::populate(QMenu& menu, QToolButton* button,
                               std::function<void(collection::SortKey)> select_key,
                               std::function<void(bool)> select_order)
{
  using collection::SortKey;
  button_ = button;
  auto* group = new QActionGroup(&menu);
  auto add = [&](SortKey key, const char* short_title, const char* title) {
    auto* action = menu.addAction(QString::fromUtf8(button ? short_title : title));
    keys_.emplace(key, action);
    action->setCheckable(true);
    group->addAction(action);
    QObject::connect(action, &QAction::triggered, &menu, [select_key, key] { select_key(key); });
  };
  add(SortKey::Name, "Name", "By Name");
  add(SortKey::Size, "Size", "By Size");
  add(SortKey::Extension, "Extension", "By Extension");
  add(SortKey::Modified, "Modified", "By Date");
  add(SortKey::Type, "Type", "By Type");
  menu.addSeparator();
  add(SortKey::Width, "Width", "By Width");
  add(SortKey::Height, "Height", "By Height");
  add(SortKey::Resolution, "Dimensions", "By Resolution");
  add(SortKey::AspectRatio, "Aspect", "By Aspect Ratio");
  add(SortKey::Duration, "Duration", "By Duration");
  add(SortKey::Framerate, "FPS", "By Framerate");
  menu.addSeparator();
  add(SortKey::Permissions, "Permissions", "By Permissions");
  add(SortKey::Random, "Random", "Random Shuffle");
  menu.addSeparator();
  if (button) {
    auto* order = new QActionGroup(&menu);
    ascending_ = menu.addAction(QStringLiteral("Ascending"));
    descending_ = menu.addAction(QStringLiteral("Descending"));
    for (auto* action : {ascending_, descending_}) {
      action->setCheckable(true);
      order->addAction(action);
    }
    QObject::connect(ascending_, &QAction::triggered, &menu, [select_order] { select_order(true); });
    QObject::connect(descending_, &QAction::triggered, &menu, [select_order] { select_order(false); });
  } else {
    descending_ = menu.addAction(QStringLiteral("Reverse Order"));
    descending_->setCheckable(true);
    QObject::connect(descending_, &QAction::triggered, &menu,
                     [select_order](bool reverse) { select_order(!reverse); });
  }
}

void SortMenuActions::sync(collection::SortKey key, bool ascending)
{
  auto* action = keys_.at(key);
  action->setChecked(true);
  descending_->setChecked(!ascending);
  if (button_) {
    ascending_->setChecked(ascending);
    button_->setIcon(theme_icon(ascending ? "view-sort-ascending" : "view-sort-descending", "view-sort"));
    button_->setText(action->text());
  }
}

} // namespace dirtoo::app

// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "dirtoo/collection/sorter.hpp"

#include <functional>
#include <map>

class QAction;
class QMenu;
class QToolButton;

namespace dirtoo::app {

class SortMenuActions {
public:
  void populate(QMenu& menu, QToolButton* button,
                std::function<void(collection::SortKey)> select_key,
                std::function<void(bool)> select_order);
  void sync(collection::SortKey key, bool ascending);

private:
  QToolButton* button_ = nullptr;
  std::map<collection::SortKey, QAction*> keys_;
  QAction* ascending_ = nullptr;
  QAction* descending_ = nullptr;
};

} // namespace dirtoo::app

// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "dirtoo/fs/file_info.hpp"
#include "navigation_history.hpp"

#include <QWidget>

#include <functional>

class QLabel;
class QLineEdit;
class QListView;
class QToolButton;

namespace dirtoo::app {

enum class PaneLayout { Single, Tiled, Trail };

/// Secondary directory browser, with its own location and history in Tiled mode.
class DirectoryPane : public QWidget {
  Q_OBJECT

public:
  explicit DirectoryPane(QWidget* parent);
  void set_layout(PaneLayout layout, const fs::Location& current,
                  const fs::Location& previous);
  void set_trail_location(const fs::Location& previous);
  void set_show_hidden(bool show);
  void refresh();
  void restore_list_focus();

signals:
  void trail_directory_activated(const fs::Location& location);
  void file_activated(const fs::FileInfo& file, const fs::Location& directory);

private:
  class Model;

  void navigate(const fs::Location& location);
  void display(const fs::Location& location);
  void start_load();
  void resolve_tiled_location(std::function<fs::Location()> resolve);
  void activate(const QModelIndex& index, bool directory_only);

  PaneLayout layout_ = PaneLayout::Single;
  NavigationHistory tiled_history_;
  fs::Location displayed_;
  quint64 generation_ = 0;
  quint64 address_request_ = 0;
  bool loading_ = false;
  bool show_hidden_ = false;

  QWidget* controls_ = nullptr;
  QToolButton* back_ = nullptr;
  QToolButton* forward_ = nullptr;
  QToolButton* up_ = nullptr;
  QLineEdit* address_ = nullptr;
  QLabel* status_ = nullptr;
  QListView* list_ = nullptr;
  Model* model_ = nullptr;
};

} // namespace dirtoo::app

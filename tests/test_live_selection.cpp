// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

// Live (watcher) updates add and remove rows while the user has a selection;
// the selected files must stay selected in every view.

#include "file_list_model.hpp"
#include "graphics_file_view.hpp"

#include "dirtoo/collection/file_collection.hpp"
#include "dirtoo/fs/file_info.hpp"
#include "dirtoo/fs/location.hpp"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QItemSelectionModel>
#include <QTreeView>

#include <algorithm>
#include <string>
#include <vector>

using dirtoo::app::FileListModel;
using dirtoo::app::GraphicsFileView;
using dirtoo::collection::FileCollection;
using dirtoo::fs::FileInfo;
using dirtoo::fs::Location;

namespace {

FileInfo entry(const std::string& name)
{
  return FileInfo::synthetic(Location::from_path("/virtual/sel/" + name), name, false, 1);
}

Location loc(const std::string& name)
{
  return Location::from_path("/virtual/sel/" + name);
}

struct App {
  int argc = 1;
  char name[8] = "tests";
  char* argv[2] = {name, nullptr};
  QApplication app{argc, argv};
};

std::vector<std::string> selected_names(const FileListModel& model, const std::vector<int>& rows)
{
  std::vector<std::string> names;
  for (const int r : rows) {
    names.push_back(model.file_at(r)->basename());
  }
  return names;
}

} // namespace

TEST_CASE("Graphics view keeps the selection across live appends and removals", "[gui][live]")
{
  App app;
  FileCollection col;
  col.set_items_unsorted({entry("a"), entry("b"), entry("c"), entry("d")});
  FileListModel model;
  model.set_collection(&col);
  GraphicsFileView view;
  view.resize(800, 600);
  view.set_model(&model);
  view.select_row(1, true);
  view.select_row(3, false);
  REQUIRE(selected_names(model, view.selected_rows()) == std::vector<std::string>{"b", "d"});

  const auto update = col.upsert_in_place({entry("e"), entry("f")});
  model.notify_rows_appended(static_cast<int>(update.appended_rows));
  CHECK(selected_names(model, view.selected_rows()) == std::vector<std::string>{"b", "d"});

  // Removing a row before the selection shifts the selected rows up.
  model.remove_entry(loc("a"));
  CHECK(selected_names(model, view.selected_rows()) == std::vector<std::string>{"b", "d"});

  // Removing a selected row drops just that one.
  model.remove_entry(loc("b"));
  CHECK(selected_names(model, view.selected_rows()) == std::vector<std::string>{"d"});
}

TEST_CASE("Detail view keeps the selection across live appends and removals", "[gui][live]")
{
  App app;
  FileCollection col;
  col.set_items_unsorted({entry("a"), entry("b"), entry("c"), entry("d")});
  FileListModel model;
  model.set_collection(&col);
  QTreeView view;
  view.setModel(&model);
  auto* sel = view.selectionModel();
  sel->select(model.index(1, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  sel->select(model.index(3, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);

  const auto names = [&] {
    std::vector<int> rows;
    for (const auto& idx : sel->selectedRows()) {
      rows.push_back(idx.row());
    }
    std::ranges::sort(rows);
    return selected_names(model, rows);
  };
  REQUIRE(names() == std::vector<std::string>{"b", "d"});

  const auto update = col.upsert_in_place({entry("e")});
  model.notify_rows_appended(static_cast<int>(update.appended_rows));
  CHECK(names() == std::vector<std::string>{"b", "d"});
  model.remove_entry(loc("a"));
  CHECK(names() == std::vector<std::string>{"b", "d"});
}

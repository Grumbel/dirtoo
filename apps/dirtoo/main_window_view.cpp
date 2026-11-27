// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"
#include "treemap_view.hpp"
#include "directory_pane.hpp"
#include "fs_tree_scan_worker.hpp"
#include "view_zoom.hpp"

#include "file_item_delegate.hpp"
#include "app_settings.hpp"
#include <algorithm>

#include <QHeaderView>
#include <QStackedWidget>

namespace dirtoo::app {

void MainWindow::sync_pane_presentation()
{
  const FileViewStack source{view_stack_, tree_view_, icon_view_, graphics_view_, treemap_view_};
  directory_pane_->sync_view_preferences(source, *model_, icon_cell_padding_, icon_spacing_);
}

void MainWindow::apply_icon_zoom()
{
  const FileViewStack views{view_stack_, tree_view_, icon_view_, graphics_view_, treemap_view_};
  views.apply_zoom(view_mode_, zoom_, model_, icon_cell_padding_, icon_spacing_);
  sync_pane_presentation();
}

void MainWindow::apply_icon_detail_level()
{
  if (model_ == nullptr) {
    return;
  }
  if (status_label_ != nullptr
      && (view_mode_ == ViewMode::Icons || view_mode_ == ViewMode::RelativeIcons)) {
    static const char* labels[] = {
        "Icon captions: none",
        "Icon captions: name",
        "Icon captions: name",
        "Icon captions: name + size",
        "Icon captions: name + size + date",
    };
    const int lvl = model_->icon_detail_level();
    set_status(QString::fromUtf8(labels[std::clamp(lvl, 0, 4)]));
  }
}

void MainWindow::on_more_icon_details()
{
  if (left_pane_active_) {
    directory_pane_->change_caption_detail(1);
    return;
  }
  if (model_ == nullptr) {
    return;
  }
  model_->set_icon_detail_level(model_->icon_detail_level() + 1);
  apply_icon_zoom();
  apply_icon_detail_level();
}

void MainWindow::on_less_icon_details()
{
  if (left_pane_active_) {
    directory_pane_->change_caption_detail(-1);
    return;
  }
  if (model_ == nullptr) {
    return;
  }
  model_->set_icon_detail_level(model_->icon_detail_level() - 1);
  apply_icon_zoom();
  apply_icon_detail_level();
}


void MainWindow::on_zoom_in()
{
  if (left_pane_active_) {
    directory_pane_->zoom_by(1);
    return;
  }
  const int max_zi = (view_mode_ == ViewMode::Icons || view_mode_ == ViewMode::RelativeIcons)
                         ? static_cast<int>(std::size(ViewZoom::kIconLevels)) - 1
                         : 6;
  int& zi = zoom_for_current_view();
  if (zi < max_zi) {
    ++zi;
    apply_icon_zoom();
  }
}

void MainWindow::on_zoom_out()
{
  if (left_pane_active_) {
    directory_pane_->zoom_by(-1);
    return;
  }
  int& zi = zoom_for_current_view();
  if (zi > 0) {
    --zi;
    apply_icon_zoom();
  }
}


void MainWindow::set_view_mode(ViewMode mode)
{
  view_mode_ = mode;
  FileViewStack{view_stack_, tree_view_, icon_view_, graphics_view_, treemap_view_}.select(mode);
  if (mode == ViewMode::Detail) {
    if (model_ != nullptr) {
      model_->set_icon_style(false);
    }
    apply_icon_zoom();
    apply_detail_column_visibility();
    request_thumbnails_for_visible();
  } else if (mode == ViewMode::Treemap) {
    sync_pane_presentation();
    refresh_treemap_from_cache();
  } else if (mode == ViewMode::List) {
    if (model_ != nullptr) {
      model_->set_icon_style(false);
      model_->set_icon_detail_level(1);
    }
    apply_icon_zoom();
    request_thumbnails_for_visible();
  } else {
    // Icons or RelativeIcons
    if (model_ != nullptr) {
      model_->set_icon_style(true);
      // List view forces detail level 1; restore a useful multi-line caption LOD for Icons.
      if (model_->icon_detail_level() <= 1) {
        model_->set_icon_detail_level(3);
      }
    }
    if (graphics_view_ != nullptr) {
      graphics_view_->set_relative_size(mode == ViewMode::RelativeIcons);
      graphics_view_->sync_from_model();
    }
    apply_icon_zoom();
    request_thumbnails_for_visible();
  }
  sync_view_actions();
}

void MainWindow::set_active_view_mode(ViewMode mode)
{
  if (left_pane_active_) {
    directory_pane_->set_view_mode(mode);
    sync_view_actions();
  } else {
    set_view_mode(mode);
  }
}

void MainWindow::sync_view_actions()
{
  const auto mode = left_pane_active_ ? directory_pane_->view_mode() : view_mode_;
  QAction* action = nullptr;
  switch (mode) {
  case ViewMode::Detail: action = detail_act_; break;
  case ViewMode::List: action = small_icons_act_; break;
  case ViewMode::Icons: action = icons_act_; break;
  case ViewMode::RelativeIcons: action = relative_icons_act_; break;
  case ViewMode::Treemap: action = treemap_act_; break;
  }
  if (action) {
    action->setChecked(true);
  }
}

void MainWindow::on_view_detail()
{
  set_active_view_mode(ViewMode::Detail);
}

void MainWindow::on_view_icons()
{
  set_active_view_mode(ViewMode::Icons);
}


void MainWindow::on_view_treemap()
{
  set_active_view_mode(ViewMode::Treemap);
  set_status(QStringLiteral("Treemap — folder sizes from FsTreeCache"));
}

void MainWindow::refresh_treemap_from_cache()
{
  if (treemap_view_ == nullptr) {
    return;
  }
  if (location_.empty() || location_.is_tag() || location_.is_set()) {
    treemap_view_->clear();
    return;
  }
  const auto path = location_.as_path();
  auto snap = app_fs_tree_cache().snapshot(path);
  if (!snap) {
    treemap_view_->clear();
    // Kick a background scan if none is running; view will refresh on finish.
    // Worker lives on a long-lived QThread; track in-flight via activity job id.
    if (fs_tree_worker_ != nullptr && fs_tree_activity_job_id_.isEmpty()) {
      on_compute_folder_sizes();
    }
    return;
  }
  treemap_view_->set_root(std::move(snap));
  // Reuse listing thumbnail pipeline for file/dir cells.
  request_thumbnails_for_visible();
}

void MainWindow::on_view_relative_icons()
{
  set_active_view_mode(ViewMode::RelativeIcons);
  set_status(QStringLiteral("Relative Icons — tile size scales with file size"));
}

void MainWindow::on_view_small_icons()
{
  set_active_view_mode(ViewMode::List);
}

void MainWindow::update_detail_row_heights()
{
  if (tree_view_ == nullptr || model_ == nullptr) {
    return;
  }
  const bool variable =
      collection_.group_mode() != collection::GroupMode::None || model_->show_timegaps();
  tree_view_->setUniformRowHeights(!variable);
  tree_view_->doItemsLayout();
}

void MainWindow::apply_detail_column_visibility()
{
  if (tree_view_ == nullptr || model_ == nullptr) {
    return;
  }
  // Name (0) always visible.
  auto visible = [this](const char* key) {
    if (detail_columns_.isEmpty()) {
      // Defaults: everything except optional Width/Height and extra time columns.
      return QLatin1String(key) != QLatin1String("width")
          && QLatin1String(key) != QLatin1String("height")
          && QLatin1String(key) != QLatin1String("accessed")
          && QLatin1String(key) != QLatin1String("changed")
          && QLatin1String(key) != QLatin1String("birth")
          && QLatin1String(key) != QLatin1String("contents");
    }
    return detail_columns_.contains(QLatin1String(key));
  };
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Size), !visible("size"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::ContentsSize), !visible("contents"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Width), !visible("width"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Height), !visible("height"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Dimensions), !visible("dimensions"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::AspectRatio), !visible("aspectratio"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Framerate), !visible("framerate"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Duration), !visible("duration"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Modified), !visible("modified"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Accessed), !visible("accessed"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Changed), !visible("changed"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Birth), !visible("birth"));
  tree_view_->setColumnHidden(static_cast<int>(FileListColumn::Type), !visible("type"));
  sync_pane_presentation();
}


} // namespace dirtoo::app

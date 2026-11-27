// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "main_window_common.hpp"

#include "file_context_menu.hpp"
#include "directory_pane.hpp"
#include "mutation_support.hpp"
#include "tag_paint.hpp"
#include "clipboard.hpp"
#include "properties_dialog.hpp"
#include "open_with.hpp"

#include <QPoint>
#include <QStyleOptionViewItem>

namespace dirtoo::app {

void MainWindow::on_context_menu(const QPoint& pos)
{
  auto* view = current_view();
  const bool graphics = ((view_mode_ == ViewMode::Icons || view_mode_ == ViewMode::RelativeIcons) && graphics_view_ != nullptr);
  if (view == nullptr && !graphics) {
    return;
  }

  // Resolve the item under the pointer (if any). Empty background → directory menu.
  QModelIndex under;
  if (graphics && graphics_view_ != nullptr) {
    under = graphics_view_->index_at(pos);
    if (under.isValid()) {
      const auto rows = graphics_view_->selected_rows();
      bool already = false;
      for (int r : rows) {
        if (r == under.row()) {
          already = true;
          break;
        }
      }
      if (!already) {
        graphics_view_->select_row(under.row(), true);
      }
    }
  } else if (view != nullptr && view->selectionModel() != nullptr) {
    const QPoint vp = pos;
    under = view->indexAt(vp);
    if (under.isValid() && !view->selectionModel()->isSelected(under)) {
      view->selectionModel()->select(
          under, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
      view->setCurrentIndex(under);
    }
  }

  // Tag chip under cursor → chip menu instead of the file/directory menu.
  // Graphics path already routes via GraphicsFileItem::contextMenuEvent.
  if (!graphics && under.isValid() && model_ != nullptr && view != nullptr) {
    if (const auto* fi = model_->file_at(under.row());
        fi != nullptr && !fi->is_directory()) {
      // Rebuild thumb rect the same way as FileItemDelegate::thumb_rect_for.
      QStyleOptionViewItem opt;
      opt.initFrom(view);
      opt.rect = view->visualRect(under);
      opt.index = under;
      const int text_rows = model_->icon_style_active() ? model_->icon_text_rows() : 0;
      const int caption_budget = text_rows > 0 ? (4 + text_rows * 16) : 0;
      const int margin = 1;
      const int band_h = std::max(16, opt.rect.height() - caption_budget);
      int icon_side = std::min(opt.rect.width() - 2 * margin, band_h - 2 * margin);
      icon_side = std::max(16, icon_side);
      QRect thumb(0, 0, icon_side, icon_side);
      thumb.moveCenter(QPoint(opt.rect.center().x(), opt.rect.top() + band_h / 2));
      const QPoint vp = pos;
      const QString tag = tag_chip_at(thumb, fi->path(), vp);
      if (!tag.isEmpty()) {
        show_tag_chip_menu(tag, view->viewport()->mapToGlobal(pos), under);
        return;
      }
    }
  }

  FileContextMenuCallbacks cb;
  cb.current_location = location_;
  cb.mkdir = [this] { on_mkdir(); };
  cb.create_file = [this] { on_create_file(); };
  cb.paste = [this] { on_paste(); };
  cb.select_all = [this] { on_select_all(); };
  cb.cut = [this] { on_cut(); };
  cb.copy = [this] { on_copy(); };
  cb.delete_selected = [this] { on_delete_selected(); };
  cb.delete_permanently = [this] { on_delete_permanently(); };
  cb.rename_selected = [this] { on_rename_selected(); };
  cb.checksums_selected = [this] { on_checksums(); };
  cb.tag_selected = [this] { on_tag_selected(); };
  cb.create_set_from_selection = [this] { create_set_from_selection(); };
  cb.create_new_set_from_selection = [this] { create_new_set_from_selection(); };
  cb.add_selection_to_last_set = [this] { add_selection_to_last_set(); };
  cb.remove_selection_from_set = [this] { remove_selection_from_set(); };
  cb.select_set_members = [this] { select_set_members_of_focus(); };
  cb.open_set_of_selection = [this] {
    const auto sel = selected_fileinfos();
    if (sel.empty()) {
      return;
    }
    std::string key;
    if (sel.front().location().is_archive()) {
      key = sel.front().location().as_url();
    } else {
      std::error_code ec;
      const auto abs = std::filesystem::absolute(sel.front().path(), ec);
      key = ec ? sel.front().path().string() : abs.lexically_normal().string();
    }
    const auto sets = file_sets_.store().sets_for_path(key);
    if (sets.empty()) {
      set_status(QStringLiteral("Not in a set"), 3000);
      return;
    }
    // Prefer filter over set:// navigation for now (keeps folder context).
    const auto& s = sets.front();
    const QString expr = !s.label.empty()
                             ? QStringLiteral("set:%1").arg(QString::fromStdString(s.label))
                             : QStringLiteral("set:%1").arg(QString::fromStdString(s.id));
    filter_search_.set_filter_text(expr);
    filter_search_.set_filter_visible(true);
    set_status(QStringLiteral("Filter: %1").arg(expr), 3000);
  };
  cb.mark_opened = [this] { on_mark_selection_opened(); };
  cb.mark_unopened = [this] { on_mark_selection_unopened(); };
  cb.properties_selected = [this] { on_properties(); };
  cb.reload_thumbnails = [this] { on_reload_thumbnails(); };
  cb.prepare_thumbnails = [this] { on_prepare_thumbnails(); };
  cb.make_directory_thumbnails = [this] { on_make_directory_thumbnails(); };
  cb.open_location = [this](const fs::Location& loc) { open_location(loc); };
  cb.open_location_new_window = [this](const fs::Location& loc) {
    auto* win = new MainWindow();
    win->setAttribute(Qt::WA_DeleteOnClose);
    win->show();
    win->open_location(loc);
  };
  cb.open_terminal = [this](const std::filesystem::path& dir) {
    if (!open_in_terminal(dir)) {
      set_status(QStringLiteral("Could not launch a terminal emulator"));
    }
  };
  cb.paste_into = [this](const std::filesystem::path& dest) {
    const ClipboardPayload payload =
        parse_clipboard_mime(QApplication::clipboard()->mimeData());
    if (payload.paths.empty()) {
      set_status(QStringLiteral("Clipboard has no files"));
      return;
    }
    TransferRequest req;
    req.mode = payload.mode;
    req.sources = payload.paths;
    req.destination_directory = dest;
    start_transfer(req);
  };
  cb.set_status = [this](const QString& s) { set_status(s); };
  cb.show_properties = [this](const std::vector<fs::FileInfo>& items) {
    show_properties_dialog(this, items);
  };

  const QPoint global = graphics ? graphics_view_->viewport()->mapToGlobal(pos)
                                 : view->viewport()->mapToGlobal(pos);
  if (!under.isValid()) {
    exec_directory_context_menu(this, global, cb);
  } else {
    exec_item_context_menu(this, global, selected_fileinfos(), cb);
  }
}

void MainWindow::show_left_context_menu(const QPoint& global_pos, fs::Location location,
                                        const std::vector<fs::FileInfo>& selection)
{
  FileContextMenuCallbacks cb;
  cb.current_location = location;
  if (location_allows_filesystem_mutations(location)) {
    cb.mkdir = [this, &location] { create_directory_at(location); };
    cb.create_file = [this, &location] { create_file_at(location); };
    cb.paste = [this, &location] { paste_at(location); };
    cb.cut = [this, &selection] { set_clipboard(ClipboardMode::Cut, selection); };
    cb.delete_selected = [this, &location, &selection] { trash_items(location, selection); };
    cb.delete_permanently = [this, &location, &selection] { delete_items(location, selection); };
    cb.rename_selected = [this, &location, &selection] { rename_items(location, selection); };
    cb.paste_into = [this](const std::filesystem::path& destination) {
      paste_at(fs::Location::from_path_unchecked(destination));
    };
    cb.open_terminal = [this](const std::filesystem::path& dir) {
      if (!open_in_terminal(dir)) {
        set_status(QStringLiteral("Could not launch a terminal emulator"));
      }
    };
  }
  cb.select_all = [this] { directory_pane_->select_all(); };
  cb.copy = [this, &selection] { set_clipboard(ClipboardMode::Copy, selection); };
  cb.checksums_selected = [this, &selection] { show_checksums(selection); };
  cb.tag_selected = [this, &selection] { tag_.tag_files(selection); };
  cb.mark_opened = [this, &selection] { mark_items_opened(selection, true); };
  cb.mark_unopened = [this, &selection] { mark_items_opened(selection, false); };
  cb.open_location = [this](const fs::Location& loc) { directory_pane_->activate_directory(loc); };
  cb.open_location_new_window = [this](const fs::Location& loc) { open_new_window(loc); };
  cb.set_status = [this](const QString& text) { set_status(text); };
  cb.show_properties = [this](const std::vector<fs::FileInfo>& items) {
    show_properties_dialog(this, items);
  };
  cb.properties_selected = [this, &selection] { show_properties_dialog(this, selection); };

  if (selection.empty()) {
    exec_directory_context_menu(this, global_pos, cb);
  } else {
    exec_item_context_menu(this, global_pos, selection, cb);
  }
}

} // namespace dirtoo::app

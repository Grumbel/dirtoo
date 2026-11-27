// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "directory_pane.hpp"

#include "archive_listing.hpp"
#include "async_io.hpp"
#include "directory_load_worker.hpp"
#include "file_icons.hpp"
#include "theme_icons.hpp"

#include <QAbstractListModel>
#include <QAction>
#include <QKeySequence>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <expected>
#include <tuple>

namespace dirtoo::app {
namespace {

bool is_folder(const fs::FileInfo& file)
{
  return file.is_directory() || file.symlink_target_is_directory();
}

using ResolvedLocation = std::expected<fs::Location, QString>;

template<class Resolve>
ResolvedLocation resolve_location(Resolve resolve)
{
  try {
    return resolve();
  } catch (const std::exception& error) {
    return std::unexpected(QString::fromUtf8(error.what()));
  }
}

struct Listing {
  std::vector<fs::FileInfo> files;
  QString error;
};

Listing load_listing(const fs::Location& location)
{
  Listing result;
  if (location.is_archive()) {
    ArchiveListing archive;
    std::string error;
    if (archive.load(location.as_path(), &error)) {
      result.files = archive.fileinfos_for(location);
    } else {
      result.error = QString::fromStdString(error);
    }
  } else {
    DirectoryLoadWorker worker;
    QObject::connect(&worker, &DirectoryLoadWorker::loaded, &worker,
                     [&result](quint64, std::vector<fs::FileInfo> files) {
                       result.files = std::move(files);
                     }, Qt::DirectConnection);
    QObject::connect(&worker, &DirectoryLoadWorker::failed, &worker,
                     [&result](quint64, QString error) { result.error = std::move(error); },
                     Qt::DirectConnection);
    worker.load(QString::fromStdString(location.as_path().string()), 0);
  }
  std::ranges::sort(result.files, {}, [](const fs::FileInfo& file) {
    return std::tuple(!is_folder(file), file.basename());
  });
  return result;
}

} // namespace

class DirectoryPane::Model : public QAbstractListModel {
public:
  using QAbstractListModel::QAbstractListModel;

  int rowCount(const QModelIndex& parent) const override
  {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
  }

  QVariant data(const QModelIndex& index, int role) const override
  {
    if (!index.isValid()) {
      return {};
    }
    const auto& file = at(index);
    if (role == Qt::DisplayRole) {
      return QString::fromStdString(file.basename());
    }
    if (role == Qt::DecorationRole) {
      return file_type_icon(file);
    }
    return {};
  }

  const fs::FileInfo& at(const QModelIndex& index) const
  {
    return files_[rows_[index.row()]];
  }

  void set_files(std::vector<fs::FileInfo> files)
  {
    beginResetModel();
    files_ = std::move(files);
    rebuild_rows();
    endResetModel();
  }

  void set_show_hidden(bool show)
  {
    beginResetModel();
    show_hidden_ = show;
    rebuild_rows();
    endResetModel();
  }

private:
  void rebuild_rows()
  {
    rows_.clear();
    for (std::size_t i = 0; i < files_.size(); ++i) {
      if (show_hidden_ || !files_[i].basename().starts_with('.')) {
        rows_.push_back(i);
      }
    }
  }

  std::vector<fs::FileInfo> files_;
  std::vector<std::size_t> rows_;
  bool show_hidden_ = false;
};

DirectoryPane::DirectoryPane(QWidget* parent) : QWidget(parent)
{
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  controls_ = new QWidget(this);
  auto* controls = new QHBoxLayout(controls_);
  controls->setContentsMargins(0, 0, 0, 0);
  const auto add_button = [&](const char* icon, const QString& label) {
    auto* button = new QToolButton(controls_);
    button->setIcon(theme_icon(icon));
    button->setToolTip(label);
    button->setAccessibleName(label);
    controls->addWidget(button);
    return button;
  };
  back_ = add_button("go-previous", tr("Back in left pane"));
  forward_ = add_button("go-next", tr("Forward in left pane"));
  up_ = add_button("go-up", tr("Parent directory in left pane"));
  address_ = new QLineEdit(this);
  address_->setAccessibleName(tr("Left pane location"));
  controls->addWidget(address_, 1);
  column->addWidget(controls_);

  status_ = new QLabel(this);
  status_->setWordWrap(true);
  status_->setTextFormat(Qt::PlainText);
  column->addWidget(status_);
  list_ = new QListView(this);
  list_->setAccessibleName(tr("Left directory"));
  list_->setUniformItemSizes(true);
  list_->setLayoutMode(QListView::Batched);
  model_ = new Model(list_);
  list_->setModel(model_);
  column->addWidget(list_, 1);

  connect(back_, &QToolButton::clicked, this, [this] {
    if (auto entry = tiled_history_.go_back()) {
      display(entry->location);
    }
  });
  connect(forward_, &QToolButton::clicked, this, [this] {
    if (auto entry = tiled_history_.go_forward()) {
      display(entry->location);
    }
  });
  connect(up_, &QToolButton::clicked, this, [this] {
    resolve_tiled_location([location = displayed_] { return location.parent(); });
  });
  connect(address_, &QLineEdit::textEdited, this, [this] { ++address_request_; });
  connect(address_, &QLineEdit::returnPressed, this, [this] {
    const auto base = displayed_.is_file() ? displayed_.as_path() : displayed_.as_path().parent_path();
    resolve_tiled_location([input = address_->text().toStdString(), base] {
      if (input.starts_with("file://") || input.starts_with("archive://")) {
        return fs::Location::from_url(input);
      }
      return fs::Location::from_path(base / input);
    });
  });
  connect(list_, &QListView::clicked, this, [this](const QModelIndex& index) {
    if (layout_ == PaneLayout::Trail) {
      activate(index, true);
    }
  });
  // Handle double-click directly so a style's single-click activation cannot
  // open a tiled entry twice or launch a file during a trail directory click.
  connect(list_, &QListView::doubleClicked, this, [this](const QModelIndex& index) {
    if (layout_ == PaneLayout::Tiled || (index.isValid() && !is_folder(model_->at(index)))) {
      activate(index, false);
    }
  });
  auto* open = new QAction(list_);
  open->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
  open->setShortcutContext(Qt::WidgetShortcut);
  list_->addAction(open);
  connect(open, &QAction::triggered, this, [this] { activate(list_->currentIndex(), false); });
}

void DirectoryPane::set_layout(PaneLayout layout, const fs::Location& current,
                               const fs::Location& previous)
{
  ++address_request_;
  layout_ = layout;
  address_->setReadOnly(layout != PaneLayout::Tiled);
  for (auto* button : {back_, forward_, up_}) {
    button->setVisible(layout == PaneLayout::Tiled);
  }
  setVisible(layout != PaneLayout::Single);
  switch (layout) {
  case PaneLayout::Single:
    display({});
    break;
  case PaneLayout::Tiled:
    if (tiled_history_.index() < 0) {
      navigate(current);
    } else {
      display(tiled_history_.stack()[tiled_history_.index()].location);
    }
    break;
  case PaneLayout::Trail:
    display(previous);
    break;
  }
}

void DirectoryPane::set_trail_location(const fs::Location& previous)
{
  if (layout_ == PaneLayout::Trail) {
    display(previous);
  }
}

void DirectoryPane::set_show_hidden(bool show)
{
  if (show_hidden_ != show) {
    show_hidden_ = show;
    model_->set_show_hidden(show);
  }
}

void DirectoryPane::restore_list_focus()
{
  list_->setFocus(Qt::OtherFocusReason);
}

void DirectoryPane::refresh()
{
  if (!displayed_.empty() && (displayed_.is_file() || displayed_.is_archive())) {
    ++generation_;
    start_load();
  }
}

void DirectoryPane::navigate(const fs::Location& location)
{
  tiled_history_.push(location, true);
  display(location);
}

void DirectoryPane::display(const fs::Location& location)
{
  back_->setEnabled(tiled_history_.can_go_back());
  forward_->setEnabled(tiled_history_.can_go_forward());
  const auto directory = location.with_filter_and_search({}, {});
  address_->setText(directory.empty() ? QString{} :
      QString::fromStdString(directory.is_file() ? directory.as_path().string()
                                                 : directory.as_url()));
  up_->setEnabled(!directory.empty() && (directory.is_file() || directory.is_archive()));
  if (!directory.empty() && displayed_ == directory) {
    return;
  }

  displayed_ = directory;
  ++generation_;
  model_->set_files({});
  if (displayed_.empty()) {
    status_->setText(layout_ == PaneLayout::Trail ? tr("No previous directory") : QString{});
    status_->show();
  } else if (!displayed_.is_file() && !displayed_.is_archive()) {
    status_->setText(tr("This location has no directory listing"));
    status_->show();
  } else {
    status_->setText(tr("Loading…"));
    status_->show();
    start_load();
  }
}

void DirectoryPane::start_load()
{
  // Keep at most one outstanding filesystem read per pane, even when rapidly
  // stepping through history while a directory is slow to respond.
  if (loading_) {
    return;
  }
  loading_ = true;
  run_io(this, [location = displayed_] { return load_listing(location); },
         [this, generation = generation_](Listing listing) {
           loading_ = false;
           if (generation != generation_) {
             if (!displayed_.empty() && (displayed_.is_file() || displayed_.is_archive())) {
               start_load();
             }
             return;
           }
           status_->setText(listing.error);
           status_->setVisible(!listing.error.isEmpty());
           model_->set_files(std::move(listing.files));
         });
}

void DirectoryPane::resolve_tiled_location(std::function<fs::Location()> resolve)
{
  const auto request = ++address_request_;
  run_io(this, [resolve = std::move(resolve)] { return resolve_location(resolve); },
         [this, request, generation = generation_](const ResolvedLocation& location) {
           if (layout_ != PaneLayout::Tiled || generation != generation_ ||
               request != address_request_) {
             return;
           }
           if (location) {
             navigate(*location);
           } else {
             status_->setText(location.error());
             status_->show();
           }
         });
}

void DirectoryPane::activate(const QModelIndex& index, bool directory_only)
{
  if (!index.isValid()) {
    return;
  }
  const auto file = model_->at(index);
  if (is_folder(file)) {
    if (layout_ == PaneLayout::Trail) {
      emit trail_directory_activated(file.location());
    } else {
      navigate(file.location());
    }
  } else if (!directory_only) {
    if (displayed_.is_file() && !file.is_broken_symlink() && fs::looks_like_archive(file.path())) {
      run_io(this, [path = file.path()] {
        return resolve_location([&] { return fs::Location::from_archive(path); });
      }, [this, generation = generation_, layout = layout_](const ResolvedLocation& archive) {
        if (generation != generation_ || layout != layout_) {
          return;
        }
        if (!archive) {
          status_->setText(archive.error());
          status_->show();
        } else if (layout_ == PaneLayout::Trail) {
          emit trail_directory_activated(*archive);
        } else if (layout_ == PaneLayout::Tiled) {
          navigate(*archive);
        }
      });
    } else {
      emit file_activated(file, displayed_);
    }
  }
}

} // namespace dirtoo::app

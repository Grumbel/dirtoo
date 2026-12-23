// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "dirtoo/fs/file_info.hpp"

#include <QString>
#include <QStringList>
#include <QWidget>

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

class QMenu;

namespace dirtoo::app {

struct DesktopApp {
  QString id;   // e.g. org.gnome.gedit.desktop
  QString name; // human name
  QString exec; // Exec= line (may contain %f/%F/%u/%U)
  QString icon; // Icon= name
};

/// A path plus the type already known from the listing, so MIME lookup for
/// application menus never has to stat or read the file on the GUI thread.
struct OpenTarget {
  std::filesystem::path path;
  bool is_directory = false;
  /// Set for archive members: path is then no real file and must not be passed
  /// to other programs; resolve it with with_local_paths().
  std::optional<fs::Location> archive_member = std::nullopt;
};

[[nodiscard]] std::vector<OpenTarget> open_targets_from(const std::vector<fs::FileInfo>& files);
/// For paths of unknown type (e.g. history entries): treated as files.
[[nodiscard]] std::vector<OpenTarget>
open_targets_from(const std::vector<std::filesystem::path>& paths);

/// Resolve targets to paths other programs can open and pass them to done.
/// Archive members are first extracted to the cache on the I/O pool (done is
/// dropped if context dies); without any, done is called immediately.
/// If any member can't be extracted, done receives an error message instead.
void with_local_paths(
    QObject* context, const std::vector<OpenTarget>& targets,
    std::function<void(std::expected<std::vector<std::filesystem::path>, QString>)> done);

/// Launch the preferred or system default application on the I/O pool.
/// If context survives, done receives an empty string on success or the launch error.
void open_default(QObject* context, const std::filesystem::path& path,
                  std::function<void(const QString&)> done = {});

/// Open directory in a terminal emulator (xdg heuristics).
bool open_in_terminal(const std::filesystem::path& directory);

/// Prompt for a command and run it with the given targets as arguments.
void open_with_command_dialog(QWidget* parent, const std::vector<OpenTarget>& targets);

/// Default applications for a MIME type ([Default Applications] in mimeapps.list).
[[nodiscard]] std::vector<DesktopApp> default_apps_for_mime(const QString& mime_type);

/// All associated apps (defaults + Added Associations + MIME Cache + desktop MimeType=).
[[nodiscard]] std::vector<DesktopApp> apps_for_mime(const QString& mime_type);

/// Launch a desktop app with the given local paths (substitutes %f/%F/%u/%U).
bool launch_desktop_app(const DesktopApp& app, const std::vector<std::filesystem::path>& paths);

/// Intersection of default apps across selected paths' MIME types.
[[nodiscard]] std::vector<DesktopApp>
default_apps_for_paths(const std::vector<OpenTarget>& targets);

/// Intersection of all associated apps across selected paths' MIME types.
[[nodiscard]] std::vector<DesktopApp>
associated_apps_for_paths(const std::vector<OpenTarget>& targets);

/// Add top-level "Open With <App>" actions for default handlers (Python ItemContextMenu).
/// @p parent must outlive the menu: it owns pending extractions and dialogs.
void add_default_open_actions(QMenu* menu, QWidget* parent, const std::vector<OpenTarget>& targets);

/// Populate an "Open with…" submenu (other apps + custom command).
/// @p parent as for add_default_open_actions().
void populate_open_with_menu(QMenu* menu, QWidget* parent, const std::vector<OpenTarget>& targets);

} // namespace dirtoo::app

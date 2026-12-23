// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

// GIO headers use "signals", which Qt defines as a macro.
#include <gio/gdesktopappinfo.h>

#include "open_with.hpp"
#include "archive_member_cache.hpp"
#include "async_io.hpp"
#include "desktop_entry.hpp"

#include "mime_util.hpp"

#include "app_settings.hpp"

#include "open_history.hpp"

#include <QAction>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>

#include <algorithm>
#include <expected>

namespace dirtoo::app {
namespace {

QStringList data_dirs()
{
  QStringList dirs;
  const QString home = QDir::homePath();
  dirs << (home + QStringLiteral("/.local/share"));
  const QByteArray xdg = qgetenv("XDG_DATA_DIRS");
  if (!xdg.isEmpty()) {
    for (const QByteArray& part : xdg.split(':')) {
      if (!part.isEmpty()) {
        dirs << QString::fromLocal8Bit(part);
      }
    }
  } else {
    dirs << QStringLiteral("/usr/local/share") << QStringLiteral("/usr/share");
  }
  return dirs;
}

QStringList mimeapps_paths()
{
  QStringList out;
  const QString config = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
  out << (config + QStringLiteral("/mimeapps.list"));
  out << (QDir::homePath() + QStringLiteral("/.config/mimeapps.list"));
  for (const QString& d : data_dirs()) {
    out << (d + QStringLiteral("/applications/mimeapps.list"));
    out << (d + QStringLiteral("/applications/mimeinfo.cache"));
  }
  return out;
}

QString find_desktop_file(const QString& id)
{
  if (id.isEmpty()) {
    return {};
  }
  if (QFileInfo::exists(id) && id.endsWith(QLatin1String(".desktop"))) {
    return id;
  }
  const QString name = id.endsWith(QLatin1String(".desktop")) ? id : (id + QStringLiteral(".desktop"));
  for (const QString& d : data_dirs()) {
    const QString path = d + QStringLiteral("/applications/") + name;
    if (QFileInfo::exists(path)) {
      return path;
    }
  }
  return {};
}

DesktopApp parse_desktop_file(const QString& path)
{
  DesktopApp app;
  if (path.isEmpty()) {
    return app;
  }
  const auto entry = parse_desktop_entry_file(path);
  if (!entry || entry->no_display || entry->hidden) {
    return app;
  }
  app.id = QFileInfo(path).fileName();
  app.name = entry->name;
  app.exec = entry->exec;
  app.icon = entry->icon;
  return app;
}

QStringList desktop_ids_for_mime_from_file(const QString& path, const QString& mime,
                                           const QString& section)
{
  QStringList ids;
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return ids;
  }
  QTextStream in(&f);
  QString current;
  while (!in.atEnd()) {
    QString line = in.readLine().trimmed();
    if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
      current = line.mid(1, line.size() - 2);
      continue;
    }
    if (current.compare(section, Qt::CaseInsensitive) != 0) {
      continue;
    }
    const int eq = line.indexOf(QLatin1Char('='));
    if (eq <= 0) {
      continue;
    }
    const QString key = line.left(eq).trimmed();
    if (key != mime) {
      continue;
    }
    const QString val = line.mid(eq + 1).trimmed();
    for (const QString& part : val.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
      const QString id = part.trimmed();
      if (!id.isEmpty() && !ids.contains(id)) {
        ids << id;
      }
    }
  }
  return ids;
}

QStringList desktop_ids_from_sections(const QString& mime, const QStringList& sections)
{
  QStringList ids;
  for (const QString& path : mimeapps_paths()) {
    for (const QString& section : sections) {
      for (const QString& id : desktop_ids_for_mime_from_file(path, mime, section)) {
        if (!ids.contains(id)) {
          ids << id;
        }
      }
    }
  }
  return ids;
}

/// Apps that declare MimeType= including this type in their .desktop file.
QStringList desktop_ids_from_desktop_mimetypes(const QString& mime)
{
  QStringList ids;
  QSet<QString> seen;
  for (const QString& d : data_dirs()) {
    const QDir app_dir(d + QStringLiteral("/applications"));
    if (!app_dir.exists()) {
      continue;
    }
    const QStringList files =
        app_dir.entryList(QStringList{QStringLiteral("*.desktop")}, QDir::Files);
    for (const QString& name : files) {
      const auto entry = parse_desktop_entry_file(app_dir.filePath(name));
      if (!entry || entry->no_display || entry->hidden) {
        continue;
      }
      if (entry->mime_types.contains(mime) && !seen.contains(name)) {
        seen.insert(name);
        ids << name;
      }
    }
  }
  return ids;
}

std::vector<DesktopApp> apps_from_ids(const QStringList& ids)
{
  std::vector<DesktopApp> apps;
  QSet<QString> seen;
  for (const QString& id : ids) {
    const QString path = find_desktop_file(id);
    DesktopApp app = parse_desktop_file(path);
    if (app.name.isEmpty() || app.exec.isEmpty()) {
      continue;
    }
    if (seen.contains(app.id)) {
      continue;
    }
    seen.insert(app.id);
    apps.push_back(std::move(app));
  }
  std::sort(apps.begin(), apps.end(),
            [](const DesktopApp& a, const DesktopApp& b) { return a.name.toLower() < b.name.toLower(); });
  return apps;
}

QStringList expand_exec(const QString& exec, const std::vector<std::filesystem::path>& paths)
{
  QStringList parts = QProcess::splitCommand(exec);
  if (parts.isEmpty()) {
    return parts;
  }
  QStringList out;
  bool used_file_code = false;
  for (QString p : parts) {
    if (p == QLatin1String("%f") || p == QLatin1String("%u")) {
      if (!paths.empty()) {
        out << QString::fromStdString(paths.front().string());
      }
      used_file_code = true;
    } else if (p == QLatin1String("%F") || p == QLatin1String("%U")) {
      for (const auto& path : paths) {
        out << QString::fromStdString(path.string());
      }
      used_file_code = true;
    } else if (p == QLatin1String("%i") || p == QLatin1String("%c") || p == QLatin1String("%k")) {
      // ignore icon/name/desktop-file codes
    } else {
      p.replace(QStringLiteral("%f"), QString());
      p.replace(QStringLiteral("%F"), QString());
      p.replace(QStringLiteral("%u"), QString());
      p.replace(QStringLiteral("%U"), QString());
      if (!p.isEmpty()) {
        out << p;
      }
    }
  }
  if (!used_file_code) {
    for (const auto& path : paths) {
      out << QString::fromStdString(path.string());
    }
  }
  return out;
}

/// Cap how many paths we inspect for MIME/app intersection. Beyond this we only
/// sample; common case is select-all of one type (unique MIME stays small).
constexpr std::size_t kOpenWithPathSample = 64;

[[nodiscard]] std::vector<QString> unique_mimes_for_paths(const std::vector<OpenTarget>& targets)
{
  QSet<QString> seen;
  std::vector<QString> out;
  const std::size_t n = std::min(targets.size(), kOpenWithPathSample);
  out.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    // Name + listing type only: content sniffing here would block the GUI
    // (context menu, double-click) on slow drives.
    const QString mime = mime_for_entry(targets[i].path, targets[i].is_directory);
    if (seen.contains(mime)) {
      continue;
    }
    seen.insert(mime);
    out.push_back(mime);
  }
  return out;
}

std::vector<DesktopApp> intersect_apps(const std::vector<std::vector<DesktopApp>>& sets)
{
  if (sets.empty()) {
    return {};
  }
  std::vector<DesktopApp> common = sets.front();
  for (std::size_t i = 1; i < sets.size(); ++i) {
    std::vector<DesktopApp> next;
    for (const DesktopApp& a : common) {
      for (const DesktopApp& b : sets[i]) {
        if (a.id == b.id) {
          next.push_back(a);
          break;
        }
      }
    }
    common = std::move(next);
  }
  return common;
}

// Resolve and launch the actual handler. Handing a file URL to Qt can route
// it through the portal chooser even when a MIME default is configured.
std::expected<DesktopApp, QString> launch_default(const std::filesystem::path& path)
{
  g_autoptr(GFile) file = g_file_new_for_path(path.c_str());
  GList files{file, nullptr, nullptr};
  g_autoptr(GAppInfo) app = nullptr;
  g_autoptr(GError) error = nullptr;

  QString id = load_settings().default_open_desktop_id.trimmed();
  if (!id.isEmpty()) {
    if (!id.endsWith(QLatin1String(".desktop"))) {
      id += QStringLiteral(".desktop");
    }
    app = G_APP_INFO(QDir::isAbsolutePath(id)
                         ? g_desktop_app_info_new_from_filename(id.toUtf8().constData())
                         : g_desktop_app_info_new(id.toUtf8().constData()));
    if (!app || !g_app_info_launch(app, &files, nullptr, &error)) {
      qWarning().noquote() << "Could not launch preferred application" << id
                           << (error ? error->message : "Desktop entry unavailable");
      g_clear_error(&error);
      g_clear_object(&app);
    }
  }

  if (!app) {
    app = g_file_query_default_handler(file, nullptr, &error);
    if (!app || !g_app_info_launch(app, &files, nullptr, &error)) {
      return std::unexpected(QString::fromUtf8(error->message));
    }
  }

  DesktopApp launched;
  launched.id = QString::fromUtf8(g_app_info_get_id(app));
  if (launched.id.isEmpty()) {
    launched.id = QStringLiteral("default");
  }
  launched.name = QString::fromUtf8(g_app_info_get_display_name(app));
  if (GIcon* icon = g_app_info_get_icon(app); G_IS_THEMED_ICON(icon)) {
    launched.icon = QString::fromUtf8(g_themed_icon_get_names(G_THEMED_ICON(icon))[0]);
  }
  return launched;
}

using LocalPaths = std::expected<std::vector<std::filesystem::path>, QString>;

/// Blocking: extracts archive members, so call it on the I/O pool.
LocalPaths extract_targets(const std::vector<OpenTarget>& targets)
{
  const auto cache_root = archive_member_cache_root("dirtoo-open");
  std::vector<std::filesystem::path> out;
  out.reserve(targets.size());
  for (const auto& t : targets) {
    if (!t.archive_member) {
      out.push_back(t.path);
      continue;
    }
    const auto archive_file = t.archive_member->as_path();
    const auto member = t.archive_member->entry_path();
    if (member.empty()) {
      out.push_back(archive_file);
      continue;
    }
    auto extracted =
        t.is_directory
            ? ensure_archive_directory_extracted(cache_root, archive_file, member)
            : ensure_archive_member_extracted(archive_file, member,
                                              archive_member_dest_dir(cache_root, archive_file));
    if (!extracted) {
      return std::unexpected(QStringLiteral("Could not extract %1 from the archive.")
                                 .arg(QString::fromStdString(member.string())));
    }
    out.push_back(std::move(*extracted));
  }
  return out;
}

/// with_local_paths() for GUI actions: failures are shown in a message box.
void open_local(QWidget* parent, const std::vector<OpenTarget>& targets,
                std::function<void(const std::vector<std::filesystem::path>&)> open)
{
  with_local_paths(parent, targets, [parent, open = std::move(open)](LocalPaths paths) {
    if (paths) {
      open(*paths);
    } else {
      QMessageBox::warning(parent, QStringLiteral("Archive"), paths.error());
    }
  });
}

} // namespace

void with_local_paths(QObject* context, const std::vector<OpenTarget>& targets,
                      std::function<void(LocalPaths)> done)
{
  if (std::ranges::any_of(targets, [](const auto& t) { return t.archive_member.has_value(); })) {
    run_io(context, [targets] { return extract_targets(targets); }, std::move(done));
    return;
  }
  std::vector<std::filesystem::path> paths;
  paths.reserve(targets.size());
  for (const auto& t : targets) {
    paths.push_back(t.path);
  }
  done(std::move(paths));
}

std::vector<OpenTarget> open_targets_from(const std::vector<fs::FileInfo>& files)
{
  std::vector<OpenTarget> out;
  out.reserve(files.size());
  for (const auto& fi : files) {
    OpenTarget target{fi.path(), fi.is_directory() || fi.symlink_target_is_directory()};
    if (fi.location().is_archive()) {
      target.archive_member = fi.location();
    }
    out.push_back(std::move(target));
  }
  return out;
}

std::vector<OpenTarget> open_targets_from(const std::vector<std::filesystem::path>& paths)
{
  std::vector<OpenTarget> out;
  out.reserve(paths.size());
  for (const auto& p : paths) {
    out.push_back(OpenTarget{p, false});
  }
  return out;
}

void open_default(QObject* context, const std::filesystem::path& path,
                  std::function<void(const QString&)> done)
{
  run_io(context, [path] { return launch_default(path); },
         [path, done = std::move(done)](std::expected<DesktopApp, QString> result) {
           if (result) {
             open_history().record_open(result->id, result->name, result->icon, {path});
           } else {
             qWarning().noquote() << "Could not open" << QString::fromStdString(path.string())
                                  << result.error();
           }
           if (done) {
             done(result ? QString{} : result.error());
           }
         });
}

bool open_in_terminal(const std::filesystem::path& directory)
{
  const QString dir = QString::fromStdString(directory.string());
  const QByteArray env_term = qgetenv("TERMINAL");
  QStringList candidates;
  if (!env_term.isEmpty()) {
    candidates << QString::fromLocal8Bit(env_term);
  }
  candidates << QStringLiteral("x-terminal-emulator") << QStringLiteral("kitty")
             << QStringLiteral("alacritty") << QStringLiteral("gnome-terminal")
             << QStringLiteral("konsole") << QStringLiteral("xfce4-terminal")
             << QStringLiteral("xterm");

  for (const QString& term : candidates) {
    QStringList args;
    if (term == QLatin1String("xterm")) {
      args << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-lc")
           << QStringLiteral("cd \"$1\" && exec bash") << QStringLiteral("--") << dir;
    } else if (term.contains(QLatin1String("gnome-terminal"))) {
      args << QStringLiteral("--working-directory") << dir;
    } else if (term.contains(QLatin1String("konsole"))) {
      args << QStringLiteral("--workdir") << dir;
    } else {
      args << QStringLiteral("--working-directory") << dir;
    }
    if (QProcess::startDetached(term, args)) {
      return true;
    }
  }
  return false;
}

void open_with_command_dialog(QWidget* parent, const std::vector<OpenTarget>& targets)
{
  if (targets.empty()) {
    return;
  }
  bool ok = false;
  const QString cmd = QInputDialog::getText(
      parent, QStringLiteral("Open with"),
      QStringLiteral("Command (paths are appended as arguments):"), QLineEdit::Normal,
      QStringLiteral("xdg-open"), &ok);
  if (!ok || cmd.trimmed().isEmpty()) {
    return;
  }

  open_local(parent, targets, [command = cmd.trimmed()](const auto& paths) {
    const QStringList parts = command.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList args = parts.mid(1);
    for (const auto& p : paths) {
      args << QString::fromStdString(p.string());
    }
    if (QProcess::startDetached(parts.front(), args)) {
      open_history().record_open(QStringLiteral("command:%1").arg(command), command,
                                 QStringLiteral("system-run"), paths);
    }
  });
}

std::vector<DesktopApp> default_apps_for_mime(const QString& mime_type)
{
  return apps_from_ids(
      desktop_ids_from_sections(mime_type, {QStringLiteral("Default Applications")}));
}

std::vector<DesktopApp> apps_for_mime(const QString& mime_type)
{
  QStringList ids = desktop_ids_from_sections(
      mime_type, {QStringLiteral("Default Applications"), QStringLiteral("Added Associations"),
                  QStringLiteral("MIME Cache")});
  for (const QString& id : desktop_ids_from_desktop_mimetypes(mime_type)) {
    if (!ids.contains(id)) {
      ids << id;
    }
  }
  return apps_from_ids(ids);
}

bool launch_desktop_app(const DesktopApp& app, const std::vector<std::filesystem::path>& paths)
{
  if (app.exec.isEmpty() || paths.empty()) {
    return false;
  }
  const QStringList argv = expand_exec(app.exec, paths);
  if (argv.isEmpty()) {
    return false;
  }
  const bool ok = QProcess::startDetached(argv.front(), argv.mid(1));
  if (ok) {
    open_history().record_open(app.id, app.name.isEmpty() ? app.id : app.name, app.icon, paths);
  }
  return ok;
}

std::vector<DesktopApp> default_apps_for_paths(const std::vector<OpenTarget>& targets)
{
  if (targets.empty()) {
    return {};
  }
  const auto mimes = unique_mimes_for_paths(targets);
  std::vector<std::vector<DesktopApp>> sets;
  sets.reserve(mimes.size());
  for (const QString& mime : mimes) {
    sets.push_back(default_apps_for_mime(mime));
  }
  return intersect_apps(sets);
}

std::vector<DesktopApp> associated_apps_for_paths(const std::vector<OpenTarget>& targets)
{
  if (targets.empty()) {
    return {};
  }
  const auto mimes = unique_mimes_for_paths(targets);
  std::vector<std::vector<DesktopApp>> sets;
  sets.reserve(mimes.size());
  for (const QString& mime : mimes) {
    sets.push_back(apps_for_mime(mime));
  }
  return intersect_apps(sets);
}

void add_default_open_actions(QMenu* menu, QWidget* parent, const std::vector<OpenTarget>& targets)
{
  if (menu == nullptr || targets.empty()) {
    return;
  }
  const auto defaults = default_apps_for_paths(targets);
  if (defaults.empty()) {
    auto* none = menu->addAction(QStringLiteral("No applications available"));
    none->setEnabled(false);
    return;
  }
  for (const DesktopApp& app : defaults) {
    QAction* act =
        menu->addAction(QStringLiteral("Open With %1").arg(app.name));
    if (!app.icon.isEmpty()) {
      act->setIcon(QIcon::fromTheme(app.icon));
    }
    const DesktopApp captured = app;
    QObject::connect(act, &QAction::triggered, menu, [captured, parent, targets] {
      open_local(parent, targets,
                 [captured](const auto& paths) { launch_desktop_app(captured, paths); });
    });
  }
}

void populate_open_with_menu(QMenu* menu, QWidget* parent, const std::vector<OpenTarget>& targets)
{
  if (menu == nullptr || targets.empty()) {
    return;
  }
  // Defer MIME/desktop scanning until the submenu is opened so a right-click on
  // a huge selection stays responsive (defaults still built on first show).
  // Note: do not use Qt::UniqueConnection with a lambda — Qt does not support
  // UniqueConnection for functors, so the connect can fail and leave only "…".
  menu->clear();
  auto* placeholder = menu->addAction(QStringLiteral("…"));
  placeholder->setEnabled(false);

  QObject::connect(menu, &QMenu::aboutToShow, menu, [menu, parent, targets] {
    if (menu->property("dirtoo_open_with_filled").toBool()) {
      return;
    }
    menu->setProperty("dirtoo_open_with_filled", true);
    menu->clear();

    const auto defaults = default_apps_for_paths(targets);
    QSet<QString> default_ids;
    for (const DesktopApp& a : defaults) {
      default_ids.insert(a.id);
    }
    const auto all = associated_apps_for_paths(targets);
    std::vector<DesktopApp> others;
    for (const DesktopApp& a : all) {
      if (!default_ids.contains(a.id)) {
        others.push_back(a);
      }
    }

    if (others.empty() && defaults.empty()) {
      auto* none = menu->addAction(QStringLiteral("No applications available"));
      none->setEnabled(false);
    }

    for (const DesktopApp& app : others) {
      QAction* act = menu->addAction(app.name);
      if (!app.icon.isEmpty()) {
        act->setIcon(QIcon::fromTheme(app.icon));
      }
      const DesktopApp captured = app;
      QObject::connect(act, &QAction::triggered, menu, [captured, parent, targets] {
        open_local(parent, targets,
                   [captured](const auto& paths) { launch_desktop_app(captured, paths); });
      });
    }

    if (!others.empty()) {
      menu->addSeparator();
    }
    QAction* other = menu->addAction(QStringLiteral("Other Application…"));
    QObject::connect(other, &QAction::triggered, menu, [parent, targets] {
      open_with_command_dialog(parent, targets);
    });
  });
}

} // namespace dirtoo::app

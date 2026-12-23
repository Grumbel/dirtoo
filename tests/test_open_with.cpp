// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "open_with.hpp"
#include "open_history.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>

namespace {

void write_tar(const std::string& path,
               const std::vector<std::pair<std::string, std::string>>& files)
{
  struct archive* a = archive_write_new();
  archive_write_set_format_pax(a);
  REQUIRE(archive_write_open_filename(a, path.c_str()) == ARCHIVE_OK);
  for (const auto& [name, data] : files) {
    archive_entry* e = archive_entry_new();
    archive_entry_set_pathname(e, name.c_str());
    archive_entry_set_filetype(e, AE_IFREG);
    archive_entry_set_perm(e, 0644);
    archive_entry_set_size(e, static_cast<la_int64_t>(data.size()));
    archive_write_header(a, e);
    archive_write_data(a, data.data(), data.size());
    archive_entry_free(e);
  }
  archive_write_close(a);
  archive_write_free(a);
}

} // namespace

TEST_CASE("Opening a file launches the configured MIME handler", "[default-open]")
{
  int argc = 1;
  char program[] = "tests";
  char* argv[] = {program, nullptr};
  QCoreApplication app(argc, argv);

  // GIO caches XDG directories for the process lifetime. Start a fresh process
  // so the test cannot launch a real desktop application or touch user history.
  if (!qEnvironmentVariableIsSet("DIRTOO_TEST_OPEN_HOME")) {
    QTemporaryDir home;
    REQUIRE(home.isValid());
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto* key : {"DIRTOO_TEST_OPEN_HOME", "HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS",
                            "XDG_CONFIG_HOME", "XDG_CONFIG_DIRS", "XDG_CACHE_HOME"}) {
      env.insert(key, home.path());
    }
    child.setProcessEnvironment(env);
    child.setWorkingDirectory(home.path());
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(), {"[default-open]"});
    REQUIRE(child.waitForFinished());
    INFO(child.readAll().toStdString());
    REQUIRE(child.exitStatus() == QProcess::NormalExit);
    REQUIRE(child.exitCode() == 0);
    return;
  }

  const auto write = [](const QString& name, const QByteArray& data) {
    QFile file(name);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(data) == data.size());
  };
  REQUIRE(QDir().mkdir("applications"));
  for (const QByteArray& name : {QByteArray("Alpha"), QByteArray("Zulu")}) {
    write("applications/" + name + ".desktop",
          "[Desktop Entry]\nType=Application\nMimeType=text/plain;\nName=" + name +
          "\nExec=cp %f " + name + "\n");
  }
  write("mimeapps.list", "[Default Applications]\ntext/plain=Zulu.desktop;Alpha.desktop;\n");
  const auto path = QDir::current().absoluteFilePath("file with spaces.txt");
  const QByteArray contents = "test data";
  write(path, contents);

  const auto launch = [&](const QString& filename) {
    bool finished = false;
    QString error;
    dirtoo::app::open_default(&app, filename.toStdString(), [&](const QString& message) {
      error = message;
      finished = true;
    });
    QElapsedTimer timer;
    timer.start();
    while (!finished && timer.elapsed() < 5000) {
      QCoreApplication::processEvents();
      QThread::msleep(1);
    }
    REQUIRE(finished);
    return error;
  };
  const auto check_launch = [&](const QString& expected) {
    const auto error = launch(path);
    INFO(error.toStdString());
    REQUIRE(error.isEmpty());
    QFile copy(expected);
    QElapsedTimer timer;
    timer.start();
    while (copy.size() < contents.size() && timer.elapsed() < 5000) {
      QThread::msleep(1);
    }
    REQUIRE(copy.open(QIODevice::ReadOnly));
    CHECK(copy.readAll() == contents);
    const auto history = dirtoo::app::open_history().entries();
    REQUIRE_FALSE(history.empty());
    CHECK(history.back().app_id == expected + ".desktop");
    CHECK(history.back().paths == QStringList{path});
  };

  check_launch("Zulu");
  CHECK_FALSE(QFile::exists("Alpha"));
  CHECK_FALSE(launch(path + ".missing").isEmpty());
  CHECK(dirtoo::app::open_history().entries().size() == 1);
  QSettings("dirtoo", "dirtoo").setValue("open/default_desktop_id", "Alpha.desktop");
  check_launch("Alpha");

  // Archive members reach other programs as extracted files, never as URLs.
  using dirtoo::fs::FileInfo;
  using dirtoo::fs::Location;
  const auto tar = QDir::current().absoluteFilePath("test.tar").toStdString();
  write_tar(tar, {{"dir/a b.txt", "alpha"}, {"dir/sub/c.txt", "gamma"}});
  const auto resolve = [&](const std::vector<FileInfo>& files) {
    std::expected<std::vector<std::filesystem::path>, QString> result;
    bool finished = false;
    dirtoo::app::with_local_paths(&app, dirtoo::app::open_targets_from(files), [&](auto paths) {
      result = std::move(paths);
      finished = true;
    });
    QElapsedTimer timer;
    timer.start();
    while (!finished && timer.elapsed() < 5000) {
      QCoreApplication::processEvents();
      QThread::msleep(1);
    }
    REQUIRE(finished);
    return result;
  };
  const auto member = [&](const char* entry, bool is_directory) {
    return FileInfo::synthetic(Location::from_archive(tar, entry),
                               std::filesystem::path(entry).filename().string(), is_directory);
  };
  const auto read = [](const std::filesystem::path& file) {
    QFile f(QString::fromStdString(file.string()));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
  };

  // File first: its partial extraction must not pass for the whole directory.
  const auto paths = resolve({member("dir/a b.txt", false), member("dir", true),
                              FileInfo::from_path(path.toStdString())});
  REQUIRE(paths.has_value());
  REQUIRE(paths->size() == 3);
  CHECK(read((*paths)[0]) == "alpha");
  CHECK(read((*paths)[1] / "a b.txt") == "alpha");
  CHECK(read((*paths)[1] / "sub/c.txt") == "gamma");
  CHECK((*paths)[2] == path.toStdString());
  CHECK_FALSE(resolve({member("missing.txt", false)}).has_value());

  // Replacing the archive must not serve the previously extracted copies.
  write_tar(tar, {{"dir/a b.txt", "new contents"}});
  // A coarse filesystem clock could repeat the mtime; tar padding hides the size.
  std::filesystem::last_write_time(
      tar, std::filesystem::last_write_time(tar) + std::chrono::seconds(2));
  const auto replaced = resolve({member("dir/a b.txt", false), member("dir", true)});
  REQUIRE(replaced.has_value());
  CHECK(read((*replaced)[0]) == "new contents");
  CHECK(read((*replaced)[1] / "a b.txt") == "new contents");
}

// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "open_with.hpp"
#include "open_history.hpp"

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>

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
}

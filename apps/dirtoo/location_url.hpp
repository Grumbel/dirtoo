// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "dirtoo/fs/location.hpp"

#include <QUrl>

#include <filesystem>
#include <optional>
#include <string>

namespace dirtoo::app {

/// Best-effort Location from a drop URL (plain file or Python-style archive URL).
[[nodiscard]] inline std::optional<fs::Location> location_from_drop_url(const QUrl& url)
{
  // Prefer the string form so "//archive:entry" survives Qt path normalization.
  const std::string s = url.toString().toStdString();
  if (fs::find_archive_payload(s) != std::string::npos || s.starts_with("archive://")) {
    try {
      return fs::Location::from_url(s);
    } catch (...) {
      // fall through
    }
  }
  const QByteArray enc = url.toEncoded();
  if (!enc.isEmpty()) {
    const std::string es = enc.toStdString();
    if (fs::find_archive_payload(es) != std::string::npos || es.starts_with("archive://")) {
      try {
        return fs::Location::from_url(es);
      } catch (...) {
      }
    }
  }
  if (url.isLocalFile()) {
    const std::string local = url.toLocalFile().toStdString();
    // toLocalFile may leave "//archive:…" in the path for our custom URLs.
    if (fs::find_archive_payload(local) != std::string::npos) {
      try {
        return fs::Location::from_url("file://" + local);
      } catch (...) {
      }
    }
    return fs::Location::from_path(std::filesystem::path{local});
  }
  return std::nullopt;
}

} // namespace dirtoo::app

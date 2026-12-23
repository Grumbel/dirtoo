// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dirtoo/fs/location.hpp"

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Location from_path and parent", "[location]")
{
  const auto loc = dirtoo::fs::Location::from_path("/tmp");
  REQUIRE(loc.basename() == "tmp");
  REQUIRE(loc.as_url().starts_with("file://"));

  const auto parent = loc.parent();
  REQUIRE(parent.as_path() == "/");
}

TEST_CASE("Location join", "[location]")
{
  const auto loc = dirtoo::fs::Location::from_path("/tmp");
  const auto child = loc.join("foo");
  REQUIRE(child.as_path() == "/tmp/foo");
}

TEST_CASE("archive location url roundtrip", "[location]")
{
  const auto loc = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "docs/readme.txt");
  REQUIRE(loc.is_archive());
  REQUIRE(loc.as_path().filename() == "demo.zip");
  REQUIRE(loc.entry_path() == "docs/readme.txt");

  // Preferred Python-style encoding.
  const std::string url = loc.as_url();
  REQUIRE(url.find("file://") == 0);
  REQUIRE(url.find("//archive:") != std::string::npos);
  REQUIRE(url.find("docs/readme.txt") != std::string::npos);

  const auto again = dirtoo::fs::Location::from_url(url);
  REQUIRE(again.is_archive());
  REQUIRE(again.as_path() == loc.as_path());
  REQUIRE(again.entry_path() == loc.entry_path());

  // Legacy JAR-style still accepted.
  const auto legacy = dirtoo::fs::Location::from_url("archive:///tmp/demo.zip!/docs/readme.txt");
  REQUIRE(legacy.is_archive());
  REQUIRE(legacy.entry_path() == "docs/readme.txt");

  // Archive root without entry.
  const auto root = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "");
  REQUIRE(root.as_url().ends_with("//archive"));
  const auto root2 = dirtoo::fs::Location::from_url(root.as_url());
  REQUIRE(root2.is_archive());
  REQUIRE(root2.entry_path().empty());
}

TEST_CASE("looks_like_archive", "[location]")
{
  REQUIRE(dirtoo::fs::looks_like_archive("a.zip"));
  REQUIRE(dirtoo::fs::looks_like_archive("b.tar.gz"));
  REQUIRE_FALSE(dirtoo::fs::looks_like_archive("c.txt"));
}

TEST_CASE("archive parent leaves archive at root", "[location]")
{
  const auto root = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "");
  const auto parent = root.parent();
  REQUIRE(parent.is_file());
  REQUIRE(parent.as_path().filename() != "demo.zip");
  REQUIRE_FALSE(parent.is_archive());

  const auto nested = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "a/b");
  const auto up = nested.parent();
  REQUIRE(up.is_archive());
  REQUIRE(up.entry_path() == "a");
}

TEST_CASE("Location percent-encoding roundtrip", "[location]")
{
  // Space
  {
    const auto loc = dirtoo::fs::Location::from_path_unchecked("/tmp/my file.txt");
    const std::string url = loc.as_url();
    REQUIRE(url.find("%20") != std::string::npos);
    REQUIRE(url.find(' ') == std::string::npos);
    const auto again = dirtoo::fs::Location::from_url(url);
    REQUIRE(again.as_path() == loc.as_path());
  }
  // Hash and question mark (would break naive URL parsing / cache keys)
  {
    const auto loc = dirtoo::fs::Location::from_path_unchecked("/tmp/a#b?c.txt");
    const std::string url = loc.as_url();
    REQUIRE(url.find("%23") != std::string::npos);
    REQUIRE(url.find("%3F") != std::string::npos);
    const auto again = dirtoo::fs::Location::from_url(url);
    REQUIRE(again.as_path() == loc.as_path());
  }
  // Archive entry with space
  {
    const auto loc = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "docs/my notes.txt");
    const std::string url = loc.as_url();
    REQUIRE(url.find("%20") != std::string::npos);
    const auto again = dirtoo::fs::Location::from_url(url);
    REQUIRE(again.is_archive());
    REQUIRE(again.entry_path() == loc.entry_path());
  }
}

TEST_CASE("from_human preserves archive payload", "[location]")
{
  // Bare path form users type / see in some UI paths.
  const auto a = dirtoo::fs::Location::from_human("/tmp/demo.zip//archive");
  REQUIRE(a.is_archive());
  REQUIRE(a.as_path().filename() == "demo.zip");
  REQUIRE(a.entry_path().empty());

  const auto b = dirtoo::fs::Location::from_human("/tmp/demo.zip//archive:docs/a");
  REQUIRE(b.is_archive());
  REQUIRE(b.entry_path() == "docs/a");

  // Session/history must not collapse archive to the container path only.
  const auto url = b.as_url();
  const auto again = dirtoo::fs::Location::from_human(url);
  REQUIRE(again.is_archive());
  REQUIRE(again.as_path() == b.as_path());
  REQUIRE(again.entry_path() == b.entry_path());

  // Plain file path still works.
  const auto f = dirtoo::fs::Location::from_human("/tmp/plain");
  REQUIRE(f.is_file());
  REQUIRE_FALSE(f.is_archive());
}

TEST_CASE("from_human expands a leading tilde", "[location]")
{
  const char* home_env = std::getenv("HOME");
  REQUIRE(home_env != nullptr);
  const auto home = dirtoo::fs::Location::from_path(home_env);

  REQUIRE(dirtoo::fs::Location::from_human("~").as_path() == home.as_path());
  REQUIRE(dirtoo::fs::Location::from_human("~/").as_path() == home.as_path());
  REQUIRE(dirtoo::fs::Location::from_human("~/games").as_path() == home.as_path() / "games");

  const auto filtered = dirtoo::fs::Location::from_human("~/games?filter=foo");
  REQUIRE(filtered.as_path() == home.as_path() / "games");
  REQUIRE(filtered.filter_query() == "foo");

  // A tilde that is not the leading path component is kept literally.
  REQUIRE(dirtoo::fs::Location::from_human("/tmp/~/x").as_path() == "/tmp/~/x");
}

TEST_CASE("Location tag:// protocol", "[location]")
{
  const auto loc = dirtoo::fs::Location::from_tag("work");
  REQUIRE(loc.is_tag());
  REQUIRE_FALSE(loc.is_file());
  REQUIRE(loc.tag_query() == "work");
  REQUIRE(loc.as_url() == "tag://work");
  REQUIRE(loc.as_path().empty());

  const auto again = dirtoo::fs::Location::from_url("tag://game:doom");
  REQUIRE(again.is_tag());
  REQUIRE(again.tag_query() == "game:doom");

  const auto multi = dirtoo::fs::Location::from_human("tag://foo,bar");
  REQUIRE(multi.is_tag());
  REQUIRE(multi.tag_query() == "foo,bar");

  const auto round = dirtoo::fs::Location::from_url(multi.as_url());
  REQUIRE(round.is_tag());
  REQUIRE(round.tag_query() == "foo,bar");
}

TEST_CASE("Location set:// protocol", "[location]")
{
  const auto loc = dirtoo::fs::Location::from_set("abcdef0123456789abcdef0123456789");
  REQUIRE(loc.is_set());
  REQUIRE_FALSE(loc.is_file());
  REQUIRE_FALSE(loc.is_tag());
  REQUIRE(loc.set_query() == "abcdef0123456789abcdef0123456789");
  REQUIRE(loc.as_url() == "set://abcdef0123456789abcdef0123456789");
  REQUIRE(loc.as_path().empty());

  const auto again = dirtoo::fs::Location::from_url("set://my-picks");
  REQUIRE(again.is_set());
  REQUIRE(again.set_query() == "my-picks");

  const auto human = dirtoo::fs::Location::from_human("set://refs");
  REQUIRE(human.is_set());
  REQUIRE(human.set_query() == "refs");
}

TEST_CASE("Location filter/search query params", "[location]")
{
  auto base = dirtoo::fs::Location::from_path("/tmp/dirtoo-test-loc");
  auto with_f = base.with_filter("*.png");
  REQUIRE(with_f.filter_query() == "*.png");
  REQUIRE(with_f.search_query().empty());
  REQUIRE(with_f.as_url().find("filter=") != std::string::npos);

  const auto round = dirtoo::fs::Location::from_url(with_f.as_url());
  REQUIRE(round.filter_query() == "*.png");
  REQUIRE(round.as_path() == with_f.as_path());

  auto both = base.with_filter_and_search("tag:work", "readme");
  REQUIRE(both.filter_query() == "tag:work");
  REQUIRE(both.search_query() == "readme");
  const auto round2 = dirtoo::fs::Location::from_url(both.as_url());
  REQUIRE(round2.filter_query() == "tag:work");
  REQUIRE(round2.search_query() == "readme");

  // Parent is the path parent and drops listing modifiers (bar keeps a tip).
  const auto par = both.parent();
  REQUIRE(par.filter_query().empty());
  REQUIRE(par.search_query().empty());
  REQUIRE(par.as_path() == both.as_path().parent_path());

  // join() leaves the query tip (child path has no filter/search).
  const auto joined = both.join("subdir");
  REQUIRE(joined.filter_query().empty());
  REQUIRE(joined.search_query().empty());
  REQUIRE(joined.as_path() == both.as_path() / "subdir");
}

TEST_CASE("Location path trailing slash normalization", "[location]")
{
  const auto a = dirtoo::fs::Location::from_path("/tmp/dirtoo-norm-a");
  const auto b = dirtoo::fs::Location::from_path("/tmp/dirtoo-norm-a/");
  const auto c = dirtoo::fs::Location::from_path("/tmp/dirtoo-norm-a/.");
  REQUIRE(a.as_path() == b.as_path());
  REQUIRE(a.as_path() == c.as_path());
  REQUIRE(a.as_url() == b.as_url());
  REQUIRE(a.as_url() == c.as_url());
  REQUIRE(a == b);
  REQUIRE(a == c);

  // Root keeps a single slash form.
  const auto root = dirtoo::fs::Location::from_path("/");
  const auto root2 = dirtoo::fs::Location::from_path("///");
  REQUIRE(root.as_path() == "/");
  REQUIRE(root2.as_path() == "/");

  const auto human = dirtoo::fs::Location::from_human("/tmp/dirtoo-norm-a/");
  REQUIRE(human.as_path() == a.as_path());
  REQUIRE(human.as_url() == a.as_url());

  const auto unchecked = dirtoo::fs::Location::from_path_unchecked("/tmp/dirtoo-norm-a/");
  REQUIRE(unchecked.as_path() == a.as_path());

  // Archive entry trailing slash collapses.
  const auto ar = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "docs/");
  REQUIRE(ar.entry_path() == "docs");
  const auto ar2 = dirtoo::fs::Location::from_archive("/tmp/demo.zip", "docs");
  REQUIRE(ar.entry_path() == ar2.entry_path());
  REQUIRE(ar.as_url() == ar2.as_url());
}

TEST_CASE("file URL forms resolve to the right path", "[location]")
{
  using dirtoo::fs::Location;
  // A redundant "//" inside the path is not an archive payload.
  CHECK(Location::from_url("file:///tmp/a//b").as_path() == "/tmp/a/b");
  CHECK_FALSE(Location::from_url("file:///tmp/a//b").is_archive());
  // RFC 8089 variants.
  CHECK(Location::from_url("file://localhost/home/x").as_path() == "/home/x");
  CHECK(Location::from_url("file:/tmp/x").as_path() == "/tmp/x");
  CHECK(Location::from_url("file:///tmp/a%20b").as_path() == "/tmp/a b");
  // Other hosts are refused instead of being read as a relative path.
  CHECK_THROWS_AS(Location::from_url("file://otherhost/share/x"), std::invalid_argument);
}

TEST_CASE("archive payload marker is exact", "[location]")
{
  using dirtoo::fs::Location;
  const auto a = Location::from_url("file:///data//archive:inner/x.txt");
  REQUIRE(a.is_archive());
  CHECK(a.as_path() == "/data");
  CHECK(a.entry_path() == "inner/x.txt");

  const auto root = Location::from_url("file:///data/pack.zip//archive");
  REQUIRE(root.is_archive());
  CHECK(root.as_path() == "/data/pack.zip");

  // A directory merely *named* like the marker prefix is a plain path.
  const auto plain = Location::from_url("file:///data//archived/x");
  CHECK_FALSE(plain.is_archive());
  CHECK(plain.as_path() == "/data/archived/x");
}

TEST_CASE("archive payload detection is shared and exact", "[location]")
{
  using dirtoo::fs::Location;
  using dirtoo::fs::find_archive_payload;
  using dirtoo::fs::is_location_string;
  constexpr auto npos = std::string_view::npos;

  CHECK(find_archive_payload("/tmp/a.zip//archive") == 10);
  CHECK(find_archive_payload("/tmp/a.zip//archive:x") == 10);
  CHECK(find_archive_payload("/tmp/a.zip//archive?filter=x") == 10);
  CHECK(find_archive_payload("file:///tmp/a.zip//archive:x") == 17);
  CHECK(find_archive_payload("/tmp//archived/b.zip//archive") == 20);
  CHECK(find_archive_payload("/tmp//archives/x") == npos);
  CHECK(find_archive_payload("/tmp/archive/x") == npos);
  CHECK(find_archive_payload("file:///archive/x") == npos);
  CHECK(find_archive_payload("//archive/x") == npos);
  CHECK(find_archive_payload("//") == npos);
  CHECK(find_archive_payload("") == npos);

  CHECK(is_location_string("file:///tmp/a"));
  CHECK(is_location_string("archive:///tmp/a.zip!/x"));
  CHECK(is_location_string("/tmp/a.zip//archive:x"));
  CHECK_FALSE(is_location_string("/tmp//archives/x"));

  // Typed plain paths keep a literal '%' and are not taken for archives.
  CHECK(Location::from_human("/tmp//archives/a%20b").as_path() == "/tmp/archives/a%20b");
  const auto top = Location::from_human("//archive/x");
  CHECK(top.is_file());
  CHECK(Location::from_human("/tmp/a.zip//archive?filter=x").is_archive());
}

# AGENTS.md — dirtoo

**dirtoo** is a Qt6 / C++23 file manager plus a set of `dt-*` filesystem
command-line tools (CMake, Nix flake, Linux). License **GPL-3.0-or-later**;
every source file carries REUSE SPDX headers:

```cpp
// SPDX-FileCopyrightText: 2026 Ingo Ruhnke <grumbel@gmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later
```

Further reading: **`ARCHITECTURE.md`** (design), **`TODO.md`** (open work,
residual risks), **`REVIEW.md`** (open review findings A1…U3), **`AUDIT.md`**
(file inventory), **`README.md`** (user-facing). The old Python prototype
([dirtoo-py](https://github.com/Grumbel/dirtoo-py.git)) is at most a UX
reference; do not port its bugs.

---

## Layout

```
libs/
  dirops/             # all FS mutations: copy/move/rename/remove/mkdir/
                      # mkfile/symlink/swap, freedesktop Trash (Qt-free)
  dirtoo-fs/          # Location (file + archive URLs), FileInfo
  dirtoo-collection/  # filtered / sorted / grouped visible list, live updates
  dirtoo-filter/      # filter DSL parser, predicates, MediaMetaCache
  dirtoo-watcher/     # inotify directory watching
  dirtoo-thumbnail/   # freedesktop Thumbnailer1 D-Bus client
  dirtoo-archive/     # read-only archive TOC + extract (libarchive)
  dirtoo-hash/        # checksums + ChecksumStore (SQLite)
  dirtoo-tags/        # TagStore (SHA-256 identity; never hashes itself)
  dirtoo-tree/        # recursive size scan, size cache, treemap layout
apps/dirtoo/          # GUI
tools/                # dt-copy, dt-move, dt-filter, dt-trash, …
tests/                # Catch2, single dirtoo-tests binary
resources/  man/  thumbnailers/
```

Out of scope: archive write, remote VFS.

### GUI structure

- **Modularity:** FS mutations go through **dirops**; widgets never contain
  copy/move logic.
- **MainWindow helpers** live in `apps/dirtoo/`: `NavigationHistory`,
  `SearchController`, `TransferController`, `ThumbnailCoordinator`,
  `PathCompletionService`, `ListPipelineWorkers`, `SidebarController` +
  `SidebarPlaces`, `DevicesController`, `LocationChrome`, `FilterSearchChrome`,
  `TagController` + `TagJob`, `QuickFilterBar`, `LiveUpdateQueue`, `DirectoryPane`. Put new
  orchestration in one of those (or a new small type) instead of growing
  `MainWindow`.
- **MainWindow is multi-TU.** Every `main_window_*.cpp` includes
  `main_window_common.hpp` first (the header only forward-declares widgets).
  Put methods in the matching unit:

  | TU | Responsibility |
  |----|----------------|
  | `main_window.cpp` | ctor/dtor, status, show/close lifecycle |
  | `main_window_setup*.cpp` | workers, toolbar, menus, central UI, status bar |
  | `main_window_nav.cpp` / `_load.cpp` | open location, history / async load, watcher, archives |
  | `main_window_location.cpp` / `_sidebar.cpp` | location bar, completion, bookmarks / places tree |
  | `main_window_ops.cpp` | clipboard, FS mutations (`run_mutation()`), read-only gate |
  | `main_window_{sort,filter,thumbs,transfer,view,events,settings,actions,context}.cpp` | as named |

- **Pane filters:** `DirectoryPane` owns the left filter expression and applies
  it through `FilterWorker` off the GUI thread. Ctrl+K focuses the active pane’s
  filter. Both panes share pinned QuickFilter settings and use their own
  directory and expression for chip visibility and selection.
- **Left pane scrollbar:** `DirectoryPane` places the active file view's
  vertical scrollbar on the left in Tiled and Trail View.
- **Filter predicates** are split into
  `libs/dirtoo-filter/src/predicates_{name,media,fuzzy,meta,content,set,tag,misc}.cpp`
  with shared helpers in `predicates_detail.hpp`. Do not reintroduce a
  monolithic `predicates.cpp`.
- **Operations history, not Undo:** every FS mutation the GUI performs
  (success or failure) is append-only logged with timestamp and paths. Do not
  promise transactional rollback.

---

## Coding rules

- C++23 (`std::expected`, `std::span`, ranges, `std::filesystem`), classic
  headers, no modules. Value types, RAII, clear ownership.
- **No exceptions across library APIs** for ordinary errors — use
  `std::expected` / error codes.
- Structured, leveled logging. When stuck, add debug logs; never paper over
  with silent catches. Understand root causes before writing workarounds, and
  document the ones you keep.
- Never iterate with `for (… : directory_iterator(dir, opts, ec))` —
  `operator++` throws. Use the iterator + `increment(ec)` form.
- Stop worker threads with `stop_thread()` (`thread_util.hpp`), never a bare
  `quit(); wait();` before destroying the `QThread`.
- Persist user data with `write_file_atomic()` (`atomic_write.hpp`); open
  SQLite with `dirtoo::hash::open_database()`.
- **Dialogs use GNOME button order** (`[Cancel] [OK]`). Use
  `QDialogButtonBox`; `main.cpp` forces `GnomeLayout` for it and
  `QMessageBox`. Don't hard-code button rows.

### GUI thread must not do I/O

Targets include slow USB / network drives that take 30 s+ to answer, so the
GUI thread does **no** filesystem, D-Bus or network I/O — not even a single
`stat` / `exists` / `readlink` / `rename` / `remove`, and no content MIME
sniffing. This covers directory loads, meta probes, thumbnails, transfers
and content filters (`contains*`, which run in `FilterWorker`).

- One-off calls: `run_io(context, work, done)` (`async_io.hpp`, `dirtoo-io`
  pool; `done` is dropped if `context` died). Mutations: `run_mutation()`.
- Describe entries from `FileInfo` (symlink target / broken / target-is-dir)
  instead of re-stat'ing. Icons via `file_type_icon()`; MIME via
  `mime_from_extension` / `mime_for_entry` (name only) — never
  `QFileIconProvider::icon(QFileInfo)` or `MatchDefault` / `MatchContent`.
- Never capture raw `this` in `QtConcurrent::run` / `QThreadPool` lambdas.

Known residuals are tracked in `TODO.md` §5.

### Dependencies: no fallbacks

The flake pins every dependency. If a feature needs a library or binary,
`find_package(... REQUIRED)` it and call it directly — no "try A, then B"
runtime fallbacks (e.g. archives are **libarchive only**, no bsdtar/7z
spawning). Fail loudly when a guaranteed dependency errors at runtime.
Optional *product* features (UDisks without a system bus) may degrade
gracefully.

---

## Build & test

Enter `nix develop`; it provides toolchain, deps and these scripts (one
out-of-tree build of the whole checkout, libs via `add_subdirectory`):

| Command | Does |
|---------|------|
| `dirtoo-configure [-D…]` | configure (Debug default, tools + tests on) |
| `dirtoo-build [args]` | configure if needed, build |
| `dirtoo-run [args]` | build, start the GUI |
| `dirtoo-run-gdb [args]` | build, run under gdb |
| `dirtoo-test [ctest args]` | build, run `ctest` (offscreen Qt) |

`DIRTOO_BUILD_TYPE` (default `Debug`) and `DIRTOO_BUILD_DIR` (default
`~/.cache/dirtoo/build-<type>`) override the defaults; `<build>/bin` is on
`PATH`. The build reconfigures automatically when the Nix environment
changes.

- **Testable code location:** GUI-independent app code that tests need goes
  in static lib **`dirtoo-app-core`**; the rest of the GUI (all but
  `main.cpp`) is **`dirtoo-app-gui`**, so headless tests can instantiate real
  models/views (see `tests/test_gui_scaling.cpp` for O(n)-regression tests).
  Each source file is listed in exactly one of the two (AUTOMOC).
- **CI** (`.github/workflows/ci.yml`): `nix flake check` plus an ASan+UBSan
  build. Locally:
  `DIRTOO_BUILD_DIR=~/.cache/dirtoo/build-asan dirtoo-configure
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -O1'
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined
  -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address,undefined` then
  `dirtoo-test`. No TSan (uninstrumented Qt → noise).
- **Flake packages:** each `libs/*` is its own output (`.#dirops`,
  `.#dirtoo-fs`, …) with a scoped source fileset, plus `.#dirtoo` (GUI,
  built against the packaged libs with `DIRTOO_IN_TREE_LIBS=OFF`),
  `.#dirtoo-tools`, `.#all-libs`. Packages build RelWithDebInfo.

---

## Documentation

Keep docs accurate in the same change series: update `TODO.md` status /
checklists when you fix, land or open something; update `README.md` and man
pages for user-visible changes; refresh this file when
conventions or structure change. No stale "missing / broken" rows.

---

## Git workflow

Repository: https://github.com/Grumbel/dirtoo.git

- One coherent change per commit; no unrelated reformatting mixed in.
  Subject ≤ ~72 chars, body explains why and what.
- **History is append-only.** Never reset, rebase or rewrite against
  `origin/master` or an earlier tip unless the human explicitly asks for a
  rollback. Fix mistakes with new commits or `git revert`. If local objects
  are lost, recover the consumer's tip first and continue from it.
- **Author and committer are always the maintainer**; the AI goes only in a
  trailer (`Co-Authored-By: Claude <model> <noreply@anthropic.com>` or
  `Co-authored-by: Grok <grok@x.ai>`, whichever produced the change). Never
  use an AI address as author/committer. Use one-shot overrides:

  ```sh
  git -c user.name='Ingo Ruhnke' -c user.email='grumbel@gmail.com' commit -m "…"
  ```

- **Claude Code** commits directly to the current branch; pushing needs an
  explicit request. No bundles.

### Grok Web handoff (Grok Web only)

Grok Web has no repository access and hands off via numbered bundles only.

- Base each bundle on the consumer's current tip (last applied bundle or
  `origin/master`); bundles must stack linearly. State the required parent
  SHA and the tip SHA in the handoff note.
- Name them `dirtoo-NNN-short-kebab-description.bundle` (monotonic `%03d`;
  restart at `001` only when the human declares a new base).
- Produce: `git bundle create x.bundle <parent>..HEAD && git bundle verify x.bundle`.
- Consumer applies with `git pull x.bundle HEAD` — nothing else (no fetch,
  cherry-pick, `am`, rebase). If it doesn't fast-forward, the producer
  must make a correctly stacked bundle.

/**
 * @file index_init.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index init`: a repository for an index of upstream libraries, with its GitHub workflows.
 *
 * The repository holds the entries as people review them. search.toml, signatures and the website are made
 * from them when the index is published, so pull requests never conflict in them.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/support/fs.hpp"

#include <map>
#include <string>
#include <utility>

namespace cx::index_tools {
namespace {

constexpr std::string_view kConfig = R"file(# A cx registry index: https://github.com/AKJ7/cortex
#
# Entries with a `url` are downloaded from there; this is where the others' archives would be.
dl = "archives/{name}-{version}.tar.gz"
)file";

constexpr std::string_view kIgnore = R"file(# Made from the entries when the index is published.
/search.toml
*.sig
/public/
/site/
# The output of `cx index check --jobs`.
/target/
)file";

constexpr std::string_view kAttributes =
    R"file(# The index has the checksum of every overlay file, so git must not change line endings at a checkout, as it does
# on Windows by default.
* -text
)file";

constexpr std::string_view kOwners =
    R"file(# Who reviews changes to which packages. The first line is for everything without a line of its own.
#
# *                 @your-org/index-maintainers
# /fm/t/fmt         @someone
# /overlays/fmt/    @someone
)file";

constexpr std::string_view kReadme = R"file(# A package index for cx

One file per package (`fm/t/fmt`), with one entry per version: where upstream's archive is, its SHA-256,
and the CMake options and targets a project needs. `overlays/` has files that are added to an archive.

## Adding a package

```sh
cx index import vcpkg <vcpkg>/ports <NAME>       # or: cx index import conan <recipes> <NAME>
cx index lint                                    # what is missing or wrong in the entries
cx index check <NAME>                            # builds it as a user would
```

Read the entry, take care of its `# TODO:` lines, and open a pull request. It is built on Linux, macOS and
Windows. When `cx index check` finds something only on GitHub, build it as GitHub does, without what is installed
on your machine: `cx index check <NAME> --isolated` (it needs Podman or Docker).

A library without a CMake project gets one in `overlays/<NAME>/<VERSION>/CMakeLists.txt`:

```sh
cx index overlay <NAME> --sources 'src/*.c'      # or --header-only, or --subdirectory <DIR>
cx index overlay <NAME>                          # after editing it: updates the entry's checksums
```

## Repairing an entry

An entry that is published is never changed, because projects have it in their `cx.lock`. `cx index revise
<NAME>@<VERSION>` copies it as the next `revision` of the same version, and the repair (an option, a target, a
patch in the overlay) goes there. New projects and `cx update` take the new revision. A version nobody should
use any more gets `yanked = true`.

## Updates

Every night, `.github/workflows/bump.yml` looks for upstream's new releases and opens a pull request for
each. `.github/CODEOWNERS` says who reviews which package.

## Publishing

A push to `main` signs the index and publishes it, with its website, on GitHub Pages. So does a schedule, every
day: cx refuses an index that wasn't signed for 14 days, because somebody could be serving an old copy that
hides a fix. GitHub turns schedules off in a repository without commits for 60 days; turn it on again in the
Actions tab. What is in a project's `cx.lock` builds all the same.

1. In the repository's settings, set Pages to deploy from GitHub Actions, and allow Actions to create pull
   requests.
2. Make a key with `cx index keygen --out index.key`. Store the file's text as the secret `CX_INDEX_KEY`,
   keep the file somewhere safe, and give the public key it prints to your users.

```toml
# ~/.config/cx/config.toml
[registries.default]
index = "https://<OWNER>.github.io/<REPOSITORY>"
keys = ["ed25519:..."]
```
)file";

constexpr std::string_view kCheck = R"file(name: check

# Builds the versions a change adds, the way a user would. It runs upstream's build scripts, so it has no
# secrets and can't write to the repository. On Linux it builds in a container without a network, so that what
# the runner has installed doesn't hide a missing dependency.
on:
  pull_request:
  workflow_dispatch: # bump.yml starts it: a pull request made by a workflow starts none itself

permissions:
  contents: read

jobs:
  check:
    strategy:
      fail-fast: false
      matrix:
        include:
          - os: ubuntu-latest
            isolated: --isolated
          - os: macos-latest
          - os: windows-latest
    runs-on: ${{ matrix.os }}
    steps:
      - uses: actions/checkout@v7
        with:
          fetch-depth: 0
      - uses: AKJ7/cortex/setup-cx@v1
      - run: cx index lint --changed-since origin/${{ github.event.repository.default_branch }}
      - run: >-
          cx index check --changed-since origin/${{ github.event.repository.default_branch }} --feature-sets
          ${{ matrix.isolated }}
)file";

constexpr std::string_view kBump = R"file(name: bump

# Looks for upstream's new releases, and opens a pull request for each package that has one.
on:
  schedule:
    - cron: "17 3 * * *"
  workflow_dispatch:

permissions:
  actions: write
  contents: write
  pull-requests: write

jobs:
  bump:
    runs-on: ubuntu-latest
    env:
      GH_TOKEN: ${{ github.token }}
      MAIN: origin/${{ github.event.repository.default_branch }}
    steps:
      - uses: actions/checkout@v7
        with:
          fetch-depth: 0
      - uses: AKJ7/cortex/setup-cx@v1
      # Only entries are written here; check.yml builds them, without this job's permissions.
      - run: cx index bump --all --no-check || echo "::warning::some packages could not be updated"
      - name: Open the pull requests
        run: |
          git config user.name "github-actions[bot]"
          git config user.email "41898282+github-actions[bot]@users.noreply.github.com"
          for file in $(git diff --name-only); do
            case "$file" in
              scopes/*) name="${file#scopes/}" ;;
              *) name="${file##*/}" ;;
            esac
            branch="bump/$name"
            git checkout --quiet -B "$branch" "$MAIN"
            git add -- "$file"
            if [ -d "overlays/${name/\//.}" ]; then git add -- "overlays/${name/\//.}"; fi
            version="$(git diff --cached -- "$file" | sed -n 's/^+version = "\(.*\)"/\1/p' | tail -n 1)"
            git commit --quiet -m "$name $version"
            # The same update may be waiting for its review since yesterday; only its `published` differs then.
            if git rev-parse --quiet --verify "origin/$branch" >/dev/null &&
              [ "$(git show "origin/$branch:$file" | grep -v '^published = ')" = "$(grep -v '^published = ' "$file")" ]; then
              continue
            fi
            git push --quiet --force origin "$branch"
            gh pr create --head "$branch" --title "$name $version" \
              --body "Upstream released $version. Check that the entry's options and overlay still fit." ||
              gh pr edit "$branch" --title "$name $version"
            gh workflow run check.yml --ref "$branch"
          done
)file";

constexpr std::string_view kPublish = R"file(name: publish

# Signs the index and puts it on GitHub Pages, with a website next to it.
on:
  push:
    branches: [main, master]
  schedule: # the signed list of files is only valid for 14 days
    - cron: "43 4 * * *"
  workflow_dispatch:

permissions:
  contents: read
  id-token: write
  pages: write

concurrency:
  group: publish

jobs:
  publish:
    runs-on: ubuntu-latest
    environment:
      name: github-pages
      url: ${{ steps.deploy.outputs.page_url }}
    steps:
      - uses: actions/checkout@v7
      - uses: AKJ7/cortex/setup-cx@v1
      - id: pages
        uses: actions/configure-pages@v5
      - name: Sign the index and write the website
        env:
          CX_INDEX_KEY: ${{ secrets.CX_INDEX_KEY }}
          URL: ${{ steps.pages.outputs.base_url }}
        run: |
          mkdir public
          # Only what cx reads: anything else in the repository would be signed and published with it.
          git ls-files -z -- config.toml ':(glob)overlays/**' ':(glob)[0-9]/**' ':(glob)??/**' ':(glob)scopes/**' |
            xargs -0 cp --parents -t public
          cx index search public
          if [ -z "$CX_INDEX_KEY" ]; then
            echo "::error::the secret CX_INDEX_KEY is not set; users who have the public key would refuse the index"
            exit 1
          fi
          (umask 077 && printf '%s\n' "$CX_INDEX_KEY" > "$RUNNER_TEMP/index.key")
          cx index sign public --key "$RUNNER_TEMP/index.key" --valid-for 14d
          rm "$RUNNER_TEMP/index.key"
          cx index site public public --url "$URL"
      - uses: actions/upload-pages-artifact@v5
        with:
          path: public
      - id: deploy
        uses: actions/deploy-pages@v5
)file";

} // namespace

std::map<std::string, std::string> repository_files() {
    return {{".github/CODEOWNERS", std::string{kOwners}},
            {".github/workflows/bump.yml", std::string{kBump}},
            {".github/workflows/check.yml", std::string{kCheck}},
            {".github/workflows/publish.yml", std::string{kPublish}},
            {".gitattributes", std::string{kAttributes}},
            {".gitignore", std::string{kIgnore}},
            {"README.md", std::string{kReadme}},
            {"config.toml", std::string{kConfig}}};
}

Result<void> init(const std::filesystem::path& dir) {
    const auto files = repository_files();
    for (const auto& [file, text] : files) {
        if (fs::exists(dir / file)) {
            return fail("`{}` already exists; `cx index init` starts a new index and never overwrites a file",
                        (dir / file).string());
        }
    }
    for (const auto& [file, text] : files) {
        if (auto written = fs::write_file(dir / file, text); !written) {
            return written;
        }
    }
    return {};
}

} // namespace cx::index_tools

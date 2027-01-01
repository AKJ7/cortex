# Introduction

`cx` is a package manager and build tool for C and C++, in the spirit of
Cargo and uv. You describe a package in `cx.toml`, and `cx` does the rest:

- **Resolves dependencies:** picks one version of every package with
  PubGrub, and explains in plain language when no combination works.
- **Fetches sources:** from a registry, git or a local path, and records
  exactly what it used in `cx.lock`.
- **Generates and drives a CMake build:** your package and all of its
  dependencies are built together, and cx writes the CMake for you.

```console
$ cx new hello
     Created binary (application) `hello` package
$ cd hello
$ cx run
   Compiling hello v0.1.0 (/home/me/hello)
    Finished `debug` profile [unoptimized + debuginfo] in 1.08s
     Running `target/debug/hello`
Hello, world!
```

Dependencies can be plain CMake projects as well as cx packages. That means
the existing C and C++ ecosystem is usable from day one.

## Where to go next

- **New to cx?** Start with [Installation](installation.md) and
  [Getting started](getting-started.md).
- **Looking something up?** See the [cx.toml reference](reference/manifest.md)
  and the [command reference](reference/commands.md).

## Contents

### Guide

- @subpage installation
- @subpage getting-started
- @subpage importing
- @subpage package-layout
- @subpage dependencies
- @subpage features
- @subpage profiles
- @subpage testing
- @subpage scripts
- @subpage build-scripts
- @subpage modules
- @subpage gpu
- @subpage workspaces
- @subpage toolchains
- @subpage embedded
- @subpage build-cache
- @subpage lockfile
- @subpage registries
- @subpage publishing
- @subpage installing
- @subpage distributing
- @subpage vendoring
- @subpage security-guide
- @subpage configuration
- @subpage extending
- @subpage output
- @subpage ci
- @subpage agents
- @subpage dev-tools
- @subpage ides
- @subpage external-tools
- @subpage performance

### Reference

- @subpage reference-manifest
- @subpage reference-commands
- @subpage reference-environment

## Status

cx runs on Linux, macOS and Windows (MSVC, clang-cl and MinGW-w64), and all
three are tested in CI. Windows has seen the least use so far. Not there yet:

- a public registry: [`cx-registry`](publishing.md#running-a-registry-cx-registry)
  is meant for small teams, and a seed index of existing libraries is only
  planned (cx already reads [upstream archives](registries.md#upstream-archives-and-overlays))
- a public advisory database for [`cx audit`](security.md)

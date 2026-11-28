#pragma once

// The remote artifact store (roadmap 26): a shared place for the artifact cache's
// compiled dependencies (`<cache>/artifacts/<name>-<key>/`, see cmake_gen.cpp), so
// CI runners and teammates don't compile the same dependency again.
//
//   build.artifact-store = "https://cache.example.com/cx"  (or file://, or a directory)
//   build.artifact-store-write = true                      (CI with credentials)
//   build.artifact-keys = ["ed25519:..."]                  (readers: entries must be signed)
//   build.artifact-signing-key = "/path/to/key"            (writers: sign what they upload)
//
// An entry is `<store>/<name>-<key>.tar.gz` (and `.sig` when signed): the artifact
// directory, plus `cx-artifact.toml` with the SHA-256 of every file, checked before
// the entry is used. Keys come from CMake at configure time, which writes them to
// `<build>/cx-artifacts.txt`; cx downloads missing entries after configuring (and
// configures again if it got any) and uploads new ones after a successful build.
// Uploads are `PUT`s with the token of the registry named `artifact-store`
// (CX_TOKEN_ARTIFACT_STORE, `cx login --registry artifact-store`, or its credential
// provider), sent only to the store's host. The store is never asked offline, and
// a store that can't be reached is a warning, then a local build.

#include "cx/formats/signing.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx::artifact_store {

struct Settings {
    std::string url;
    bool write = false;
    std::vector<signing::PublicKey> keys;
    std::optional<signing::SecretKey> signing_key;
};

/// The configured store, or nullopt. Fails for unreadable keys.
Result<std::optional<Settings>> settings();

/// The artifact directories CMake listed for this build.
std::vector<std::filesystem::path> listed(const std::filesystem::path& build_dir);

/// An artifact directory as a store entry (reproducible .tar.gz with cx-artifact.toml).
Result<std::string> pack(const std::filesystem::path& dir);

/// Unpacks and checks an entry into `dir` (replacing it atomically).
Result<void> unpack(std::string_view entry, const std::filesystem::path& dir);

/// Downloads the entries of `dirs` that aren't in the local cache. Returns how many
/// arrived. Unreachable stores and bad entries are warnings, never errors.
std::size_t fetch(const Settings& settings, const std::vector<std::filesystem::path>& dirs);

/// Uploads the local artifacts the store doesn't have yet (marked `.cx-stored` after).
Result<std::size_t> store(const Settings& settings, const std::vector<std::filesystem::path>& dirs);

} // namespace cx::artifact_store

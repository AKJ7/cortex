#pragma once

// A deterministic deflate encoder (RFC 1951) for `cx package` archives (roadmap 22).
// zip.hpp has the decoder.
//
// cx owns the encoder instead of using zlib so the bytes of an archive (and so its
// checksum) only change when cx decides they do: every choice below is a pure
// function of the input, with fixed parameters.

#include <string>
#include <string_view>

namespace cx::deflate {

/// Compresses `data` into a raw deflate stream: LZ77 with a 32 KiB window and hash
/// chains, then for each block the smallest of stored, fixed Huffman and dynamic
/// Huffman coding.
std::string compress(std::string_view data);

} // namespace cx::deflate

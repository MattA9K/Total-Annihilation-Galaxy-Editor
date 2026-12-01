#pragma once

// Reading and writing a whole buffer through a file stream, a piece at a time. On Windows the C runtime's _read and
// _write refuse a single call of more than INT_MAX bytes, and libstdc++ in the MinGW build passes one stream read or
// write straight down, so one call for the 2.4 GB random map tileset fails and the archive looks missing. Pieces of
// 64 MB stay far below that limit on every platform.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <ostream>

namespace galaxy {

inline constexpr std::size_t kStreamPieceBytes = std::size_t{64} * 1024 * 1024;

// Reads exactly size bytes into data. False when the file ends early or a read fails.
inline bool readFully(std::istream& in, std::uint8_t* data, std::size_t size) {
    std::size_t done = 0;
    while (done < size) {
        const std::size_t piece = std::min(kStreamPieceBytes, size - done);
        in.read(reinterpret_cast<char*>(data + done), static_cast<std::streamsize>(piece));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            return false;
        }
        done += static_cast<std::size_t>(got);
        if (!in && done < size) {
            return false;
        }
    }
    return true;
}

// Writes size bytes from data. False when a write fails.
inline bool writeFully(std::ostream& out, const std::uint8_t* data, std::size_t size) {
    std::size_t done = 0;
    while (done < size && out) {
        const std::size_t piece = std::min(kStreamPieceBytes, size - done);
        out.write(reinterpret_cast<const char*>(data + done), static_cast<std::streamsize>(piece));
        done += piece;
    }
    return static_cast<bool>(out);
}

}  // namespace galaxy

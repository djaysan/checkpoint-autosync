/*
 *   This file is part of Checkpoint
 *   Copyright (C) 2017-2026 Bernardo Giordano, FlagBrew
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   Additional Terms 7.b and 7.c of GPLv3 apply to this file:
 *       * Requiring preservation of specified reasonable legal notices or
 *         author attributions in that material or in the Appropriate Legal
 *         Notices displayed by works containing it.
 *       * Prohibiting misrepresentation of the origin of that material,
 *         or requiring that modified versions of such material be marked in
 *         reasonable ways as different from the original version.
 */

#ifndef FINGERPRINT_HPP
#define FINGERPRINT_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The byte stream the title_fingerprint script binding feeds SHA-256, kept free
// of libctru and mbedtls so tests/fingerprint-test.cpp can pin it down on the
// host. Two consoles holding the same archive content must produce the same
// hash whatever order FS lists the files in, so the stream is defined over the
// files alone (a folder carries no bytes), in a fixed order:
//
//   for each file, sorted by its archive-absolute UTF-8 path ("/main"):
//       path bytes, one NUL, the size as 8 bytes little-endian, the contents
namespace Fingerprint {
    // The canonical order: bytewise on the UTF-8 path. std::string's own < is
    // exactly that, since char_traits<char> compares as unsigned char.
    inline void sortPaths(std::vector<std::string>& paths)
    {
        std::sort(paths.begin(), paths.end());
    }

    // What precedes a file's contents in the stream.
    inline std::string header(const std::string& path, uint64_t size)
    {
        std::string out = path;
        out.push_back('\0');
        for (int i = 0; i < 8; i++) {
            out.push_back((char)((size >> (8 * i)) & 0xFF));
        }
        return out;
    }

    // Lowercase hex of the digest, the form scripts store and compare.
    inline std::string hex(const unsigned char* digest, size_t size)
    {
        static const char digits[] = "0123456789abcdef";
        std::string out;
        for (size_t i = 0; i < size; i++) {
            out.push_back(digits[digest[i] >> 4]);
            out.push_back(digits[digest[i] & 0x0F]);
        }
        return out;
    }
}

#endif

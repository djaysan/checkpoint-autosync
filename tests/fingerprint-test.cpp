/* Host test for the title_fingerprint byte stream (3ds/include/fingerprint.hpp). */

#include "fingerprint.hpp"
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
    // The stream title_fingerprint hands SHA-256, built the way the 3DS side
    // builds it (3ds/source/script/scripthost.cpp): list the files in whatever
    // order FS gives them, sort, then header + contents per file. `chunk` is the
    // read size, which must not matter.
    std::string stream(const std::vector<std::pair<std::string, std::string>>& listing, size_t chunk)
    {
        std::map<std::string, std::string> files(listing.begin(), listing.end());
        std::vector<std::string> paths;
        for (const auto& entry : listing) {
            paths.push_back(entry.first);
        }
        Fingerprint::sortPaths(paths);

        std::string out;
        for (const std::string& path : paths) {
            const std::string& data = files[path];
            out += Fingerprint::header(path, data.size());
            for (size_t done = 0; done < data.size(); done += chunk) {
                out += data.substr(done, chunk);
            }
        }
        return out;
    }
}

int main()
{
    // Header: path, one NUL, size as 8 bytes little-endian.
    {
        const std::string h = Fingerprint::header("/main", 0x0102030405060708ULL);
        const std::string want("/main\0\x08\x07\x06\x05\x04\x03\x02\x01", 14);
        assert(h == want);
        assert(Fingerprint::header("/e", 0) == std::string("/e\0\0\0\0\0\0\0\0\0", 11));
    }

    // Order is bytewise on the UTF-8 path: '.' (0x2E) sorts before '/' (0x2F),
    // upper case before lower case, and a non-ASCII byte (>= 0x80) after all of
    // ASCII, i.e. unsigned, whatever the signedness of char on this compiler.
    {
        std::vector<std::string> paths = {"/b", "/\xC3\xA9t\xC3\xA9", "/a/z", "/a.z", "/B", "/a"};
        Fingerprint::sortPaths(paths);
        const std::vector<std::string> want = {"/B", "/a", "/a.z", "/a/z", "/b", "/\xC3\xA9t\xC3\xA9"};
        assert(paths == want);
    }

    // The same content listed in a different order, read in different chunk
    // sizes, gives the same stream: what makes two consoles agree.
    {
        const std::vector<std::pair<std::string, std::string>> a = {
            {"/main", std::string("save\0data", 9)}, {"/sub/b.bin", "BB"}, {"/empty", ""}, {"/sub/a.bin", "A"}};
        const std::vector<std::pair<std::string, std::string>> b = {
            {"/sub/a.bin", "A"}, {"/empty", ""}, {"/main", std::string("save\0data", 9)}, {"/sub/b.bin", "BB"}};
        assert(stream(a, 1) == stream(b, 0x10000));
        assert(stream(a, 4) == stream(a, 3));

        const std::string want = std::string("/empty\0\0\0\0\0\0\0\0\0", 15) + std::string("/main\0\x09\0\0\0\0\0\0\0save\0data", 23) +
                                 std::string("/sub/a.bin\0\x01\0\0\0\0\0\0\0A", 20) + std::string("/sub/b.bin\0\x02\0\0\0\0\0\0\0BB", 21);
        assert(stream(a, 2) == want);

        // One changed byte, or the same bytes under another name, is another stream.
        const std::vector<std::pair<std::string, std::string>> c = {
            {"/main", std::string("save\0datb", 9)}, {"/sub/b.bin", "BB"}, {"/empty", ""}, {"/sub/a.bin", "A"}};
        const std::vector<std::pair<std::string, std::string>> d = {
            {"/main", std::string("save\0data", 9)}, {"/sub/c.bin", "BB"}, {"/empty", ""}, {"/sub/a.bin", "A"}};
        assert(stream(a, 2) != stream(c, 2));
        assert(stream(a, 2) != stream(d, 2));
    }

    // Digest to text: lowercase hex, two characters per byte, high nibble first.
    {
        const unsigned char digest[4] = {0x00, 0x0F, 0xA5, 0xFF};
        assert(Fingerprint::hex(digest, 4) == "000fa5ff");
    }

    return 0;
}

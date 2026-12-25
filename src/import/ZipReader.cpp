#include "ZipReader.h"

#include "util/PathUtf8.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <vector>
#include <zlib.h>

namespace chisel::io {

namespace {

constexpr uint32_t kEocdSig = 0x06054b50;
constexpr uint32_t kCentralSig = 0x02014b50;
constexpr uint32_t kLocalSig = 0x04034b50;
constexpr uint32_t kZip64EocdSig = 0x06064b50;
constexpr uint32_t kZip64LocatorSig = 0x07064b50;
constexpr std::size_t kEocdMinSize = 22;
constexpr std::size_t kZip64EocdMinSize = 56;
constexpr std::size_t kZip64LocatorSize = 20;
constexpr uint16_t kZip64ExtraId = 1;
// In a field of the original format: the real value is in a ZIP64 record.
constexpr uint32_t kInZip64 = 0xFFFFFFFF;
constexpr uint16_t kInZip64Short = 0xFFFF;
// More than any real 3MF model needs. A small file can expand to a thousand
// times its size.
constexpr std::size_t kMaxEntrySize = std::size_t{1} << 30;
constexpr std::size_t kMaxCommentSize = 65535;

uint16_t readU16(const std::string& s, std::size_t off) {
    return static_cast<uint16_t>(static_cast<unsigned char>(s[off]) |
                                 (static_cast<unsigned char>(s[off + 1]) << 8));
}
uint32_t readU32(const std::string& s, std::size_t off) {
    return static_cast<uint32_t>(static_cast<unsigned char>(s[off])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(s[off + 1])) << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(s[off + 2])) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(s[off + 3])) << 24);
}
uint64_t readU64(const std::string& s, std::size_t off) {
    return readU32(s, off) | (static_cast<uint64_t>(readU32(s, off + 4)) << 32);
}

// Whether `length` bytes from `off` are inside a file of `size` bytes. Written so
// that offsets from a damaged file can't overflow.
bool fits(uint64_t off, uint64_t length, std::size_t size) {
    return off <= size && length <= size - off;
}

struct CentralDirectory {
    uint64_t start = 0;
    uint64_t entries = 0;
};

// Where the list of entries is, from the end-of-central-directory record at
// `eocdPos`, or from the ZIP64 one before it. nullopt if that one is damaged.
std::optional<CentralDirectory> findCentralDirectory(const std::string& data, std::size_t eocdPos) {
    CentralDirectory dir{readU32(data, eocdPos + 16), readU16(data, eocdPos + 10)};
    if (dir.start != kInZip64 && dir.entries != kInZip64Short)
        return dir;
    if (eocdPos < kZip64LocatorSize ||
        readU32(data, eocdPos - kZip64LocatorSize) != kZip64LocatorSig)
        return dir; // exactly 65535 entries, without ZIP64
    const uint64_t pos = readU64(data, eocdPos - kZip64LocatorSize + 8);
    if (!fits(pos, kZip64EocdMinSize, data.size()) ||
        readU32(data, static_cast<std::size_t>(pos)) != kZip64EocdSig)
        return std::nullopt;
    dir.entries = readU64(data, static_cast<std::size_t>(pos) + 32);
    dir.start = readU64(data, static_cast<std::size_t>(pos) + 48);
    return dir;
}

struct EntryLocation {
    uint64_t uncompressedSize = 0;
    uint64_t compressedSize = 0;
    uint64_t localOffset = 0;
};

// Replaces the values that don't fit their fields with those from the entry's ZIP64
// extra field. That has only the values that are needed, in this order.
bool readZip64Extra(const std::string& data, std::size_t pos, std::size_t end,
                    EntryLocation& entry) {
    uint64_t* const values[] = {&entry.uncompressedSize, &entry.compressedSize, &entry.localOffset};
    if (std::none_of(std::begin(values), std::end(values),
                     [](const uint64_t* v) { return *v == kInZip64; }))
        return true;
    while (pos + 4 <= end) {
        const uint16_t id = readU16(data, pos);
        const std::size_t fieldEnd = pos + 4 + readU16(data, pos + 2);
        pos += 4;
        if (fieldEnd > end)
            return false;
        if (id == kZip64ExtraId) {
            for (uint64_t* value : values) {
                if (*value != kInZip64)
                    continue;
                if (pos + 8 > fieldEnd)
                    return false;
                *value = readU64(data, pos);
                pos += 8;
            }
            return true;
        }
        pos = fieldEnd;
    }
    return false;
}

// Raw DEFLATE (no zlib/gzip wrapper) — the compression zip entries use.
// The memory grows with the data that's actually there, whatever size the file
// claims.
bool inflateRaw(const std::string& compressed, std::size_t uncompressedSize, std::string& out) {
    out.clear();
    if (uncompressedSize == 0)
        return true;

    z_stream strm{};
    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK)
        return false;

    strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.data()));
    strm.avail_in = static_cast<uInt>(compressed.size());

    std::vector<char> chunk(256 * 1024);
    int ret = Z_OK;
    while (ret == Z_OK && out.size() <= uncompressedSize) {
        strm.next_out = reinterpret_cast<Bytef*>(chunk.data());
        strm.avail_out = static_cast<uInt>(chunk.size());
        ret = inflate(&strm, Z_NO_FLUSH); // Z_BUF_ERROR if the input ends too early
        out.append(chunk.data(), chunk.size() - strm.avail_out);
    }
    inflateEnd(&strm);
    return ret == Z_STREAM_END && out.size() == uncompressedSize;
}

} // namespace

ZipExtractResult zipExtractBySuffix(const std::filesystem::path& archivePath,
                                    const std::string& entrySuffix) {
    ZipExtractResult out;

    std::ifstream f(archivePath, std::ios::binary);
    if (!f) {
        out.error = "Cannot open file: " + chisel::util::pathToUtf8(archivePath);
        return out;
    }
    std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < kEocdMinSize) {
        out.error = "not a valid ZIP archive (too small)";
        return out;
    }

    // Find the End Of Central Directory record by scanning backward for its
    // signature — it's always the last thing in the file, but may be
    // preceded by an (up to 65535-byte) comment field.
    const std::size_t searchStart = data.size() >= (kEocdMinSize + kMaxCommentSize)
                                        ? data.size() - kEocdMinSize - kMaxCommentSize
                                        : 0;
    std::size_t eocdPos = std::string::npos;
    for (std::size_t p = data.size() - kEocdMinSize + 1; p-- > searchStart;) {
        if (readU32(data, p) == kEocdSig) {
            eocdPos = p;
            break;
        }
    }
    if (eocdPos == std::string::npos) {
        out.error = "not a valid ZIP archive (no end-of-central-directory record found)";
        return out;
    }

    const auto directory = findCentralDirectory(data, eocdPos);
    if (!directory || directory->start > data.size()) {
        out.error = "malformed ZIP archive (its list of entries can't be found)";
        return out;
    }

    std::size_t pos = static_cast<std::size_t>(directory->start);
    bool found = false;
    uint16_t method = 0;
    EntryLocation entry;

    for (uint64_t i = 0; i < directory->entries && !found; ++i) {
        if (!fits(pos, 46, data.size()) || readU32(data, pos) != kCentralSig)
            break;
        uint16_t m = readU16(data, pos + 10);
        uint16_t nameLen = readU16(data, pos + 28);
        uint16_t extraLen = readU16(data, pos + 30);
        uint16_t commentLen = readU16(data, pos + 32);
        if (pos + 46 + nameLen > data.size())
            break;
        std::string name = data.substr(pos + 46, nameLen);

        if (name.size() >= entrySuffix.size() &&
            name.compare(name.size() - entrySuffix.size(), entrySuffix.size(), entrySuffix) == 0) {
            found = true;
            method = m;
            entry = {readU32(data, pos + 24), readU32(data, pos + 20), readU32(data, pos + 42)};
            const std::size_t extraStart = pos + 46 + nameLen;
            if (!readZip64Extra(data, extraStart, std::min(extraStart + extraLen, data.size()),
                                entry)) {
                out.error = "malformed ZIP entry (its size or position is missing)";
                return out;
            }
        }

        pos += 46 + nameLen + extraLen + commentLen;
    }

    if (!found) {
        out.error = "ZIP archive has no entry matching '" + entrySuffix + "'";
        return out;
    }

    const std::size_t localOffset = static_cast<std::size_t>(entry.localOffset);
    if (!fits(entry.localOffset, 30, data.size()) || readU32(data, localOffset) != kLocalSig) {
        out.error = "malformed ZIP local file header";
        return out;
    }
    uint16_t localNameLen = readU16(data, localOffset + 26);
    uint16_t localExtraLen = readU16(data, localOffset + 28);
    std::size_t dataStart = localOffset + 30 + localNameLen + localExtraLen;
    if (!fits(dataStart, entry.compressedSize, data.size())) {
        out.error = "malformed ZIP entry (compressed data extends past end of file)";
        return out;
    }
    if (entry.uncompressedSize > kMaxEntrySize) {
        out.error = "ZIP entry is too large (" + std::to_string(entry.uncompressedSize) +
                    " bytes uncompressed)";
        return out;
    }
    std::string compressed = data.substr(dataStart, static_cast<std::size_t>(entry.compressedSize));

    if (method == 0) { // stored
        out.bytes = std::move(compressed);
    } else if (method == 8) { // deflate
        if (!inflateRaw(compressed, static_cast<std::size_t>(entry.uncompressedSize), out.bytes)) {
            out.error = "failed to decompress ZIP entry (corrupt DEFLATE stream)";
            out.bytes.clear();
        }
    } else {
        out.error = "unsupported ZIP compression method (" + std::to_string(method) +
                    ") — only stored/deflate are supported";
    }
    return out;
}

} // namespace chisel::io

#include "net/galaxy_template.h"
#include "net/protocol.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace spore_mp::net {

uint32_t ComputeFnv1a32(const uint8_t* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return (h == 0u) ? 1u : h;
}

void EnsureDirRecursiveW(const std::wstring& dir) {
    if (dir.empty()) return;
    size_t pos = 0;
    if (dir.size() >= 2 && dir[1] == L':') {
        pos = 2;
    }
    while (true) {
        pos = dir.find_first_of(L"\\/", pos + 1);
        const std::wstring sub = (pos == std::wstring::npos) ? dir : dir.substr(0, pos);
        if (!sub.empty()) {
            CreateDirectoryW(sub.c_str(), nullptr);
        }
        if (pos == std::wstring::npos) break;
    }
}

bool ReadFileSharedW(const std::wstring& path, std::vector<uint8_t>& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(),
                           GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0 ||
        li.QuadPart > static_cast<LONGLONG>(kMaxGalaxyTemplateBytes)) {
        CloseHandle(h);
        return false;
    }

    const size_t totalSize = static_cast<size_t>(li.QuadPart);
    out.resize(totalSize);

    size_t offset = 0;
    while (offset < totalSize) {
        const DWORD chunk = static_cast<DWORD>((totalSize - offset) > 0x100000u ? 0x100000u : (totalSize - offset));
        DWORD readBytes = 0;
        if (!ReadFile(h, out.data() + offset, chunk, &readBytes, nullptr) || readBytes == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        offset += readBytes;
    }

    CloseHandle(h);
    return true;
}

bool WriteFileBytesW(const std::wstring& path, const void* data, size_t len) {
    const size_t sep = path.find_last_of(L"\\/");
    if (sep != std::wstring::npos) {
        EnsureDirRecursiveW(path.substr(0, sep));
    }

    HANDLE h = CreateFileW(path.c_str(),
                           GENERIC_WRITE,
                           FILE_SHARE_READ,
                           nullptr,
                           CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < len) {
        const DWORD chunk = static_cast<DWORD>((len - offset) > 0x100000u ? 0x100000u : (len - offset));
        DWORD written = 0;
        if (!WriteFile(h, bytes + offset, chunk, &written, nullptr) || written == 0) {
            CloseHandle(h);
            return false;
        }
        offset += written;
    }

    CloseHandle(h);
    return true;
}

std::wstring GetSharedGalaxyCacheDirW() {
    wchar_t localBuf[MAX_PATH] = {};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localBuf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::wstring(localBuf, len) + L"\\SporeMP\\SharedGalaxy";
    }
    return L"SharedGalaxy";
}

bool PackGalaxyTemplateFromGameDir(const std::wstring& game0Dir,
                                   uint16_t planetCount,
                                   std::vector<uint8_t>& outBlob,
                                   uint32_t& outHash) {
    outBlob.clear();
    outHash = 0;

    std::vector<uint8_t> stars;
    if (!ReadFileSharedW(game0Dir + L"\\stars.db", stars) || stars.empty()) {
        return false;
    }

    std::vector<uint8_t> pkp;
    ReadFileSharedW(game0Dir + L"\\planetRecords.pkp", pkp);

    std::vector<uint8_t> pld;
    ReadFileSharedW(game0Dir + L"\\PlanetScripts.pld", pld);

    const uint64_t totalSize = sizeof(GalaxyTemplateHeader) +
                               static_cast<uint64_t>(stars.size()) +
                               static_cast<uint64_t>(pkp.size()) +
                               static_cast<uint64_t>(pld.size());
    if (totalSize > kMaxGalaxyTemplateBytes) {
        return false;
    }

    outHash = ComputeFnv1a32(stars.data(), stars.size());

    GalaxyTemplateHeader hdr{};
    hdr.magic = kGalaxyTemplateMagic;
    hdr.version = kGalaxyTemplateVersion;
    hdr.planetCount = planetCount;
    hdr.galaxyHash = outHash;
    hdr.starsDbSize = static_cast<uint32_t>(stars.size());
    hdr.planetRecordsPkpSize = static_cast<uint32_t>(pkp.size());
    hdr.planetScriptsPldSize = static_cast<uint32_t>(pld.size());
    hdr.reserved = 0;

    outBlob.resize(static_cast<size_t>(totalSize));
    std::memcpy(outBlob.data(), &hdr, sizeof(hdr));
    size_t off = sizeof(hdr);
    std::memcpy(outBlob.data() + off, stars.data(), stars.size());
    off += stars.size();
    if (!pkp.empty()) {
        std::memcpy(outBlob.data() + off, pkp.data(), pkp.size());
        off += pkp.size();
    }
    if (!pld.empty()) {
        std::memcpy(outBlob.data() + off, pld.data(), pld.size());
    }
    return true;
}

bool ParseGalaxyTemplateHeader(const uint8_t* blob, size_t size, GalaxyTemplateHeader& outHdr) {
    if (!blob || size < sizeof(GalaxyTemplateHeader) || size > kMaxGalaxyTemplateBytes) {
        return false;
    }
    std::memcpy(&outHdr, blob, sizeof(outHdr));
    if (outHdr.magic != kGalaxyTemplateMagic || outHdr.version != kGalaxyTemplateVersion) {
        return false;
    }
    if (outHdr.starsDbSize == 0 || outHdr.galaxyHash == 0) {
        return false;
    }
    const uint64_t expected = sizeof(GalaxyTemplateHeader) +
                              static_cast<uint64_t>(outHdr.starsDbSize) +
                              static_cast<uint64_t>(outHdr.planetRecordsPkpSize) +
                              static_cast<uint64_t>(outHdr.planetScriptsPldSize);
    if (expected != static_cast<uint64_t>(size)) {
        return false;
    }
    return true;
}

bool UnpackGalaxyTemplateToGameDir(const uint8_t* blob,
                                   size_t size,
                                   const std::wstring& game0Dir,
                                   uint32_t& outHash,
                                   uint16_t& outPlanetCount) {
    outHash = 0;
    outPlanetCount = 0;

    GalaxyTemplateHeader hdr{};
    if (!ParseGalaxyTemplateHeader(blob, size, hdr)) {
        return false;
    }

    EnsureDirRecursiveW(game0Dir);
    size_t off = sizeof(GalaxyTemplateHeader);
    if (!WriteFileBytesW(game0Dir + L"\\stars.db", blob + off, hdr.starsDbSize)) {
        return false;
    }
    off += hdr.starsDbSize;

    if (hdr.planetRecordsPkpSize > 0) {
        if (!WriteFileBytesW(game0Dir + L"\\planetRecords.pkp", blob + off, hdr.planetRecordsPkpSize)) {
            return false;
        }
        off += hdr.planetRecordsPkpSize;
    }
    if (hdr.planetScriptsPldSize > 0) {
        if (!WriteFileBytesW(game0Dir + L"\\PlanetScripts.pld", blob + off, hdr.planetScriptsPldSize)) {
            return false;
        }
    }

    WriteFileBytesW(game0Dir + L"\\valid", "", 0);
    WriteGalaxyMarkerHashW(game0Dir, hdr.galaxyHash);

    outHash = hdr.galaxyHash;
    outPlanetCount = hdr.planetCount;
    return true;
}

uint32_t ReadGalaxyMarkerHashW(const std::wstring& game0Dir) {
    std::vector<uint8_t> bytes;
    if (!ReadFileSharedW(game0Dir + L"\\mp_galaxy.txt", bytes) || bytes.empty()) {
        return 0;
    }
    std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    char* endPtr = nullptr;
    const unsigned long val = std::strtoul(text.c_str(), &endPtr, 16);
    if (endPtr == text.c_str()) {
        return 0;
    }
    return static_cast<uint32_t>(val);
}

bool WriteGalaxyMarkerHashW(const std::wstring& game0Dir, uint32_t hash) {
    char buf[32] = {};
    const int n = std::snprintf(buf, sizeof(buf), "%08x\n", hash);
    if (n <= 0) return false;
    return WriteFileBytesW(game0Dir + L"\\mp_galaxy.txt", buf, static_cast<size_t>(n));
}

}  // namespace spore_mp::net

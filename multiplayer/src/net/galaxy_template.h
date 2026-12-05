#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace spore_mp::net {

constexpr uint32_t kGalaxyTemplateMagic = 0x58475053u;  // "SPGX"
constexpr uint16_t kGalaxyTemplateVersion = 1;

#pragma pack(push, 1)
struct GalaxyTemplateHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t planetCount;
    uint32_t galaxyHash;  // FNV-1a 32-bit of stars.db
    uint32_t starsDbSize;
    uint32_t planetRecordsPkpSize;
    uint32_t planetScriptsPldSize;
    uint32_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(GalaxyTemplateHeader) == 28, "GalaxyTemplateHeader size check");

uint32_t ComputeFnv1a32(const uint8_t* data, size_t len);
bool ReadFileSharedW(const std::wstring& path, std::vector<uint8_t>& out);
bool WriteFileBytesW(const std::wstring& path, const void* data, size_t len);
void EnsureDirRecursiveW(const std::wstring& dir);
std::wstring GetSharedGalaxyCacheDirW();

bool PackGalaxyTemplateFromGameDir(const std::wstring& game0Dir,
                                   uint16_t planetCount,
                                   std::vector<uint8_t>& outBlob,
                                   uint32_t& outHash);

bool ParseGalaxyTemplateHeader(const uint8_t* blob, size_t size, GalaxyTemplateHeader& outHdr);

bool UnpackGalaxyTemplateToGameDir(const uint8_t* blob,
                                   size_t size,
                                   const std::wstring& game0Dir,
                                   uint32_t& outHash,
                                   uint16_t& outPlanetCount);

uint32_t ReadGalaxyMarkerHashW(const std::wstring& game0Dir);
bool WriteGalaxyMarkerHashW(const std::wstring& game0Dir, uint32_t hash);

}  // namespace spore_mp::net

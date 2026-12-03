#pragma once

#include "cell_stage_abi.h"

#include <cstdint>
#include <vector>

namespace spore_mp::game::assets {

void InitAssetCacheDir(const wchar_t* dllPath);
void ShutdownAssetCache();

bool HasResource(const ga::ResourceKey& key);
bool ReadResourceBytes(const ga::ResourceKey& key, std::vector<uint8_t>& outBytes);
bool InstallRemoteResource(const ga::ResourceKey& key, const uint8_t* data, uint32_t size);

}  // namespace spore_mp::game::assets

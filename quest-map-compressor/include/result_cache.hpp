#pragma once
#include "compressor.hpp"
#include <optional>
namespace qmc {
std::optional<nlohmann::json> cachedAudioResult(const fs::path& directory,const fs::path& audio,
    const Options&,std::atomic_bool& cancel);
void cacheAudioResult(const fs::path& directory,const fs::path& audio,const Options&,
    const nlohmann::json& result,std::atomic_bool& cancel,const std::string& fingerprint = {});
}

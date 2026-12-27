#pragma once
#include "compressor.hpp"
namespace UnityEngine { class GameObject; }
namespace qmc::quest {
bool installOpus();
nlohmann::json opusDiagnostics();
// Unity-only maintenance: retire destroyed clips and report decode failures.
void collectOpusClips();
#ifdef QMC_DEVICE_VALIDATION
void* loadValidationPreview(const fs::path& path);
void collectValidationOpusMemory();
#endif
void cancelOpusLoads();
void beginOpusTest(UnityEngine::GameObject* host, const fs::path& maps, const fs::path& cache,
                   int bitrate, Progress progress, std::function<void()> finished);
void stopOpusTest();
}

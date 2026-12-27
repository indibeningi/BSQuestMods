#pragma once
#include "progress.hpp"
#include <functional>

namespace BSML { class CustomListTableData; }
namespace HMUI { class CurvedTextMeshPro; }
namespace UnityEngine {
class GameObject;
class RectTransform;
class Transform;
namespace UI { class Button; }
}

namespace qmc::quest {
// The page shown while something runs: how far it is, the time left, every map
// still waiting and the only way to stop it. Unity main thread only.
class ProgressPanel {
public:
    void build(UnityEngine::Transform* parent, std::function<void()> stop);
    // `notice` says why nothing is moving, when nothing is.
    void show(const std::string& status, const std::string& notice, const BoardSnapshot& board);
    // The game restarted and destroyed the controls.
    void reset();
private:
    void confirmStop();
    HMUI::CurvedTextMeshPro* headline = nullptr;
    HMUI::CurvedTextMeshPro* detail = nullptr;
    HMUI::CurvedTextMeshPro* counters = nullptr;
    UnityEngine::GameObject* bar = nullptr;
    UnityEngine::RectTransform* fill = nullptr;
    UnityEngine::GameObject* listBody = nullptr;
    BSML::CustomListTableData* list = nullptr;
    UnityEngine::UI::Button* stopButton = nullptr;
    std::function<void()> stopAction;
    std::chrono::steady_clock::time_point armedUntil{};
    std::uint64_t shownRevision = 0;
};
}

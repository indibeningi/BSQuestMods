#include "quest_progress.hpp"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/BSML/Components/CustomListTableData.hpp"
#include "bsml/shared/Helpers/utilities.hpp"
#include "HMUI/CurvedTextMeshPro.hpp"
#include "HMUI/ImageView.hpp"
#include "HMUI/TableView.hpp"
#include "TMPro/TextAlignmentOptions.hpp"
#include "UnityEngine/Color.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/UI/Button.hpp"
#include "UnityEngine/UI/ContentSizeFitter.hpp"
#include "UnityEngine/UI/VerticalLayoutGroup.hpp"
#include "UnityEngine/UI/LayoutElement.hpp"
#include <cmath>
#include <cstdio>

namespace qmc::quest {
namespace {
// Rows beyond this are only counted: a library can hold thousands of maps.
constexpr std::size_t shownRows = 300;

void height(UnityEngine::GameObject* object, float value, float width) {
    auto* element = object->GetComponent<UnityEngine::UI::LayoutElement*>();
    if (!element) element = object->AddComponent<UnityEngine::UI::LayoutElement*>();
    element->set_minHeight(value); element->set_preferredHeight(value); element->set_flexibleHeight(0);
    element->set_minWidth(width); element->set_preferredWidth(width); element->set_flexibleWidth(0);
}
HMUI::CurvedTextMeshPro* line(UnityEngine::Transform* parent, float fontSize, float tall) {
    auto* text = BSML::Lite::CreateText(parent, "", TMPro::FontStyles::Normal, fontSize);
    text->set_alignment(TMPro::TextAlignmentOptions::Center);
    text->set_enableWordWrapping(false);
    text->set_overflowMode(TMPro::TextOverflowModes::Ellipsis);
    height(text->get_gameObject(), tall, 96);
    return text;
}
// A rectangle covering the given horizontal part of its parent.
void stretch(UnityEngine::RectTransform* rect, float to) {
    rect->set_anchorMin({0, 0}); rect->set_anchorMax({to, 1});
    rect->set_offsetMin({0, 0}); rect->set_offsetMax({0, 0});
}
std::string amount(std::int64_t bytes) {
    char text[32];
    const double mib = std::abs(static_cast<double>(bytes)) / (1024 * 1024);
    if (mib >= 1024) std::snprintf(text, sizeof(text), "%.2f GiB", mib / 1024);
    else std::snprintf(text, sizeof(text), "%.0f MiB", mib);
    return text;
}
std::string remaining(const std::optional<double>& seconds) {
    if (!seconds) return "estimating time...";
    const auto minutes = static_cast<long>(std::ceil(*seconds / 60));
    if (*seconds < 60) return "under 1 min left";
    if (minutes < 60) return "about " + std::to_string(minutes) + " min left";
    return "about " + std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min left";
}
std::string describe(const BoardItem& item) {
    switch (item.state) {
        case Work::pending: return "<color=#888888>Waiting</color>";
        case Work::downloading: return "<color=#FFB347>Downloading original...</color>";
        case Work::encoding: return "<color=#5BC8FF>Encoding...</color>";
        case Work::compressing: return "<color=#5BC8FF>Compressing map data...</color>";
        case Work::restoring: return "<color=#5BC8FF>Putting the original back...</color>";
        case Work::done: return "<color=#7CDB7C>Done</color>";
        case Work::kept: return "<color=#FFD75E>" + (item.detail.empty() ? std::string("Kept as it was: original not available") : item.detail) + "</color>";
        case Work::failed: return "<color=#FF7070>Failed" + (item.detail.empty() ? "" : ": " + item.detail) + "</color>";
    }
    return {};
}
// Song names are other people's text: they must not be read as rich text.
std::string plain(const std::string& name) { return "<noparse>" + name + "</noparse>"; }
}

void ProgressPanel::build(UnityEngine::Transform* parent, std::function<void()> stop) {
    stopAction = std::move(stop);
    headline = line(parent, 4.2f, 6);
    detail = line(parent, 2.8f, 4);

    auto* barRow = BSML::Lite::CreateHorizontalLayoutGroup(parent);
    bar = barRow->get_gameObject();
    height(bar, 1.6f, 84);
    auto* white = BSML::Utilities::ImageResources::GetWhitePixel();
    auto* track = BSML::Lite::CreateImage(bar->get_transform(), white);
    track->set_color({1, 1, 1, 0.15f});
    height(track->get_gameObject(), 1.6f, 84);
    auto* filled = BSML::Lite::CreateImage(track->get_transform(), white);
    filled->set_color({0.36f, 0.78f, 1, 1});
    fill = filled->get_rectTransform();
    stretch(fill, 0);

    counters = line(parent, 2.6f, 4);

    // A holder of our own, so hiding the list cannot hide anything else.
    auto* holder = BSML::Lite::CreateVerticalLayoutGroup(parent);
    listBody = holder->get_gameObject();
    listBody->GetComponent<UnityEngine::UI::ContentSizeFitter*>()->set_enabled(false);
    height(listBody, 46, 90);
    list = BSML::Lite::CreateScrollableList(holder->get_transform(), UnityEngine::Vector2{90, 46});
    list->cellSize = 7.5f;

    stopButton = BSML::Lite::CreateUIButton(parent, "Stop", [this] { confirmStop(); });
    height(stopButton->get_gameObject(), 8, 44);
    shownRevision = 0;
    armedUntil = {};
}

// Two presses, so that brushing the button does not stop a two-hour pass.
void ProgressPanel::confirmStop() {
    const auto now = std::chrono::steady_clock::now();
    if (now < armedUntil) {
        armedUntil = {};
        BSML::Lite::SetButtonText(stopButton, "Stop");
        stopAction();
        return;
    }
    armedUntil = now + std::chrono::seconds(4);
    BSML::Lite::SetButtonText(stopButton, "Press again to stop");
}

void ProgressPanel::show(const std::string& status, const std::string& notice, const BoardSnapshot& board) {
    if (!headline) return;
    if (armedUntil != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= armedUntil) {
        armedUntil = {};
        BSML::Lite::SetButtonText(stopButton, "Stop");
    }
    const bool known = board.active && board.total > 0;
    bar->SetActive(known);
    listBody->SetActive(known);
    counters->get_gameObject()->SetActive(known);
    if (!known) {
        // Restoring, analysing and the first check have no per-map list.
        auto text = status;
        for (auto& c : text) if (c == '\n') c = ' ';
        headline->set_text(notice.empty() ? "Working..." : notice);
        detail->set_text(text);
        return;
    }
    const auto percent = std::to_string(static_cast<int>(board.fraction * 100));
    headline->set_text(std::to_string(board.finished) + " of " + std::to_string(board.total) + "  -  " + percent + "%  -  " +
                       (notice.empty() ? remaining(board.etaSeconds) : std::string("paused")));
    if (!notice.empty()) detail->set_text("<color=#FFD75E>" + notice + "</color>");
    else if (board.current) {
        std::string step = board.current->state == Work::downloading ? "downloading" :
            board.current->state == Work::encoding ? "encoding " + std::to_string(static_cast<int>(board.current->fraction * 100)) + "%" :
            board.current->state == Work::restoring ? "restoring" : "compressing";
        if (board.running > 1) step += "  (and " + std::to_string(board.running - 1) + " more)";
        detail->set_text(plain(board.current->name) + " - " + step);
    } else detail->set_text("");
    stretch(fill, static_cast<float>(board.fraction));
    std::string summary = (board.savedBytes >= 0 ? "Freed " : "Used ") + amount(board.savedBytes);
    if (board.kept) summary += "  -  kept " + std::to_string(board.kept);
    if (board.failed) summary += "  -  <color=#FF7070>failed " + std::to_string(board.failed) + "</color>";
    counters->set_text(summary);

    if (board.revision == shownRevision) return;
    auto rows = ListW<BSML::CustomCellInfo*>::New();
    for (const auto& item : board.rows)
        rows->Add(BSML::CustomCellInfo::construct(plain(item.name), describe(item)));
    if (board.hiddenRows)
        rows->Add(BSML::CustomCellInfo::construct("+" + std::to_string(board.hiddenRows) + " more", ""));
    list->data = rows;
    if (shownRevision) list->tableView->ReloadDataKeepingPosition();
    else list->tableView->ReloadData();
    shownRevision = board.revision;
}

void ProgressPanel::reset() {
    headline = detail = counters = nullptr;
    bar = listBody = nullptr;
    fill = nullptr;
    list = nullptr;
    stopButton = nullptr;
    shownRevision = 0;
    armedUntil = {};
}
}

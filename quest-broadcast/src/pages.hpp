#pragma once
// Menu pages for what is adjusted in the middle of a stream.
namespace UnityEngine { class Transform; }

namespace broadcast::menu {

// Picture of what the audience will receive, 48 x 27, with its caption below.
void previewImage(UnityEngine::Transform* parent, float x, float y);
void cameraPage(UnityEngine::Transform* parent);
void chatPage(UnityEngine::Transform* parent);
void voicePage(UnityEngine::Transform* parent);
void requestPage(UnityEngine::Transform* parent);
void registerRequestTab(); // The same list, next to the song selection.
void showChatSample(bool shown);
void syncPlaces(); // A panel was moved by hand: let the sliders show it.
void refreshPages(); // About four times a second.
void forgetPages();

}

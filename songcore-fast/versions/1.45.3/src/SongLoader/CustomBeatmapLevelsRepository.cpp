#include "SongLoader/CustomBeatmapLevelsRepository.hpp"
#include "System/Collections/Generic/Dictionary_2.hpp"
#include "logging.hpp"
#include <mutex>

DEFINE_TYPE(SongCore::SongLoader, CustomBeatmapLevelsRepository);

namespace SongCore::SongLoader {
    static std::recursive_mutex repositoryMutex;
    std::vector<GlobalNamespace::BeatmapLevelPack*> CustomBeatmapLevelsRepository::CopyLevelPacks() const {
        std::lock_guard lock(repositoryMutex);
        return {_levelPacks.begin(), _levelPacks.end()};
    }
    void CustomBeatmapLevelsRepository::ctor() {
        INVOKE_CTOR();
        _levelPacks = ListW<GlobalNamespace::BeatmapLevelPack*>::New();
        _ctor(_levelPacks->i___System__Collections__Generic__IEnumerable_1_T_());
    }

    void CustomBeatmapLevelsRepository::AddLevelPack(GlobalNamespace::BeatmapLevelPack* pack) {
        std::lock_guard lock(repositoryMutex);
        if (!pack) return;
        auto itr = std::find_if(_levelPacks.begin(), _levelPacks.end(), [pack](auto x){ return x->packID == pack->packID; });
        if (itr == _levelPacks.end()) {
            _levelPacks->Add(pack);
        } else {
            WARNING("A pack with id {} was already added, not adding again!", pack->packID);
        }
    }

    void CustomBeatmapLevelsRepository::RemoveLevelPack(GlobalNamespace::BeatmapLevelPack* pack) {
        std::lock_guard lock(repositoryMutex);
        if (!pack) return;
        auto itr = std::find_if(_levelPacks.begin(), _levelPacks.end(), [pack](auto x){ return x->packID == pack->packID; });
        if (itr != _levelPacks.end()) {
            _levelPacks->Remove(*itr);
        } else {
            WARNING("A pack with id {} was not added, not removing!", pack->packID);
        }
    }

    void CustomBeatmapLevelsRepository::ClearLevelPacks() {
        std::lock_guard lock(repositoryMutex);
        _levelPacks.clear();
        _idToBeatmapLevelPack->Clear();
        _beatmapLevelIdToBeatmapLevelPackId->Clear();
        _idToBeatmapLevel->Clear();
    }

    void CustomBeatmapLevelsRepository::FixBackingDictionaries() {
        std::lock_guard lock(repositoryMutex);
        _beatmapLevelPacks = _levelPacks->ToArray();
        _idToBeatmapLevelPack->Clear();
        _beatmapLevelIdToBeatmapLevelPackId->Clear();
        _idToBeatmapLevel->Clear();

        // for every pack
        for (auto pack : _levelPacks) {
            if (!pack) continue;
            auto packID = pack->packID;
            _idToBeatmapLevelPack->TryAdd(packID, pack);

            // for every level
            auto levels = pack->_beatmapLevels;
            if (!levels) continue;
            for (auto level : levels) {
                if (!level) continue;
                auto levelID = level->levelID;

                _beatmapLevelIdToBeatmapLevelPackId->TryAdd(levelID, packID);
                _idToBeatmapLevel->TryAdd(levelID, level);
            }
        }
    }
}

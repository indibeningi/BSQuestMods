// libquest-warp-core.so: the network part, on its own so that the loader opens it with the libraries, before it runs
// any mod. Nothing a mod connects to can get ahead of it.
#include "warp_core.h"

namespace {
__attribute__((constructor)) void start() {
    qw_start("/sdcard/ModData/com.beatgames.beatsaber/Mods/quest-warp");
}
}

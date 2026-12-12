// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The services written so far, by the names the game asks the service manager for. */

#include "core/arm/recomp/os/os.h"

namespace Os {

const std::vector<Entry>& Services() {
    static const std::vector<Entry> services = {
        {"srv:", 64, MakeSrv},    {"ldr:ro", 2, MakeLdr},   {"fs:USER", 30, MakeFs},  {"gsp::Gpu", 4, MakeGsp},
        {"dsp::DSP", 4, MakeDsp}, {"hid:USER", 6, MakeHid}, {"hid:SPVR", 6, MakeHid}, {"APT:A", 5, MakeApt},
        {"APT:U", 5, MakeApt},    {"APT:S", 5, MakeApt},    {"cfg:u", 23, MakeCfg},   {"ndm:u", 4, MakeNdm},
        {"ptm:u", 4, MakePtm},    {"cecd:u", 4, MakeCecd},  {"frd:u", 8, MakeFrd},    {"mic:u", 1, MakeMic},
        {"boss:U", 4, MakeBoss},  {"y2r:u", 1, MakeY2r},    {"cam:u", 1, MakeCam},
        {"nfc:u", 1, MakeNfc},
    };
    return services;
}

} // namespace Os

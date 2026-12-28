#pragma once

#include <vector>

#ifndef BAMBU_DYNAMIC
#define BAMBU_DYNAMIC
#endif
#include "BambuTunnel.h"

struct StaticBambuLib : BambuLib {
    static StaticBambuLib &get(BambuLib * copy = nullptr);
    static int Fake_Bambu_Create(Bambu_Tunnel*, char const*) { return -2; }
    static void reset();
    static void release();
    static void forget(BambuLib * copy);
private:
    std::vector<BambuLib *> copies_;
};

#pragma once

#include "ll/api/mod/NativeMod.h"

namespace terra_reshape {

class Entry {

public:
    static Entry& getInstance();

    Entry() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load();

    bool enable();

    bool disable();

    bool unload();

private:
#ifdef LL_PLAT_S
    void enableResourcePack();
#endif
    ll::mod::NativeMod& mSelf;
};

} // namespace terra_reshape

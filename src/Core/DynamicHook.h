#pragma once

#include "ll/api/memory/Hook.h"
#include <string>
#include <string_view>

namespace terra_reshape::core {

class DynamicHook {
public:
    bool install(
        std::string_view    name,
        ll::memory::FuncPtr target,
        ll::memory::FuncPtr detour,
        ll::memory::FuncPtr* originalOut
    );

    void uninstall();

    [[nodiscard]] bool isInstalled() const noexcept { return mTarget != nullptr; }

private:
    ll::memory::FuncPtr mTarget = nullptr;
    ll::memory::FuncPtr mDetour = nullptr;
    std::string         mName;
};

} // namespace terra_reshape::core

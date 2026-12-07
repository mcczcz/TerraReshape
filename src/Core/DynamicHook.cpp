#include "Core/DynamicHook.h"

#include "mod/Global.h"

namespace terra_reshape::core {

bool DynamicHook::install(
    std::string_view     name,
    ll::memory::FuncPtr  target,
    ll::memory::FuncPtr  detour,
    ll::memory::FuncPtr* originalOut
) {
    if (isInstalled()) {
        return true;
    }

    int const status = ll::memory::hookEx(
        target,
        detour,
        originalOut,
        ll::memory::HookPriority::Normal,
        ll::memory::RegisterSaveOptions::SaveNone,
        true
    );
    if (status != 0) {
        logger.error("Failed to install hook '{}' at {:p} (status={}).", name, target, status);
        return false;
    }

    mTarget = target;
    mDetour = detour;
    mName   = name;
    logger.info("Installed hook '{}' at {:p}.", mName, mTarget);
    return true;
}

void DynamicHook::uninstall() {
    if (!isInstalled()) {
        return;
    }
    ll::memory::unhook(mTarget, mDetour, true);
    logger.debug("Uninstalled hook '{}'.", mName);
    mTarget = nullptr;
    mDetour = nullptr;
}

} // namespace terra_reshape::core

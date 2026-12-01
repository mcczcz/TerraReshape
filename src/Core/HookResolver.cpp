#include "Core/HookResolver.h"

#include "mod/Global.h"
#include <array>

namespace terra_reshape::core {

namespace {

constexpr std::string_view sourceLabel(ResolveSource src) noexcept {
    switch (src) {
    case ResolveSource::Vtable:
        return "vtable";
    case ResolveSource::Signature:
        return "signature";
    case ResolveSource::Direct:
        return "direct";
    default:
        return "none";
    }
}

} // namespace

ResolvedTarget resolveBySignature(signatures::TargetSpec const& spec) {
    ResolvedTarget result{};
    result.name = std::string(spec.name);
    if (spec.signature.empty()) {
        return result;
    }

    auto const parsed = ll::memory::Signature::parse(spec.signature);
    if (void* addr = parsed.view().resolve(true)) {
        result.address = addr;
        result.source  = ResolveSource::Signature;
    }
    return result;
}

ResolvedTarget resolveVtableOrSignature(void const* instance, signatures::TargetSpec const& spec) {
    ResolvedTarget result{};
    result.name = std::string(spec.name);

    if (instance != nullptr && spec.vtableSlot >= 0) {
        auto const* const* vtable = *reinterpret_cast<void const* const* const*>(instance);
        if (vtable != nullptr && vtable[spec.vtableSlot] != nullptr) {
            result.address = const_cast<void*>(vtable[spec.vtableSlot]);
            result.source  = ResolveSource::Vtable;
            return result;
        }
    }

    return resolveBySignature(spec);
}

bool DynamicHook::install(
    ResolvedTarget const&           target,
    ll::memory::FuncPtr             detour,
    ll::memory::FuncPtr*            originalOut,
    ll::memory::HookPriority        priority,
    ll::memory::RegisterSaveOptions saveOptions,
    bool                            suspendThreads
) {
    if (mInstalled) {
        return true;
    }
    if (!target.address || !detour || !originalOut) {
        logger.error("Hook target '{}' could not be resolved; feature disabled safely.", target.name);
        return false;
    }

    int const status = ll::memory::hookEx(target.address, detour, originalOut, priority, saveOptions, suspendThreads);
    if (status != 0) {
        logger.error(
            "Failed to install hook '{}' at {:p} (source={}, status={}).",
            target.name,
            target.address,
            sourceLabel(target.source),
            status
        );
        return false;
    }

    mTarget    = target.address;
    mDetour    = detour;
    mSource    = target.source;
    mName      = target.name;
    mInstalled = true;
    logger.info("Installed hook '{}' at {:p} (source={}).", mName, mTarget, sourceLabel(mSource));
    return true;
}

void DynamicHook::uninstall(bool suspendThreads) {
    if (!mInstalled) {
        return;
    }
    ll::memory::unhook(mTarget, mDetour, suspendThreads);
    logger.debug("Uninstalled hook '{}'.", mName);
    mTarget    = nullptr;
    mDetour    = nullptr;
    mSource    = ResolveSource::None;
    mInstalled = false;
}

void logSignatureDiagnostics() {
    constexpr std::array<signatures::TargetSpec const*, 8> kSpecs{
        &signatures::kOverworldAttenuateOffsetAndFactor,
        &signatures::kOverworldCreateNoiseCacheStatic,
        &signatures::kOverworldGenerateDensityCellsInternal,
        &signatures::kOverworldGetPreliminarySurfaceLevel,
        &signatures::kOverworldGenerateDensityCellsVirtual,
        &signatures::kOverworldPrepareHeights,
        &signatures::kNetherPrepareHeights,
        &signatures::kEndPrepareHeights,
    };

    size_t matched = 0;
    for (auto const* spec : kSpecs) {
        auto const res = resolveBySignature(*spec);
        if (res) {
            ++matched;
            logger.debug("[SigCheck] OK   {} -> {:p}", spec->name, res.address);
        } else {
            logger.warn(
                "[SigCheck] MISS {} (vtable fallback slot={})",
                spec->name,
                spec->vtableSlot
            );
        }
    }
    logger.info("Signature probe complete: {}/{} targets resolved.", matched, kSpecs.size());
}

} // namespace terra_reshape::core

#pragma once

#include "Core/Signatures.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/memory/Signature.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace terra_reshape::core {

enum class ResolveSource : uint8_t {
    None,
    Vtable,
    Signature,
    Direct,
};

struct ResolvedTarget {
    ll::memory::FuncPtr address = nullptr;
    ResolveSource       source  = ResolveSource::None;
    std::string         name;

    [[nodiscard]] explicit operator bool() const noexcept { return address != nullptr; }
};

// Resolve a function by signature string (wildcard '?' or '??' supported by ll::memory::Signature).
[[nodiscard]] ResolvedTarget resolveBySignature(signatures::TargetSpec const& spec);

// Resolve a virtual function from a live object's primary vtable slot, with optional signature fallback.
[[nodiscard]] ResolvedTarget
resolveVtableOrSignature(void const* instance, signatures::TargetSpec const& spec);

// Safe RAII-free dynamic hook handle with graceful degradation on failure.
class DynamicHook {
public:
    DynamicHook() = default;

    bool install(
        ResolvedTarget const&          target,
        ll::memory::FuncPtr            detour,
        ll::memory::FuncPtr*           originalOut,
        ll::memory::HookPriority       priority       = ll::memory::HookPriority::Normal,
        ll::memory::RegisterSaveOptions saveOptions   = ll::memory::RegisterSaveOptions::SaveNone,
        bool                           suspendThreads = true
    );

    void uninstall(bool suspendThreads = true);

    [[nodiscard]] bool                isInstalled() const noexcept { return mInstalled; }
    [[nodiscard]] ll::memory::FuncPtr targetAddress() const noexcept { return mTarget; }
    [[nodiscard]] std::string_view    targetName() const noexcept { return mName; }
    [[nodiscard]] ResolveSource       resolveSource() const noexcept { return mSource; }

private:
    ll::memory::FuncPtr mTarget    = nullptr;
    ll::memory::FuncPtr mDetour    = nullptr;
    ResolveSource       mSource    = ResolveSource::None;
    std::string         mName;
    bool                mInstalled = false;
};

// Probe all Phase-1 signatures at startup and log health status without crashing on mismatch.
void logSignatureDiagnostics();

} // namespace terra_reshape::core

#include <RED4ext/Api/ApiVersion.hpp>
#include <RED4ext/Api/v1/EMainReason.hpp>
#include <RED4ext/Api/v1/FileVer.hpp>
#include <RED4ext/Api/v1/Logger.hpp>
#include <RED4ext/Api/v1/PluginHandle.hpp>
#include <RED4ext/Api/v1/PluginInfo.hpp>
#include <RED4ext/Api/v1/Runtime.hpp>
#include <RED4ext/Api/v1/Sdk.hpp>
#include <RED4ext/Api/v1/SemVer.hpp>
#include <RED4ext/Api/v1/Version.hpp>
#include <RED4ext/Common.hpp>
#include <RED4ext/RTTISystem.hpp>
#include <RED4ext/RTTITypes.hpp>
#include <RED4ext/Scripting/Functions.hpp>
#include <RED4ext/Scripting/IScriptable.hpp>
#include <RED4ext/Scripting/Stack.hpp>
#include <RED4ext/Scripting/Utils.hpp>
#include <RED4ext/Handle.hpp>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <Windows.h>

// FOVCONTROL_VERSION_* come from the project version in CMakeLists.txt.
#ifndef FOVCONTROL_VERSION_STR
#error "FOVCONTROL_VERSION_STR is not defined, build through CMake"
#endif

// Native class that exposes the FOV lock, ForceFOV and the FOV conversion to REDscript.
struct FovControl : RED4ext::IScriptable
{
    /// Returns the RTTI type for FovControl.
    RED4ext::CClass *GetNativeType();
};

static RED4ext::TTypedClass<FovControl> s_type("FovControl");

RED4ext::CClass *FovControl::GetNativeType()
{
    return &s_type;
}

// RED4ext services used by the plugin (logger and hooking).
const RED4ext::v1::Sdk *g_sdk = nullptr;
RED4ext::v1::PluginHandle g_handle = nullptr;

namespace
{
    using namespace RED4ext;

    struct FovPair
    {
        float internalFov;
        float displayFov;
    };

    // The engine runs this once per frame for each camera component. It blends SetFOV (+0x2C0),
    // the camera update (+0x2BC), weights and the transition timer into the effective FOV at
    // +0x410. It then copies that value to the render data at [+0x360]+0x40 and sets the
    // dirty flag +0x40A. Every FOV source ends up here, and nothing else writes those fields.
    // rcx holds the camera component. The wildcards cover a RIP-relative constant and a short
    // jump distance, both of which can move between game builds.
    constexpr const char *kFovResolvePattern =
        "F3 0F 10 81 B8 02 00 00 "  // movss xmm0, [rcx+0x2B8]   weight of the camera update
        "F3 0F 10 91 C0 02 00 00 "  // movss xmm2, [rcx+0x2C0]   SetFOV input
        "F3 0F 10 1D ? ? ? ? "      // movss xmm3, [rip+?]       constant, presumably 1.0
        "F3 0F 10 89 B4 02 00 00 "  // movss xmm1, [rcx+0x2B4]   second weight
        "0F 28 E3 "                 // movaps xmm4, xmm3
        "F3 0F 5C E0 "              // subss xmm4, xmm0          1 - weight
        "F3 0F 59 81 BC 02 00 00 "  // mulss xmm0, [rcx+0x2BC]   weight * camera update input
        "F3 0F 59 E2 "              // mulss xmm4, xmm2          (1 - weight) * SetFOV input
        "F3 0F 58 E0 "              // addss xmm4, xmm0          blend of both inputs
        "0F 28 C3 "                 // movaps xmm0, xmm3
        "F3 0F 5C C1 "              // subss xmm0, xmm1          1 - second weight
        "F3 0F 59 E1 "              // mulss xmm4, xmm1          blend * second weight
        "F3 0F 59 C2 "              // mulss xmm0, xmm2          (1 - second weight) * SetFOV input
        "F3 0F 10 91 24 04 00 00 "  // movss xmm2, [rcx+0x424]   transition timer
        "F3 0F 58 E0 "              // addss xmm4, xmm0          resolved FOV
        "0F 57 C0 "                 // xorps xmm0, xmm0
        "0F 2F D0 "                 // comiss xmm2, xmm0
        "77 ? "                     // ja ?                      transition still running
        "0F 28 DC "                 // movaps xmm3, xmm4
        "F3 0F 11 99 10 04 00 00 "  // movss [rcx+0x410], xmm3   effective FOV
        "48 8B 91 60 03 00 00";     // mov rdx, [rcx+0x360]      render data

    constexpr size_t kEffectiveFovOffset = 0x410;
    constexpr size_t kRenderDataOffset = 0x360;
    constexpr size_t kRenderFovOffset = 0x40;
    constexpr size_t kRenderDirtyOffset = 0x40A;

    using FovResolve_t = void (*)(void *);
    FovResolve_t g_fovResolveOriginal = nullptr;
    bool g_hooked = false;

    std::atomic<bool> g_locked = false;

    // Frozen FOV per camera component. Captured on the first
    // resolve after the lock turns on, cleared when it turns off.
    struct FrozenFov
    {
        void *component;
        float fov;
    };

    constexpr size_t kMaxFrozen = 8;
    FrozenFov g_frozen[kMaxFrozen] = {};
    size_t g_frozenCount = 0;
    std::atomic_flag g_frozenLock = ATOMIC_FLAG_INIT;

    // Last FOV the game passed to the setter per player camera while locked. Uses g_frozenLock and
    // is cleared together with g_frozen. ForceFov sets t_forcing so its own setter call is skipped.
    FrozenFov g_requested[kMaxFrozen] = {};
    size_t g_requestedCount = 0;
    thread_local bool t_forcing = false;

    // When false, Lock/Unlock/Toggle refuse to change the lock state.
    bool g_patchEnabled = true;

    // IDs of all mods that currently hold the lock. Calls without an ID use kDefaultOwner. g_locked
    // mirrors "not empty", so the per-frame FOV resolve does not need to take the owner lock.
    constexpr const char *kDefaultOwner = "Default";
    std::vector<std::string> g_owners;
    std::atomic_flag g_ownerLock = ATOMIC_FLAG_INIT;

    /// Holds g_ownerLock for the lifetime of the object.
    struct OwnerGuard
    {
        OwnerGuard()
        {
            while (g_ownerLock.test_and_set(std::memory_order_acquire))
                YieldProcessor();
        }

        ~OwnerGuard()
        {
            g_ownerLock.clear(std::memory_order_release);
        }
    };

    /// Turn a script owner ID into the internal key.
    /// \param id ID passed from REDscript, may be empty when the optional parameter was omitted.
    /// \return The ID itself, or kDefaultOwner if it is empty.
    std::string NormalizeId(const CString &id)
    {
        return id.Length() ? std::string(id.c_str(), id.Length()) : std::string(kDefaultOwner);
    }

    /// Check whether an owner currently holds the lock. The caller must hold g_ownerLock.
    /// \param id Normalized owner ID.
    /// \return true if the ID is in the owner list.
    bool HasOwner(const std::string &id)
    {
        for (const auto &owner : g_owners)
        {
            if (owner == id)
                return true;
        }
        return false;
    }

    // FOV mapping table (monotonic).
    constexpr FovPair fovTable[] = {
        {0.33750209f, 0.0f},
        {3.15171504f, 5.0f},
        {5.97414541f, 10.0f},
        {8.81220150f, 15.0f},
        {11.67340946f, 20.0f},
        {14.56548882f, 25.0f},
        {17.49640465f, 30.0f},
        {20.47442627f, 35.0f},
        {23.50821114f, 40.0f},
        {26.60686302f, 45.0f},
        {29.77999878f, 50.0f},
        {33.03782654f, 55.0f},
        {36.39122391f, 60.0f},
        {39.85181808f, 65.0f},
        {43.43202972f, 70.0f},
        {47.14517975f, 75.0f},
        {51.00551605f, 80.0f},
        {55.02826691f, 85.0f},
        {59.22966766f, 90.0f},
        {63.62687683f, 95.0f},
        {68.23798370f, 100.0f},
        {69.00000000f, 101.0f}, // TPP driving default
        {73.08179474f, 105.0f},
        {78.17757416f, 110.0f},
        {83.54468536f, 115.0f},
        {89.20195007f, 120.0f},
        {95.16699982f, 125.0f},
        {101.45520020f, 130.0f},
        {108.07840730f, 135.0f},
        {115.04350280f, 140.0f},
        {122.35076900f, 145.0f},
        {129.99212650f, 150.0f},
        {137.94955440f, 155.0f},
        {146.19392390f, 160.0f},
        {154.68443290f, 165.0f},
        {163.36904910f, 170.0f},
        {172.18605040f, 175.0f}};

    // The valid internal range is the table's range. Above
    // its last entry the engine no longer renders cleanly.
    constexpr float kMinFov = fovTable[0].internalFov;
    constexpr float kMaxFov = fovTable[sizeof(fovTable) / sizeof(fovTable[0]) - 1].internalFov;

    // Virtual FOV setter of camera components, reached by script SetFOV and
    // the engine's camera update. It is only called through the vtable, so
    // a plain C++ detour with the standard calling convention is safe here.
    // rcx holds the camera component and xmm1 the new FOV.
    constexpr const char *kSetFovPattern =
        "8B 81 10 04 00 00 "        // mov eax, [rcx+0x410]      read effective FOV
        "89 81 1C 04 00 00 "        // mov [rcx+0x41C], eax      keep it as previous FOV
        "8B 81 20 04 00 00 "        // mov eax, [rcx+0x420]      read blend timer
        "89 81 24 04 00 00 "        // mov [rcx+0x424], eax      keep it as well
        "F3 0F 11 89 C0 02 00 00 "  // movss [rcx+0x2C0], xmm1   SetFOV input
        "F3 0F 11 89 28 01 00 00 "  // movss [rcx+0x128], xmm1   FOV field
        "C3";                       // ret

    using SetFovSetter_t = void (*)(void *, float);
    SetFovSetter_t g_setFovOriginal = nullptr;
    bool g_setFovHooked = false;

    /// Locate the .text section of the main module.
    /// \param base Start address of .text on success.
    /// \param size Size of .text on success.
    /// \return true if found, false otherwise.
    bool GetTextSection(uint8_t *&base, size_t &size)
    {
        auto *module = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
        if (!module)
            return false;

        auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(module);
        auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(module + dos->e_lfanew);
        auto *sec = IMAGE_FIRST_SECTION(nt);

        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
        {
            if (std::memcmp(sec->Name, ".text", 5) == 0)
            {
                base = module + sec->VirtualAddress;
                size = sec->Misc.VirtualSize;
                return true;
            }
        }

        return false;
    }

    /// Scan the .text section for a byte pattern written as hex tokens, where "?" matches any byte.
    /// \param pattern Pattern string, e.g. "48 8B ? 89".
    /// \param count Number of matches found (scan continues after the first).
    /// \return Address of the first match, or nullptr if not found.
    uint8_t *FindPattern(const char *pattern, size_t &count)
    {
        count = 0;

        uint8_t bytes[256];
        bool mask[256];
        size_t len = 0;

        for (const char *p = pattern; *p && len < sizeof(bytes);)
        {
            if (*p == ' ')
            {
                ++p;
                continue;
            }

            if (*p == '?')
            {
                bytes[len] = 0;
                mask[len++] = false;
                ++p;
                continue;
            }

            bytes[len] = static_cast<uint8_t>(std::strtoul(p, nullptr, 16));
            mask[len++] = true;
            p += 2;
        }

        uint8_t *base = nullptr;
        size_t size = 0;
        if (!len || !GetTextSection(base, size) || size < len)
            return nullptr;

        uint8_t *first = nullptr;
        const auto *end = base + size - len;
        for (auto *cur = base; cur <= end; ++cur)
        {
            size_t i = 0;
            while (i < len && (!mask[i] || cur[i] == bytes[i]))
                ++i;

            if (i == len)
            {
                if (!first)
                    first = cur;
                ++count;
            }
        }

        return first;
    }

    CClass *g_fppCameraClass = nullptr;
    CClass *g_tppCameraClass = nullptr;

    /// Check whether a camera component belongs to the player, either the FPP camera
    /// or the vehicle TPP camera. The RTTI classes are looked up on the first call.
    /// \param component Camera component to check.
    /// \return true for player cameras, false for all other cameras.
    bool IsPlayerCamera(void *component)
    {
        if (!g_fppCameraClass && !g_tppCameraClass)
        {
            auto *rtti = CRTTISystem::Get();
            g_fppCameraClass = rtti->GetClass("gameFPPCameraComponent");
            g_tppCameraClass = rtti->GetClass("vehicleTPPCameraComponent");
        }

        auto *type = static_cast<IScriptable *>(component)->GetType();
        return (g_fppCameraClass && type->IsA(g_fppCameraClass)) || (g_tppCameraClass && type->IsA(g_tppCameraClass));
    }

    CClass *g_baseCameraClass = nullptr;

    /// Check whether a script object is a camera component of any kind.
    /// \param obj Object passed from REDscript, may be null.
    /// \return true if obj is an entBaseCameraComponent.
    bool IsCameraComponent(IScriptable *obj)
    {
        if (!g_baseCameraClass)
            g_baseCameraClass = CRTTISystem::Get()->GetClass("entBaseCameraComponent");

        return obj && g_baseCameraClass && obj->GetType()->IsA(g_baseCameraClass);
    }

    /// Get the frozen FOV of a camera component. On the first call after the lock
    /// turns on, the current effective FOV is captured and becomes the frozen value.
    /// \param component Player camera component.
    /// \return The frozen internal FOV.
    float GetFrozenFov(void *component)
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        float fov = *reinterpret_cast<float *>(static_cast<uint8_t *>(component) + kEffectiveFovOffset);
        bool found = false;
        for (size_t i = 0; i < g_frozenCount; ++i)
        {
            if (g_frozen[i].component == component)
            {
                fov = g_frozen[i].fov;
                found = true;
                break;
            }
        }

        if (!found && g_frozenCount < kMaxFrozen)
            g_frozen[g_frozenCount++] = {component, fov};

        g_frozenLock.clear(std::memory_order_release);
        return fov;
    }

    /// Forget all frozen and requested FOV values, so the next lock starts fresh.
    void ClearFrozenFov()
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();
        g_frozenCount = 0;
        g_requestedCount = 0;
        g_frozenLock.clear(std::memory_order_release);
    }

    /// Store a FOV for a camera component in one of the per-camera tables, guarded by g_frozenLock.
    /// \param table g_frozen or g_requested.
    /// \param count Number of used entries in that table.
    /// \param component Camera component the value belongs to.
    /// \param fov Internal FOV to store.
    /// \return true if stored, false if the table is full.
    bool StoreFov(FrozenFov *table, size_t &count, void *component, float fov)
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        bool stored = false;
        for (size_t i = 0; i < count; ++i)
        {
            if (table[i].component == component)
            {
                table[i].fov = fov;
                stored = true;
                break;
            }
        }

        if (!stored && count < kMaxFrozen)
        {
            table[count++] = {component, fov};
            stored = true;
        }

        g_frozenLock.clear(std::memory_order_release);
        return stored;
    }

    /// Detour for the engine's virtual FOV setter that clamps the value to the supported range. The
    /// engine accepts any value here, even 600, which breaks rendering. NaN ends up at the lower bound.
    /// While locked, the clamped value of a player camera is kept for GetRequestedFov.
    /// \param component Camera component the setter was called on.
    /// \param fov Requested internal FOV.
    void SetFovDetour(void *component, float fov)
    {
        if (!(fov >= kMinFov))
            fov = kMinFov;
        else if (fov > kMaxFov)
            fov = kMaxFov;

        if (!t_forcing && g_locked.load(std::memory_order_relaxed) && component && IsPlayerCamera(component))
            StoreFov(g_requested, g_requestedCount, component, fov);

        g_setFovOriginal(component, fov);
    }

    /// Get the last FOV the game tried to set on a player camera while the lock blocked it.
    /// \param cam Camera component.
    /// \return The clamped internal FOV, or -1 if unlocked, if nothing tried to set the FOV since the
    ///         lock was taken or if cam is not a player camera.
    float GetRequestedFov(IScriptable *cam)
    {
        if (!g_locked || !cam)
            return -1.0f;

        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        float fov = -1.0f;
        for (size_t i = 0; i < g_requestedCount; ++i)
        {
            if (g_requested[i].component == cam)
            {
                fov = g_requested[i].fov;
                break;
            }
        }

        g_frozenLock.clear(std::memory_order_release);
        return fov;
    }

    /// Called through the register-preserving thunk in place of the engine's
    /// FOV resolve. While locked, the engine's value is never computed or
    /// stored. The frozen value is written the same way the original tail does.
    /// \param component Camera component whose FOV is resolved this frame.
    extern "C" void FovResolveDetour(void *component)
    {
        if (!g_locked.load(std::memory_order_relaxed) || !component || !IsPlayerCamera(component))
        {
            g_fovResolveOriginal(component);
            return;
        }

        auto *base = static_cast<uint8_t *>(component);
        const float fov = GetFrozenFov(component);
        *reinterpret_cast<float *>(base + kEffectiveFovOffset) = fov;

        auto *render = *reinterpret_cast<uint8_t **>(base + kRenderDataOffset);
        if (render && *reinterpret_cast<float *>(render + kRenderFovOffset) != fov)
        {
            *reinterpret_cast<float *>(render + kRenderFovOffset) = fov;
            base[kRenderDirtyOffset] = 1;
        }
    }

    /// Build the small machine code stub that sits between the hook and FovResolveDetour. The caller of
    /// the FOV resolve keeps using rcx afterwards without reloading it (whole-program optimization). The
    /// original also leaves r8-r11 and xmm5 untouched, so the C++ detour must not clobber any of them.
    /// \return Executable stub, or nullptr if the memory could not be allocated or protected.
    void *CreateResolveThunk()
    {
        uint8_t code[] = {
            0x51,                                     // push rcx
            0x41, 0x50,                               // push r8
            0x41, 0x51,                               // push r9
            0x41, 0x52,                               // push r10
            0x41, 0x53,                               // push r11
            0x48, 0x83, 0xEC, 0x30,                   // sub rsp, 0x30
            0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x20,       // movdqu [rsp+0x20], xmm5
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,       // mov rax, FovResolveDetour
            0xFF, 0xD0,                               // call rax
            0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x20,       // movdqu xmm5, [rsp+0x20]
            0x48, 0x83, 0xC4, 0x30,                   // add rsp, 0x30
            0x41, 0x5B,                               // pop r11
            0x41, 0x5A,                               // pop r10
            0x41, 0x59,                               // pop r9
            0x41, 0x58,                               // pop r8
            0x59,                                     // pop rcx
            0xC3};                                    // ret

        const auto target = reinterpret_cast<uintptr_t>(&FovResolveDetour);
        std::memcpy(code + 21, &target, sizeof(target));

        void *mem = VirtualAlloc(nullptr, sizeof(code), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem)
            return nullptr;

        std::memcpy(mem, code, sizeof(code));
        DWORD oldProtect = 0;
        if (!VirtualProtect(mem, sizeof(code), PAGE_EXECUTE_READ, &oldProtect))
        {
            VirtualFree(mem, 0, MEM_RELEASE);
            return nullptr;
        }

        FlushInstructionCache(GetCurrentProcess(), mem, sizeof(code));
        return mem;
    }

    /// Append a line to FovControl.log next to the DLL. The hook status
    /// goes there because RED4ext drops it at its default "critical" level.
    /// \param msg Message text, written with a timestamp.
    void WriteLogFile(const char *msg)
    {
        static wchar_t path[MAX_PATH] = {};
        if (!path[0])
        {
            HMODULE self = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(&WriteLogFile), &self))
                return;

            const DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
            wchar_t *slash = len ? std::wcsrchr(path, L'\\') : nullptr;
            if (!slash || static_cast<size_t>(slash - path) + 15 >= MAX_PATH)
            {
                path[0] = 0;
                return;
            }
            wcscpy_s(slash + 1, MAX_PATH - static_cast<size_t>(slash + 1 - path), L"FovControl.log");
        }

        FILE *f = nullptr;
        if (_wfopen_s(&f, path, L"a") != 0 || !f)
            return;

        SYSTEMTIME t;
        GetLocalTime(&t);
        std::fprintf(f, "[%04u-%02u-%02u %02u:%02u:%02u] %s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, msg);
        std::fclose(f);
    }

    /// Format a message and append it to FovControl.log. Errors also go to the RED4ext logger.
    /// \param error Whether the message reports a failure.
    /// \param format printf-style format string, followed by its arguments.
    void Log(bool error, const char *format, ...)
    {
        char msg[256];
        va_list args;
        va_start(args, format);
        std::vsnprintf(msg, sizeof(msg), format, args);
        va_end(args);

        WriteLogFile(msg);
        if (error && g_sdk && g_sdk->logger)
            g_sdk->logger->Error(g_handle, msg);
    }

    /// Everything needed to locate and attach one hook, plus the names used in its log line.
    struct HookSpec
    {
        const char *name;
        const char *feature;
        const char *pattern;
        void *detour;
        void **original;
    };

    /// Locate the hook target by its pattern and attach the detour. The outcome is logged either way.
    /// \param hook Hook to install. The pattern must match exactly once.
    /// \return true if the hook is attached, false otherwise.
    bool AttachHook(const HookSpec &hook)
    {
        size_t count = 0;
        uint8_t *target = FindPattern(hook.pattern, count);
        if (!target || count != 1)
        {
            Log(true, "%s pattern matched %zu times, %s disabled", hook.name, count, hook.feature);
            return false;
        }

        if (!hook.detour)
        {
            Log(true, "%s detour could not be created, %s disabled", hook.name, hook.feature);
            return false;
        }

        if (!g_sdk || !g_sdk->hooking || !g_sdk->hooking->Attach(g_handle, target, hook.detour, hook.original))
        {
            Log(true, "%s hook could not be attached, %s disabled", hook.name, hook.feature);
            return false;
        }

        const auto base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
        Log(false, "%s hooked at exe+0x%llx", hook.name, static_cast<unsigned long long>(target - base));
        return true;
    }

    /// Hook the FOV resolve and the FOV setter. Each hook is independent, so a failure only
    /// disables the affected feature.
    void InstallHook()
    {
        g_hooked = AttachHook({"FOV resolve",
                               "FOV lock",
                               kFovResolvePattern,
                               CreateResolveThunk(),
                               reinterpret_cast<void **>(&g_fovResolveOriginal)});

        g_setFovHooked = AttachHook({"FOV setter",
                                     "SetFOV range clamp",
                                     kSetFovPattern,
                                     reinterpret_cast<void *>(&SetFovDetour),
                                     reinterpret_cast<void **>(&g_setFovOriginal)});
    }

    /// Return whether Lock/Unlock/Toggle may change the lock state.
    bool IsPatchingAllowed()
    {
        return g_patchEnabled && g_hooked;
    }

    /// Prevent any future Lock/Unlock/Toggle from changing the lock state.
    bool PreventPatching()
    {
        g_patchEnabled = false;
        return true;
    }

    /// Allow Lock/Unlock/Toggle to change the lock state again.
    bool ReleasePatching()
    {
        g_patchEnabled = true;
        return true;
    }

    /// Return whether any mod currently holds the lock.
    bool IsLocked()
    {
        return g_hooked && g_locked;
    }

    /// Add or remove one owner of the lock. The lock is active while at least one owner remains.
    /// \return true if the owner's state matches the request afterwards.
    bool SetLocked(bool enable, const std::string &id)
    {
        if (!g_hooked)
            return false;

        OwnerGuard guard;
        if (HasOwner(id) == enable)
            return true;

        if (!g_patchEnabled)
            return false;

        const bool wasLocked = !g_owners.empty();
        if (enable)
        {
            g_owners.push_back(id);
        }
        else
        {
            for (auto it = g_owners.begin(); it != g_owners.end(); ++it)
            {
                if (*it == id)
                {
                    g_owners.erase(it);
                    break;
                }
            }
        }

        const bool isLocked = !g_owners.empty();
        if (wasLocked != isLocked)
        {
            ClearFrozenFov();
            g_locked = isLocked;
        }

        return true;
    }

    /// Add an owner to the lock.
    /// \param id Normalized owner ID.
    /// \return true if the owner holds the lock afterwards.
    bool Lock(const std::string &id)
    {
        return SetLocked(true, id);
    }

    /// Remove an owner from the lock. The lock stays active while other owners remain.
    /// \param id Normalized owner ID.
    /// \return true if the owner no longer holds the lock afterwards.
    bool Unlock(const std::string &id)
    {
        return SetLocked(false, id);
    }

    /// Add the owner if it does not hold the lock yet, remove it otherwise.
    /// \param id Normalized owner ID.
    /// \return true if the change was applied.
    bool Toggle(const std::string &id)
    {
        if (!g_hooked)
            return false;

        bool owned;
        {
            OwnerGuard guard;
            owned = HasOwner(id);
        }
        return SetLocked(!owned, id);
    }

    /// Check whether ForceFOV may apply for an owner. It may when
    /// nobody holds the lock, or when the owner is the only one.
    /// \param id Normalized owner ID of the caller.
    /// \return true if ForceFOV may apply.
    bool MayForce(const std::string &id)
    {
        OwnerGuard guard;
        return g_owners.empty() || (g_owners.size() == 1 && g_owners.front() == id);
    }

    constexpr size_t kSetFovVtableOffset = 0x2C0; // entBaseCameraComponent virtual FOV setter, also used by script SetFOV

    /// Call the engine's virtual FOV setter of a camera component, the same path script SetFOV takes.
    /// \param cam Camera component.
    /// \param fov Internal FOV.
    void CallSetter(IScriptable *cam, float fov)
    {
        using SetFov_t = void (*)(void *, float);
        auto *vtable = *reinterpret_cast<uint8_t **>(cam);
        auto setFov = *reinterpret_cast<SetFov_t *>(vtable + kSetFovVtableOffset);
        setFov(cam, fov);
    }

    /// Apply a FOV immediately, also while locked and inside scenes. While locked, the frozen value
    /// of a player camera is replaced, so the lock stays active at the new FOV. The value is also
    /// passed to the engine's setter, so it remains in effect after unlocking outside of scenes. It
    /// is rejected while another mod holds the lock, or while several mods hold it at the same time.
    /// \return false if rejected, if the hook is inactive,
    ///         if cam is not a camera component or if fov is out of range.
    bool ForceFov(IScriptable *cam, float fov, const std::string &id)
    {
        if (!g_hooked || !(fov >= kMinFov && fov <= kMaxFov) || !IsCameraComponent(cam) || !MayForce(id))
            return false;

        t_forcing = true;
        CallSetter(cam, fov);
        t_forcing = false;

        if (!g_locked || !IsPlayerCamera(cam))
            return true;

        return StoreFov(g_frozen, g_frozenCount, cam, fov);
    }

    /// Convert between internal and display FOV using piecewise linear interpolation.
    /// \param x Input FOV value.
    /// \param inverse Converts display to internal if true, internal to display otherwise.
    /// \return Converted FOV value.
    float ConvertFormat(float x, bool inverse)
    {
        constexpr size_t n = sizeof(fovTable) / sizeof(fovTable[0]);
        if (n == 0)
            return x;

        // Select source axis (X) depending on direction
        const auto getX = [&](const FovPair &p) -> float
        {
            return inverse ? p.displayFov : p.internalFov;
        };

        // Select target axis (Y) depending on direction
        const auto getY = [&](const FovPair &p) -> float
        {
            return inverse ? p.internalFov : p.displayFov;
        };

        // Snap to table entry if input matches within tolerance.
        constexpr float kSnapEps = 0.001f;
        for (size_t i = 0; i < n; ++i)
        {
            const float d = getX(fovTable[i]) - x;
            if (d >= -kSnapEps && d <= kSnapEps)
                return getY(fovTable[i]);
        }

        // Outside the table range, snap to the nearest edge
        const float xMin = getX(fovTable[0]);
        const float xMax = getX(fovTable[n - 1]);

        if (x <= xMin)
            return getY(fovTable[0]);
        if (x >= xMax)
            return getY(fovTable[n - 1]);

        // Find the segment [lo, hi] where x lies and interpolate
        for (size_t i = 1; i < n; ++i)
        {
            const auto &lo = fovTable[i - 1];
            const auto &hi = fovTable[i];

            const float xLo = getX(lo);
            const float xHi = getX(hi);

            if (x <= xHi)
            {
                const float t = (x - xLo) / (xHi - xLo); // normalized position in segment
                const float yLo = getY(lo);
                const float yHi = getY(hi);
                return yLo + t * (yHi - yLo); // linear interpolation on Y
            }
        }

        // Not reached for a monotonic table because of the clamping above
        return getY(fovTable[n - 1]);
    }

    /// Convert an internal FOV to display units and keep -1 as "no value".
    /// \param fov Internal FOV or -1.
    /// \return Display FOV or -1.
    float ToDisplay(float fov)
    {
        return fov < 0.0f ? fov : ConvertFormat(fov, false);
    }

    /// Get the FOV the lock holds for a player camera. Right after Lock(), no frame has captured it yet,
    /// so the current effective FOV is returned, which is exactly the value the next frame freezes.
    /// \param cam Camera component.
    /// \return The locked internal FOV, or -1 if unlocked or if cam is not a player camera.
    float GetLockedFov(IScriptable *cam)
    {
        if (!g_locked || !IsCameraComponent(cam) || !IsPlayerCamera(cam))
            return -1.0f;

        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        float fov = *reinterpret_cast<float *>(reinterpret_cast<uint8_t *>(cam) + kEffectiveFovOffset);
        for (size_t i = 0; i < g_frozenCount; ++i)
        {
            if (g_frozen[i].component == cam)
            {
                fov = g_frozen[i].fov;
                break;
            }
        }

        g_frozenLock.clear(std::memory_order_release);
        return fov;
    }

    /// Display variant of GetLockedFov.
    float GetLockedDisplayFov(IScriptable *cam)
    {
        return ToDisplay(GetLockedFov(cam));
    }

    /// Display variant of GetRequestedFov.
    float GetRequestedDisplayFov(IScriptable *cam)
    {
        return ToDisplay(GetRequestedFov(cam));
    }

    /// Get the effective FOV of a camera component in display units, as shown in the Graphics settings.
    /// \param cam Camera component.
    /// \return The display FOV, or -1 if cam is not a camera component.
    float GetDisplayFov(IScriptable *cam)
    {
        if (!IsCameraComponent(cam))
            return -1.0f;

        return ConvertFormat(*reinterpret_cast<float *>(reinterpret_cast<uint8_t *>(cam) + kEffectiveFovOffset), false);
    }

    /// Set a display FOV through the engine's regular setter, the same as SetFOV() in display units.
    /// While locked it is not shown and is reported by GetRequestedFov instead.
    /// \param cam Camera component.
    /// \param displayFov FOV as shown in the Graphics settings, clamped to the supported range.
    /// \return false if cam is not a camera component or displayFov is NaN.
    bool SetDisplayFov(IScriptable *cam, float displayFov)
    {
        if (displayFov != displayFov || !IsCameraComponent(cam))
            return false;

        CallSetter(cam, ConvertFormat(displayFov, true));
        return true;
    }

    /// Display variant of ForceFov. NaN is rejected, other values are clamped to the supported range.
    bool ForceDisplayFov(IScriptable *cam, float displayFov, const std::string &id)
    {
        if (displayFov != displayFov)
            return false;

        return ForceFov(cam, ConvertFormat(displayFov, true), id);
    }

    /// Generic REDscript wrapper for static Bool() functions without parameters.
    /// \param ctx Script context (unused).
    /// \param frame Current call frame, advanced by one instruction.
    /// \param out Destination for the bool result.
    /// \param a4 Unused ABI parameter.
    template <bool (*Fn)()>
    void RS_BoolNoArgs(IScriptable *, CStackFrame *frame, bool *out, int64_t)
    {
        frame->code++;
        if (out)
            *out = Fn();
    }

    /// REDscript wrapper for `Bool ForceFOV(ref<IScriptable> cam, Float fov, opt id: String)` and its
    /// display variant.
    template <bool (*Fn)(IScriptable *, float, const std::string &)>
    void RS_ForceFov(IScriptable *, CStackFrame *frame, bool *out, int64_t)
    {
        Handle<IScriptable> cam;
        float fov = 0.0f;
        CString id;
        GetParameter(frame, &cam);
        GetParameter(frame, &fov);
        GetParameter(frame, &id);
        frame->code++;

        const bool ok = Fn(cam.GetPtr(), fov, NormalizeId(id));
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for `Bool SetDisplayFOV(ref<IScriptable> cam, Float displayFov)`.
    void RS_SetDisplayFov(IScriptable *, CStackFrame *frame, bool *out, int64_t)
    {
        Handle<IScriptable> cam;
        float fov = 0.0f;
        GetParameter(frame, &cam);
        GetParameter(frame, &fov);
        frame->code++;

        const bool ok = SetDisplayFov(cam.GetPtr(), fov);
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for `Float Name(ref<IScriptable> cam)` getters.
    template <float (*Fn)(IScriptable *)>
    void RS_FloatCam(IScriptable *, CStackFrame *frame, float *out, int64_t)
    {
        Handle<IScriptable> cam;
        GetParameter(frame, &cam);
        frame->code++;

        const float fov = Fn(cam.GetPtr());
        if (out)
            *out = fov;
    }

    /// REDscript wrapper for lock functions that take an optional owner ID.
    template <bool (*Fn)(const std::string &)>
    void RS_BoolOwner(IScriptable *, CStackFrame *frame, bool *out, int64_t)
    {
        CString id;
        GetParameter(frame, &id);
        frame->code++;

        const bool ok = Fn(NormalizeId(id));
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for `array<String> GetLockOwners()`.
    void RS_GetLockOwners(IScriptable *, CStackFrame *frame, DynArray<CString> *out, int64_t)
    {
        frame->code++;
        if (!out)
            return;

        std::vector<std::string> owners;
        {
            OwnerGuard guard;
            owners = g_owners;
        }

        for (const auto &owner : owners)
            out->PushBack(CString(owner.c_str()));
    }

    /// REDscript wrapper for `Float ConvertFormat(Float value, Bool inverse)`.
    /// \param frame Reads value and inverse, then advances by one instruction.
    /// \param out Destination for the converted value.
    void RS_ConvertFormat(IScriptable *, CStackFrame *frame, float *out, int64_t)
    {
        float value = 0.0f;
        bool inverse = false;

        GetParameter(frame, &value);
        GetParameter(frame, &inverse);
        frame->code++;

        if (out)
            *out = ConvertFormat(value, inverse);
    }

    /// REDscript wrapper for `String Version()`.
    void RS_Version(IScriptable*, CStackFrame* frame, CString* out, int64_t)
    {
        frame->code++;
        if (out)
            *out = CString(FOVCONTROL_VERSION_STR);
    }

    /// Register FovControl RTTI type.
    void RegisterTypes()
    {
        CRTTISystem::Get()->RegisterType(&s_type);
    }

    /// Register all FovControl static natives.
    void PostRegisterTypes()
    {
        auto *rtti = CRTTISystem::Get();
        s_type.parent = rtti->GetClass("IScriptable");

        CBaseFunction::Flags flags = {.isNative = true, .isStatic = true};

        auto addBoolNoArgs = [&](const char *name, auto func)
        {
            auto *fn = CClassStaticFunction::Create(&s_type, name, name, func, flags);
            fn->SetReturnType("Bool");
            s_type.RegisterFunction(fn);
        };

        addBoolNoArgs("IsPatchingAllowed", &RS_BoolNoArgs<IsPatchingAllowed>);
        addBoolNoArgs("PreventPatching", &RS_BoolNoArgs<PreventPatching>);
        addBoolNoArgs("ReleasePatching", &RS_BoolNoArgs<ReleasePatching>);

        addBoolNoArgs("IsLocked", &RS_BoolNoArgs<IsLocked>);

        auto addBoolOwner = [&](const char *name, auto func)
        {
            auto *fn = CClassStaticFunction::Create(&s_type, name, name, func, flags);
            fn->AddParam("String", "id", false, true);
            fn->SetReturnType("Bool");
            s_type.RegisterFunction(fn);
        };

        addBoolOwner("Lock", &RS_BoolOwner<Lock>);
        addBoolOwner("Unlock", &RS_BoolOwner<Unlock>);
        addBoolOwner("ToggleLock", &RS_BoolOwner<Toggle>);

        auto *lo = CClassStaticFunction::Create(&s_type, "GetLockOwners", "GetLockOwners", &RS_GetLockOwners, flags);
        lo->SetReturnType("array:String");
        s_type.RegisterFunction(lo);

        auto addForce = [&](const char *name, const char *param, auto func)
        {
            auto *fn = CClassStaticFunction::Create(&s_type, name, name, func, flags);
            fn->AddParam("handle:IScriptable", "cam");
            fn->AddParam("Float", param);
            fn->AddParam("String", "id", false, true);
            fn->SetReturnType("Bool");
            s_type.RegisterFunction(fn);
        };

        addForce("ForceFOV", "fov", &RS_ForceFov<ForceFov>);
        addForce("ForceDisplayFOV", "displayFov", &RS_ForceFov<ForceDisplayFov>);

        auto *sd = CClassStaticFunction::Create(&s_type, "SetDisplayFOV", "SetDisplayFOV", &RS_SetDisplayFov, flags);
        sd->AddParam("handle:IScriptable", "cam");
        sd->AddParam("Float", "displayFov");
        sd->SetReturnType("Bool");
        s_type.RegisterFunction(sd);

        auto addFloatCam = [&](const char *name, auto func)
        {
            auto *fn = CClassStaticFunction::Create(&s_type, name, name, func, flags);
            fn->AddParam("handle:IScriptable", "cam");
            fn->SetReturnType("Float");
            s_type.RegisterFunction(fn);
        };

        addFloatCam("GetDisplayFOV", &RS_FloatCam<GetDisplayFov>);
        addFloatCam("GetLockedFOV", &RS_FloatCam<GetLockedFov>);
        addFloatCam("GetLockedDisplayFOV", &RS_FloatCam<GetLockedDisplayFov>);
        addFloatCam("GetRequestedFOV", &RS_FloatCam<GetRequestedFov>);
        addFloatCam("GetRequestedDisplayFOV", &RS_FloatCam<GetRequestedDisplayFov>);

        auto *cf = CClassStaticFunction::Create(&s_type, "ConvertFormat", "ConvertFormat", &RS_ConvertFormat, flags);
        cf->AddParam("Float", "value");
        cf->AddParam("Bool", "inverse");
        cf->SetReturnType("Float");
        s_type.RegisterFunction(cf);

        auto* fv = CClassStaticFunction::Create(&s_type, "Version", "Version", &RS_Version, flags);
        fv->SetReturnType("String");
        s_type.RegisterFunction(fv);
    }
}

/// Entry point called by RED4ext. Installs the hooks and registers the type and natives on load.
RED4EXT_C_EXPORT bool RED4EXT_CALL Main(RED4ext::v1::PluginHandle handle, RED4ext::v1::EMainReason reason, const RED4ext::v1::Sdk *sdk)
{
    if (reason == RED4ext::v1::EMainReason::Load)
    {
        g_sdk = sdk;
        g_handle = handle;
        InstallHook();
        auto *rtti = RED4ext::CRTTISystem::Get();
        rtti->AddRegisterCallback(RegisterTypes);
        rtti->AddPostRegisterCallback(PostRegisterTypes);
    }
    return true;
}

/// Provide plugin metadata to RED4ext.
RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo *info)
{
    info->name = L"FovControl";
    info->author = L"koryboc";
    info->version = RED4EXT_V1_SEMVER(FOVCONTROL_VERSION_MAJOR, FOVCONTROL_VERSION_MINOR, FOVCONTROL_VERSION_PATCH);
    info->runtime = RED4EXT_V1_RUNTIME_VERSION_LATEST;
    info->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

/// Report supported RED4ext API version.
RED4EXT_C_EXPORT uint32_t RED4EXT_CALL Supports()
{
    return RED4EXT_API_VERSION_1;
}

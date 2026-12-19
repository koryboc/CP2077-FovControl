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
#include <RED4ext/GameEngine.hpp>
#include <RED4ext/RTTISystem.hpp>
#include <RED4ext/RTTITypes.hpp>
#include <RED4ext/Scripting/Functions.hpp>
#include <RED4ext/Scripting/IScriptable.hpp>
#include <RED4ext/Scripting/Stack.hpp>
#include <RED4ext/Scripting/Utils.hpp>
#include <RED4ext/Scripting/Natives/ScriptGameInstance.hpp>
#include <RED4ext/GameStates.hpp>
#include <RED4ext/Handle.hpp>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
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

    /// Format a message and pass it to the RED4ext logger, which writes it to the plugin's log file.
    /// \param error Whether the message reports a failure.
    /// \param format printf-style format string, followed by its arguments.
    void Log(bool error, const char *format, ...)
    {
        if (!g_sdk || !g_sdk->logger)
            return;

        char msg[256];
        va_list args;
        va_start(args, format);
        std::vsnprintf(msg, sizeof(msg), format, args);
        va_end(args);

        if (error)
            g_sdk->logger->Error(g_handle, msg);
        else
            g_sdk->logger->Info(g_handle, msg);
    }

    struct FovPair
    {
        float internalFov;
        float displayFov;
    };

    // Once per frame the camera update blends SetFOV (+0x2C0), the update
    // input (+0x2BC), its weights and the transition into the effective
    // FOV. That blend is inlined and works on the camera's interface at
    // +0x120, so every offset below is 0x120 less than in the component.
    // The hook sits on the store to +0x410, where xmm4 holds the engine's
    // result and rsi the component. Right after it, the code copies the
    // value to the render data at [+0x360]+0x40 and sets the dirty flag
    // +0x40A when it changed. The wildcards cover short jumps and a
    // RIP-relative constant, both of which can move between game builds.
    constexpr const char *kFovResolvePattern =
        "F3 0F 10 83 98 01 00 00 "  // movss xmm0, [rbx+0x198]   weight of the camera update
        "0F 28 DC "                 // movaps xmm3, xmm4         constant 1.0
        "F3 0F 10 93 A0 01 00 00 "  // movss xmm2, [rbx+0x1A0]   SetFOV input
        "F3 0F 5C D8 "              // subss xmm3, xmm0          1 - weight
        "F3 0F 59 83 9C 01 00 00 "  // mulss xmm0, [rbx+0x19C]   weight * camera update input
        "F3 0F 10 8B 94 01 00 00 "  // movss xmm1, [rbx+0x194]   second weight
        "F3 0F 59 DA "              // mulss xmm3, xmm2          (1 - weight) * SetFOV input
        "F3 0F 58 D8 "              // addss xmm3, xmm0          blend of both inputs
        "0F 28 C4 "                 // movaps xmm0, xmm4
        "F3 0F 5C C1 "              // subss xmm0, xmm1          1 - second weight
        "F3 0F 59 D9 "              // mulss xmm3, xmm1          blend * second weight
        "F3 0F 59 C2 "              // mulss xmm0, xmm2          (1 - second weight) * SetFOV input
        "F3 0F 58 D8 "              // addss xmm3, xmm0          resolved FOV
        "76 ? "                     // jbe ?                     no transition timer left
        "F3 0F 10 8B 00 03 00 00 "  // movss xmm1, [rbx+0x300]   transition duration
        "0F 2F CE "                 // comiss xmm1, xmm6
        "76 ? "                     // jbe ?                     no transition
        "0F 28 C1 "                 // movaps xmm0, xmm1
        "F3 0F 5C C5 "              // subss xmm0, xmm5          duration - timer
        "F3 0F 5E C1 "              // divss xmm0, xmm1          transition progress
        "F3 0F 10 0D ? ? ? ? "      // movss xmm1, [rip+?]       constant 2.0
        "F3 0F 5C C8 "              // subss xmm1, xmm0
        "F3 0F 59 C8 "              // mulss xmm1, xmm0          eased progress
        "F3 0F 5C E1 "              // subss xmm4, xmm1
        "F3 0F 59 CB "              // mulss xmm1, xmm3
        "F3 0F 59 A3 FC 02 00 00 "  // mulss xmm4, [rbx+0x2FC]   start FOV
        "F3 0F 58 E1 "              // addss xmm4, xmm1          FOV during the transition
        "EB ? "                     // jmp ?
        "0F 28 E3 "                 // movaps xmm4, xmm3         FOV without transition
        "F3 0F 11 A3 F0 02 00 00 "  // movss [rbx+0x2F0], xmm4   effective FOV, hooked here
        "48 8B 8B 40 02 00 00 "     // mov rcx, [rbx+0x240]      render data
        "0F 2E 61 40";              // ucomiss xmm4, [rcx+0x40]  render FOV

    // Bytes from the pattern start to the hooked store of the effective FOV.
    constexpr size_t kFovResolveHookOffset = 0x85;

    constexpr size_t kEffectiveFovOffset = 0x410;

    // Weights of the camera update input that scenes use as an override, its share in the
    // effective FOV is the product of both. Some scenes never fade it out again, so it stays until
    // the next load or a reset.
    constexpr size_t kUpdateWeightOffset = 0x2B8;
    constexpr size_t kBlendWeightOffset = 0x2B4;

    // Trampoline that runs the displaced store and continues in the camera update.
    void *g_fovResolveOriginal = nullptr;
    bool g_hooked = false;

    std::atomic<bool> g_locked = false;

    // The one FOV the lock holds for every player camera, FPP and vehicle TPP alike. Captured from
    // the active camera when the lock turns on, cleared when it turns off. Guarded by g_frozenLock.
    float g_frozenFov = 0.0f;
    bool g_hasFrozenFov = false;
    std::atomic_flag g_frozenLock = ATOMIC_FLAG_INIT;

    // One FOV per player camera, used for the requested and the suppressed values while locked.
    // Both tables use g_frozenLock and are cleared together with the frozen FOV.
    struct CameraFov
    {
        void *component;
        float fov;
    };

    struct CameraFovTable
    {
        static constexpr size_t kMax = 8;
        CameraFov entries[kMax] = {};
        size_t count = 0;
    };

    // Last FOV the game passed to a setter. ForceFov sets t_forcing so its own setter call is skipped.
    CameraFovTable g_requested;
    thread_local bool t_forcing = false;

    // FOV the engine would show without the lock, recomputed from the resolve inputs every frame.
    CameraFovTable g_suppressed;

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

    // The vehicle TPP camera overrides both virtual FOV functions. Its getter computes the FOV on
    // every read instead of storing it at kEffectiveFovOffset, so the lock holds that camera here.
    constexpr const char *kTppGetFovPattern =
        "80 B9 18 03 00 00 00 "     // cmp byte [rcx+0x318], 0   blend mode flag
        "74 ? "                     // je ?                      preset path
        "F3 0F 10 25 ? ? ? ? "      // movss xmm4, [rip+?]       constant 1.0
        "F3 0F 10 89 B8 02 00 00 "  // movss xmm1, [rcx+0x2B8]   weight of the camera update
        "0F 28 C4 "                 // movaps xmm0, xmm4
        "F3 0F 10 99 C0 02 00 00 "  // movss xmm3, [rcx+0x2C0]   SetFOV input
        "F3 0F 5C C1 "              // subss xmm0, xmm1          1 - weight
        "F3 0F 10 91 B4 02 00 00 "  // movss xmm2, [rcx+0x2B4]   second weight
        "F3 0F 59 89 BC 02 00 00";  // mulss xmm1, [rcx+0x2BC]   weight * camera update input

    // Its setter is the tail of the base setter without saving the previous values. The
    // leading int3 padding keeps the pattern from also matching the end of the base setter.
    constexpr const char *kTppSetFovPattern =
        "CC "                       // int3                      padding before the function
        "F3 0F 11 89 C0 02 00 00 "  // movss [rcx+0x2C0], xmm1   SetFOV input
        "F3 0F 11 89 28 01 00 00 "  // movss [rcx+0x128], xmm1   FOV field
        "C3";                       // ret

    using TppGetFov_t = float (*)(void *);
    TppGetFov_t g_tppGetFovOriginal = nullptr;
    SetFovSetter_t g_tppSetFovOriginal = nullptr;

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
    CClass *g_plainCameraClass = nullptr;

    // Braindance state, reported by FovControlBraindanceSystem whenever the Braindance blackboard
    // changes. During playback the game renders from a plain gameCameraComponent that computes its
    // FOV on every read like the vehicle TPP camera, so the TPP getter hook picks it up there.
    std::atomic<bool> g_braindanceActive = false;
    std::atomic<bool> g_braindancePlayback = false;

    // A camera the TPP getter hook has read. The weak reference reads as null once the game destroys
    // the camera, for example when a save is loaded, instead of pointing to freed memory.
    struct TrackedCamera
    {
        std::atomic<void *> component = nullptr;
        WeakHandle<IScriptable> handle;
        std::atomic_flag guard = ATOMIC_FLAG_INIT;
    };

    // Never freed, because destroying a weak reference at process
    // exit would touch the game's freed reference counts.
    TrackedCamera &g_vehicleCamera = *new TrackedCamera;
    TrackedCamera &g_braindanceCamera = *new TrackedCamera;

    /// Remember a camera, or forget it with nullptr. Only a different camera takes the lock.
    /// \param slot Tracked camera to update.
    /// \param component Camera component, or nullptr.
    void SetTrackedCamera(TrackedCamera &slot, void *component)
    {
        if (slot.component.load(std::memory_order_relaxed) == component)
            return;

        while (slot.guard.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        slot.component.store(component, std::memory_order_relaxed);
        if (component)
            slot.handle = reinterpret_cast<const WeakHandle<IScriptable> &>(static_cast<IScriptable *>(component)->ref);
        else
            slot.handle.Reset();

        slot.guard.clear(std::memory_order_release);
    }

    /// Get a remembered camera while the game still keeps it.
    /// \param slot Tracked camera.
    /// \return The camera, or an empty handle.
    Handle<IScriptable> GetTrackedCamera(TrackedCamera &slot)
    {
        while (slot.guard.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        Handle<IScriptable> camera = slot.handle.Lock();
        slot.guard.clear(std::memory_order_release);
        return camera;
    }

    /// Look up the camera classes the plugin tells apart, once.
    void LoadCameraClasses()
    {
        if (g_fppCameraClass || g_tppCameraClass)
            return;

        auto *rtti = CRTTISystem::Get();
        g_fppCameraClass = rtti->GetClass("gameFPPCameraComponent");
        g_tppCameraClass = rtti->GetClass("vehicleTPPCameraComponent");
        g_plainCameraClass = rtti->GetClass("gameCameraComponent");
    }

    /// Check whether a camera component belongs to the player, either the FPP camera,
    /// the vehicle TPP camera or the camera a braindance plays back through.
    /// \param component Camera component to check.
    /// \return true for player cameras, false for all other cameras.
    bool IsPlayerCamera(void *component)
    {
        LoadCameraClasses();
        if (g_braindancePlayback.load(std::memory_order_relaxed) &&
            component == g_braindanceCamera.component.load(std::memory_order_relaxed))
            return true;

        auto *type = static_cast<IScriptable *>(component)->GetType();
        return (g_fppCameraClass && type->IsA(g_fppCameraClass)) || (g_tppCameraClass && type->IsA(g_tppCameraClass));
    }

    /// Remember the cameras the TPP getter hook reads. The vehicle TPP camera belongs to the player,
    /// and while braindance playback runs, the plain gameCameraComponent it reads is the playback
    /// camera. Scripts get both back without enumerating the player's components.
    /// \param component Camera component whose FOV is read.
    void TrackCamera(void *component)
    {
        if (!component)
            return;

        if (component == g_vehicleCamera.component.load(std::memory_order_relaxed))
            return;

        LoadCameraClasses();
        auto *type = static_cast<IScriptable *>(component)->GetType();
        const bool playback = g_braindancePlayback.load(std::memory_order_relaxed);
        if (g_tppCameraClass && type->IsA(g_tppCameraClass))
            SetTrackedCamera(g_vehicleCamera, component);
        else if (playback && g_plainCameraClass && type == g_plainCameraClass)
            SetTrackedCamera(g_braindanceCamera, component);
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

    /// Check whether a script object is the player's FPP camera. The camera override fields
    /// are only known for it, the vehicle TPP camera uses those offsets for other values.
    /// \param obj Object passed from REDscript, may be null.
    /// \return true if obj is a gameFPPCameraComponent.
    bool IsFppCamera(IScriptable *obj)
    {
        return IsCameraComponent(obj) && IsPlayerCamera(obj) && g_fppCameraClass &&
               obj->GetType()->IsA(g_fppCameraClass);
    }

    /// Get the FOV the lock holds. If it has not been captured yet, the value passed in becomes it.
    /// \param current FOV of the camera that asks, used for the first capture.
    /// \return The locked internal FOV.
    float GetFrozenFov(float current)
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        if (!g_hasFrozenFov)
        {
            g_frozenFov = current;
            g_hasFrozenFov = true;
        }

        const float fov = g_frozenFov;
        g_frozenLock.clear(std::memory_order_release);
        return fov;
    }

    /// Replace the FOV the lock holds.
    /// \param fov Internal FOV.
    void SetFrozenFov(float fov)
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();
        g_frozenFov = fov;
        g_hasFrozenFov = true;
        g_frozenLock.clear(std::memory_order_release);
    }

    /// Read the FOV the lock holds without capturing one.
    /// \param fov Locked internal FOV on success.
    /// \return true if a value has been captured.
    bool PeekFrozenFov(float &fov)
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();
        const bool has = g_hasFrozenFov;
        if (has)
            fov = g_frozenFov;
        g_frozenLock.clear(std::memory_order_release);
        return has;
    }

    /// Forget the frozen and all requested FOV values, so the next lock starts fresh.
    void ClearFrozenFov()
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();
        g_hasFrozenFov = false;
        g_requested.count = 0;
        g_suppressed.count = 0;
        g_frozenLock.clear(std::memory_order_release);
    }

    /// Remember a FOV for a player camera while locked.
    /// \param table Table to store it in.
    /// \param component Camera component.
    /// \param fov Internal FOV.
    void StoreCameraFov(CameraFovTable &table, void *component, float fov)
    {
        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        size_t i = 0;
        while (i < table.count && table.entries[i].component != component)
            ++i;

        if (i < table.count)
            table.entries[i].fov = fov;
        else if (table.count < CameraFovTable::kMax)
            table.entries[table.count++] = {component, fov};

        g_frozenLock.clear(std::memory_order_release);
    }

    /// Look up the FOV a table holds for a camera.
    /// \param table Table to search.
    /// \param cam Camera component.
    /// \return Internal FOV, or -1 if unlocked or nothing was stored for cam.
    float FindCameraFov(const CameraFovTable &table, const void *cam)
    {
        if (!g_locked || !cam)
            return -1.0f;

        while (g_frozenLock.test_and_set(std::memory_order_acquire))
            YieldProcessor();

        float fov = -1.0f;
        for (size_t i = 0; i < table.count; ++i)
        {
            if (table.entries[i].component == cam)
            {
                fov = table.entries[i].fov;
                break;
            }
        }

        g_frozenLock.clear(std::memory_order_release);
        return fov;
    }

    /// Shared part of both setter detours. The engine accepts values it cannot render, so
    /// the value is clamped and NaN ends up at the lower bound. While locked, the value
    /// of a player camera is kept for GetRequestedFov. It still reaches the engine.
    /// \param component Camera component the setter was called on.
    /// \param fov Requested internal FOV.
    /// \return The clamped FOV to pass on.
    float PrepareSetFov(void *component, float fov)
    {
        if (!(fov >= kMinFov))
            fov = kMinFov;
        else if (fov > kMaxFov)
            fov = kMaxFov;

        if (!t_forcing && g_locked.load(std::memory_order_relaxed) && component && IsPlayerCamera(component))
            StoreCameraFov(g_requested, component, fov);

        return fov;
    }

    /// Detour for the base virtual FOV setter of camera components.
    /// \param component Camera component the setter was called on.
    /// \param fov Requested internal FOV.
    void SetFovDetour(void *component, float fov)
    {
        g_setFovOriginal(component, PrepareSetFov(component, fov));
    }

    /// Detour for the virtual FOV setter of the vehicle TPP camera.
    /// \param component Camera component the setter was called on.
    /// \param fov Requested internal FOV.
    void TppSetFovDetour(void *component, float fov)
    {
        g_tppSetFovOriginal(component, PrepareSetFov(component, fov));
    }

    /// Called through a register-preserving thunk in place of the vehicle TPP camera's FOV getter.
    /// While locked it returns the FOV the lock holds, otherwise the engine's own value.
    /// \param component Camera component whose FOV is read.
    /// \return Internal FOV.
    extern "C" float TppGetFovDetour(void *component)
    {
        const float fov = g_tppGetFovOriginal(component);
        TrackCamera(component);
        if (!g_locked.load(std::memory_order_relaxed) || !component || !IsPlayerCamera(component))
            return fov;

        StoreCameraFov(g_suppressed, component, fov);
        return GetFrozenFov(fov);
    }

    /// Get the last FOV the game tried to set on a player camera while the lock blocked it.
    /// \param cam Camera component.
    /// \return The clamped internal FOV, or -1 if unlocked, if nothing tried to set
    ///         the FOV since the lock was taken or if cam is not a player camera.
    float GetRequestedFov(IScriptable *cam)
    {
        return FindCameraFov(g_requested, cam);
    }

    /// Get the FOV the engine would show on a player camera right now if it were not locked.
    /// Unlike GetRequestedFov this covers every input of the resolve, not only setter calls.
    /// \param cam Camera component.
    /// \return Internal FOV, or -1 if unlocked, if cam is not a player camera or
    ///         if no frame has been drawn with that camera since the lock was taken.
    float GetSuppressedFov(IScriptable *cam)
    {
        return FindCameraFov(g_suppressed, cam);
    }

    /// Get how much of the FPP camera's FOV comes from the camera override that scenes set.
    /// \param cam Camera component.
    /// \return 0 without an override, 1 if the override decides the FOV alone, values in between while
    ///         it fades, or -1 if cam is not the FPP camera.
    float GetCameraOverrideWeight(IScriptable *cam)
    {
        if (!IsFppCamera(cam))
            return -1.0f;

        const auto *base = reinterpret_cast<const uint8_t *>(cam);
        return *reinterpret_cast<const float *>(base + kUpdateWeightOffset) *
               *reinterpret_cast<const float *>(base + kBlendWeightOffset);
    }

    /// Drop the camera override by setting both of its weights to 0, which is the state
    /// a load leaves behind. The next scene that sets an override works as usual.
    /// \param cam Camera component.
    /// \return false if cam is not the FPP camera.
    bool ResetCameraOverride(IScriptable *cam)
    {
        if (!IsFppCamera(cam))
            return false;

        auto *base = reinterpret_cast<uint8_t *>(cam);
        *reinterpret_cast<float *>(base + kUpdateWeightOffset) = 0.0f;
        *reinterpret_cast<float *>(base + kBlendWeightOffset) = 0.0f;
        Log(false, "Camera override reset");
        return true;
    }

    /// Called from the stub at the store of the effective FOV in the camera update. While locked,
    /// the engine's value is kept for GetSuppressedFov and the frozen value is stored in its place.
    /// \param component Camera component whose FOV is resolved this frame.
    /// \param fov FOV the engine resolved.
    /// \return FOV the camera update stores and passes on to the render data.
    extern "C" float FovResolveDetour(void *component, float fov)
    {
        if (!g_locked.load(std::memory_order_relaxed) || !component || !IsPlayerCamera(component))
            return fov;

        StoreCameraFov(g_suppressed, component, fov);
        return GetFrozenFov(*reinterpret_cast<float *>(static_cast<uint8_t *>(component) + kEffectiveFovOffset));
    }

    /// Copy machine code into a new executable page.
    /// \param code Code bytes.
    /// \param size Number of bytes.
    /// \return Executable copy, or nullptr if the memory could not be allocated or protected.
    void *MakeExecutable(const uint8_t *code, size_t size)
    {
        void *mem = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem)
            return nullptr;

        std::memcpy(mem, code, size);
        DWORD oldProtect = 0;
        if (!VirtualProtect(mem, size, PAGE_EXECUTE_READ, &oldProtect))
        {
            VirtualFree(mem, 0, MEM_RELEASE);
            return nullptr;
        }

        FlushInstructionCache(GetCurrentProcess(), mem, size);
        return mem;
    }

    /// Build the stub that the hook jumps to in the middle of the camera update. Every live register
    /// of the surrounding function is kept, only xmm4 receives the FOV from FovResolveDetour. It then
    /// returns into the trampoline, which runs the displaced store and continues the camera update.
    /// \return Executable stub, or nullptr if the memory could not be allocated or protected.
    void *CreateResolveThunk()
    {
        uint8_t code[] = {
            0x50,                                     // push rax
            0x51,                                     // push rcx
            0x52,                                     // push rdx
            0x41, 0x50,                               // push r8
            0x41, 0x51,                               // push r9
            0x41, 0x52,                               // push r10
            0x41, 0x53,                               // push r11
            0x9C,                                     // pushfq
            0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, // sub rsp, 0x80
            0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20,       // movdqu [rsp+0x20], xmm0
            0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x30,       // movdqu [rsp+0x30], xmm1
            0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x40,       // movdqu [rsp+0x40], xmm2
            0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x50,       // movdqu [rsp+0x50], xmm3
            0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x60,       // movdqu [rsp+0x60], xmm5
            0x48, 0x8B, 0xCE,                         // mov rcx, rsi              camera component
            0x0F, 0x28, 0xCC,                         // movaps xmm1, xmm4         resolved FOV
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,       // mov rax, FovResolveDetour
            0xFF, 0xD0,                               // call rax
            0x0F, 0x28, 0xE0,                         // movaps xmm4, xmm0
            0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20,       // movdqu xmm0, [rsp+0x20]
            0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x30,       // movdqu xmm1, [rsp+0x30]
            0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x40,       // movdqu xmm2, [rsp+0x40]
            0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x50,       // movdqu xmm3, [rsp+0x50]
            0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x60,       // movdqu xmm5, [rsp+0x60]
            0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00, // add rsp, 0x80
            0x9D,                                     // popfq
            0x41, 0x5B,                               // pop r11
            0x41, 0x5A,                               // pop r10
            0x41, 0x59,                               // pop r9
            0x41, 0x58,                               // pop r8
            0x5A,                                     // pop rdx
            0x59,                                     // pop rcx
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,       // mov rax, &g_fovResolveOriginal
            0x48, 0x8B, 0x00,                         // mov rax, [rax]
            0x48, 0x87, 0x04, 0x24,                   // xchg [rsp], rax           restore rax, push target
            0xC3};                                    // ret                       continue in the trampoline

        const auto detour = reinterpret_cast<uintptr_t>(&FovResolveDetour);
        const auto original = reinterpret_cast<uintptr_t>(&g_fovResolveOriginal);
        std::memcpy(code + 57, &detour, sizeof(detour));
        std::memcpy(code + 120, &original, sizeof(original));
        return MakeExecutable(code, sizeof(code));
    }

    /// Build the stub that sits between the hook and TppGetFovDetour. The getter is a small leaf
    /// function that touches almost no registers, so the stub keeps every volatile register except
    /// the result in xmm0, in case a caller relies on that.
    /// \return Executable stub, or nullptr if the memory could not be allocated or protected.
    void *CreateGetterThunk()
    {
        uint8_t code[] = {
            0x50,                                     // push rax
            0x51,                                     // push rcx
            0x52,                                     // push rdx
            0x41, 0x50,                               // push r8
            0x41, 0x51,                               // push r9
            0x41, 0x52,                               // push r10
            0x41, 0x53,                               // push r11
            0x48, 0x83, 0xEC, 0x70,                   // sub rsp, 0x70
            0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x20,       // movdqu [rsp+0x20], xmm1
            0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x30,       // movdqu [rsp+0x30], xmm2
            0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x40,       // movdqu [rsp+0x40], xmm3
            0xF3, 0x0F, 0x7F, 0x64, 0x24, 0x50,       // movdqu [rsp+0x50], xmm4
            0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x60,       // movdqu [rsp+0x60], xmm5
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,       // mov rax, TppGetFovDetour
            0xFF, 0xD0,                               // call rax
            0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x20,       // movdqu xmm1, [rsp+0x20]
            0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x30,       // movdqu xmm2, [rsp+0x30]
            0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x40,       // movdqu xmm3, [rsp+0x40]
            0xF3, 0x0F, 0x6F, 0x64, 0x24, 0x50,       // movdqu xmm4, [rsp+0x50]
            0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x60,       // movdqu xmm5, [rsp+0x60]
            0x48, 0x83, 0xC4, 0x70,                   // add rsp, 0x70
            0x41, 0x5B,                               // pop r11
            0x41, 0x5A,                               // pop r10
            0x41, 0x59,                               // pop r9
            0x41, 0x58,                               // pop r8
            0x5A,                                     // pop rdx
            0x59,                                     // pop rcx
            0x58,                                     // pop rax
            0xC3};                                    // ret

        const auto target = reinterpret_cast<uintptr_t>(&TppGetFovDetour);
        std::memcpy(code + 47, &target, sizeof(target));
        return MakeExecutable(code, sizeof(code));
    }

    /// Everything needed to locate and attach one hook, plus the names used in its log line.
    struct HookSpec
    {
        const char *name;
        const char *feature;
        const char *pattern;
        void *detour;
        void **original;
        size_t offset = 0; // bytes from the pattern start to the function start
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

        target += hook.offset;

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
                               &g_fovResolveOriginal,
                               kFovResolveHookOffset});

        g_setFovHooked = AttachHook({"FOV setter",
                                     "SetFOV range clamp",
                                     kSetFovPattern,
                                     reinterpret_cast<void *>(&SetFovDetour),
                                     reinterpret_cast<void **>(&g_setFovOriginal)});

        AttachHook({"TPP FOV getter",
                    "vehicle TPP lock",
                    kTppGetFovPattern,
                    CreateGetterThunk(),
                    reinterpret_cast<void **>(&g_tppGetFovOriginal)});

        AttachHook({"TPP FOV setter",
                    "vehicle TPP range clamp",
                    kTppSetFovPattern,
                    reinterpret_cast<void *>(&TppSetFovDetour),
                    reinterpret_cast<void **>(&g_tppSetFovOriginal),
                    1});
    }

    /// Ask the game's camera system for the FOV of the camera the player currently looks through.
    /// \param fov Internal FOV on success.
    /// \return true if the camera system answered with a value in the supported range.
    bool GetActiveCameraFov(float &fov)
    {
        auto *engine = CGameEngine::Get();
        if (!engine || !engine->framework || !engine->framework->gameInstance)
            return false;

        auto *rtti = CRTTISystem::Get();
        for (const char *name : {"gameICameraSystem", "gameCameraSystem"})
        {
            auto *type = rtti->GetClass(name);
            auto *system = type ? engine->framework->gameInstance->GetSystem(type) : nullptr;
            auto *func = system ? system->GetType()->GetFunction("GetActiveCameraFOV") : nullptr;

            float value = 0.0f;
            if (func && ExecuteFunction(system, func, &value) && value >= kMinFov && value <= kMaxFov)
            {
                fov = value;
                return true;
            }
        }

        return false;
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

        std::string owners;
        for (const auto &owner : g_owners)
            owners += (owners.empty() ? "" : ", ") + owner;
        Log(false, "Lock %s by %s (owners: %s)", enable ? "taken" : "released", id.c_str(),
            owners.empty() ? "none" : owners.c_str());

        const bool isLocked = !g_owners.empty();
        if (wasLocked != isLocked)
        {
            ClearFrozenFov();

            // Without an answer, the first player camera drawn after this captures its own FOV.
            float active = 0.0f;
            if (isLocked && GetActiveCameraFov(active))
            {
                SetFrozenFov(active);
                Log(false, "Lock captured active camera FOV %.3f", active);
            }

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

    // entBaseCameraComponent virtual FOV setter, also used by script SetFOV
    constexpr size_t kSetFovVtableOffset = 0x2C0;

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

    /// Apply a FOV immediately, also while locked and inside scenes. While locked, the FOV the lock
    /// holds is replaced for every player camera, so the lock stays active at the new value. It is
    /// also passed to the camera's own setter, so it remains in effect after unlocking outside of
    /// scenes. Rejected while another mod holds the lock, or while several mods hold it at once.
    /// \return false if rejected, if the hook is inactive, if cam
    ///         is not a camera component or if fov is out of range.
    bool ForceFov(IScriptable *cam, float fov, const std::string &id)
    {
        if (!g_hooked || !(fov >= kMinFov && fov <= kMaxFov) || !IsCameraComponent(cam) || !MayForce(id))
            return false;

        t_forcing = true;
        CallSetter(cam, fov);
        t_forcing = false;

        if (g_locked && IsPlayerCamera(cam))
            SetFrozenFov(fov);

        return true;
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

    /// Read the FOV through the camera's own GetFOV(), the same call scripts make. The vehicle TPP
    /// camera does not keep its FOV at kEffectiveFovOffset, so reading the field directly returns 0.
    /// \param cam Camera component.
    /// \return Internal FOV, or -1 if the function could not be called.
    float GetScriptFov(IScriptable *cam)
    {
        auto *func = cam->GetType()->GetFunction("GetFOV");
        float fov = -1.0f;
        if (!func || !ExecuteFunction(cam, func, &fov))
            return -1.0f;

        return fov;
    }

    /// Get the FOV the lock holds, which is the same for every player camera. If nothing has captured
    /// it yet, the camera's current FOV is returned, which is what the next frame would capture.
    /// \param cam Camera component.
    /// \return The locked internal FOV, or -1 if unlocked or if cam is not a player camera.
    float GetLockedFov(IScriptable *cam)
    {
        if (!g_locked || !IsCameraComponent(cam) || !IsPlayerCamera(cam))
            return -1.0f;

        float fov = 0.0f;
        return PeekFrozenFov(fov) ? fov : GetScriptFov(cam);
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

    /// Display variant of GetSuppressedFov.
    float GetSuppressedDisplayFov(IScriptable *cam)
    {
        return ToDisplay(GetSuppressedFov(cam));
    }

    /// Get the FOV of a camera component in display units, as shown in the Graphics settings.
    /// \param cam Camera component.
    /// \return The display FOV, or -1 if cam is not a camera component.
    float GetDisplayFov(IScriptable *cam)
    {
        if (!IsCameraComponent(cam))
            return -1.0f;

        return ToDisplay(GetScriptFov(cam));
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
    void RS_BoolNoArgs(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
    {
        frame->code++;
        if (out)
            *out = Fn();
    }

    /// REDscript wrapper for `Bool ForceFOV(ref<IScriptable> cam, Float fov, opt id: String)`
    /// and its display variant.
    template <bool (*Fn)(IScriptable *, float, const std::string &)>
    void RS_ForceFov(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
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
    void RS_SetDisplayFov(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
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
    void RS_FloatCam(IScriptable *, CStackFrame *frame, float *out, const rtti::IType *)
    {
        Handle<IScriptable> cam;
        GetParameter(frame, &cam);
        frame->code++;

        const float fov = Fn(cam.GetPtr());
        if (out)
            *out = fov;
    }

    /// REDscript wrapper for `Bool Name(ref<IScriptable> cam)` functions.
    template <bool (*Fn)(IScriptable *)>
    void RS_BoolCam(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
    {
        Handle<IScriptable> cam;
        GetParameter(frame, &cam);
        frame->code++;

        const bool ok = Fn(cam.GetPtr());
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for lock functions that take an optional owner ID.
    template <bool (*Fn)(const std::string &)>
    void RS_BoolOwner(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
    {
        CString id;
        GetParameter(frame, &id);
        frame->code++;

        const bool ok = Fn(NormalizeId(id));
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for `array<String> GetLockOwners()`.
    void RS_GetLockOwners(IScriptable *, CStackFrame *frame, DynArray<CString> *out, const rtti::IType *)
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
    void RS_ConvertFormat(IScriptable *, CStackFrame *frame, float *out, const rtti::IType *)
    {
        float value = 0.0f;
        bool inverse = false;

        GetParameter(frame, &value);
        GetParameter(frame, &inverse);
        frame->code++;

        if (out)
            *out = ConvertFormat(value, inverse);
    }

    // The FOV slider in the Graphics settings is the config var FieldOfView in /graphics/basic. Its range
    // comes from options.json, and ConfigVarFloat.SetValue() clamps every value to it.
    constexpr size_t kConfigVarNativeOffset = 0x40;
    constexpr size_t kConfigVarScanStart = 0x40;
    constexpr size_t kConfigVarScanEnd = 0x100;

    // Accepted bounds for MinValue and MaxValue, in display FOV. Wider than anyone plays,
    // but it keeps a typo in config.ini from turning the slider into something unusable.
    constexpr float kSettingsRangeLowest = 30.0f;
    constexpr float kSettingsRangeHighest = 170.0f;
    constexpr const wchar_t *kConfigSection = L"GraphicsSettingsFOV";

    float g_settingsOriginalMin = 0.0f;
    float g_settingsOriginalMax = 0.0f;
    bool g_hasSettingsOriginal = false;
    bool g_settingsConfigDone = false;
    bool g_settingsRangeConfigured = false;

    /// Log a failed step of the settings lookup once, so a retry every frame does not flood the log.
    /// \param flag Per-step flag that remembers whether the step was logged.
    /// \param step Description of the failed step.
    void LogSettingsFailure(bool &flag, const char *step)
    {
        if (flag)
            return;
        flag = true;
        Log(true, "Settings FOV range: %s", step);
    }

    /// Find GetSettingsSystem, a static function of GameInstance (native name ScriptGameInstance).
    /// \return The function, or nullptr if it does not exist.
    CBaseFunction *FindGetSettingsSystem()
    {
        auto *rtti = CRTTISystem::Get();
        for (const char *name : {"ScriptGameInstance", "GameInstance"})
        {
            auto *type = rtti->GetClass(name);
            if (auto *func = type ? type->GetFunction("GetSettingsSystem") : nullptr)
                return func;
        }

        return nullptr;
    }

    /// Get the game's UserSettings object through GameInstance.GetSettingsSystem().
    /// \return The UserSettings, or an empty handle if the settings system is not available yet.
    Handle<IScriptable> GetSettingsSystem()
    {
        static bool noFunc = false;
        static bool noSettings = false;

        auto *getSettings = FindGetSettingsSystem();
        if (!getSettings)
        {
            LogSettingsFailure(noFunc, "GetSettingsSystem not found");
            return {};
        }

        if (!CGameEngine::Get() || !CGameEngine::Get()->framework || !CGameEngine::Get()->framework->gameInstance)
            return {};

        ScriptGameInstance game;
        StackArgs_t settingsArgs;
        settingsArgs.emplace_back(nullptr, &game);
        Handle<IScriptable> settings;
        if (!ExecuteFunction(static_cast<void *>(nullptr), getSettings, &settings, settingsArgs) || !settings)
        {
            LogSettingsFailure(noSettings, "GetSettingsSystem returned nothing");
            return {};
        }

        return settings;
    }

    /// Get the config var behind the FOV slider through the game's own script API.
    /// \return The ConfigVarFloat, or an empty handle if the settings system is not available yet.
    Handle<IScriptable> GetFovSettingVar()
    {
        static bool noGetVar = false;
        static bool noVar = false;

        auto settings = GetSettingsSystem();
        if (!settings)
            return {};

        auto *getVar = settings->GetType()->GetFunction("GetVar");
        if (!getVar)
        {
            LogSettingsFailure(noGetVar, "GetVar not found");
            return {};
        }

        CName group = "/graphics/basic";
        CName name = "FieldOfView";
        StackArgs_t varArgs;
        varArgs.emplace_back(nullptr, &group);
        varArgs.emplace_back(nullptr, &name);
        Handle<IScriptable> var;
        if (!ExecuteFunction(settings.GetPtr(), getVar, &var, varArgs) || !var)
        {
            LogSettingsFailure(noVar, "GetVar returned nothing for /graphics/basic FieldOfView");
            return {};
        }

        return var;
    }

    /// Call one of the parameterless Float getters of a config var.
    /// \param var Config var.
    /// \param name Function name, e.g. "GetMinValue".
    /// \param value Result on success.
    /// \return true if the call succeeded.
    bool CallVarGetter(IScriptable *var, const char *name, float &value)
    {
        auto *func = var->GetType()->GetFunction(name);
        return func && ExecuteFunction(var, func, &value);
    }

    /// Find min, max and step of the FOV slider in the native settings var. The script getters tell the
    /// current values, and the one place where all three follow each other is where they are stored.
    /// \return Pointer to min, followed by max and step, or nullptr if they could not be located.
    float *LocateFovSettingRange()
    {
        auto var = GetFovSettingVar();
        float min = 0.0f;
        float max = 0.0f;
        float step = 0.0f;
        if (!var || !CallVarGetter(var.GetPtr(), "GetMinValue", min) ||
            !CallVarGetter(var.GetPtr(), "GetMaxValue", max) || !CallVarGetter(var.GetPtr(), "GetStepValue", step))
            return nullptr;

        auto *wrapper = reinterpret_cast<uint8_t *>(var.GetPtr());
        auto *native = *reinterpret_cast<uint8_t **>(wrapper + kConfigVarNativeOffset);
        if (!native)
            return nullptr;

        float *found = nullptr;
        constexpr size_t kRangeSize = 3 * sizeof(float);
        for (size_t offset = kConfigVarScanStart; offset + kRangeSize <= kConfigVarScanEnd; offset += sizeof(float))
        {
            auto *range = reinterpret_cast<float *>(native + offset);
            if (range[0] != min || range[1] != max || range[2] != step)
                continue;

            if (found)
                return nullptr;
            found = range;
        }

        return found;
    }

    /// Clamp a slider range to the accepted bounds.
    /// \param min Lowest display FOV, clamped in place.
    /// \param max Highest display FOV, clamped in place.
    /// \return false if a value is NaN or min is not below max after clamping.
    bool ClampSettingsRange(float &min, float &max)
    {
        if (min != min || max != max)
            return false;

        min = std::clamp(min, kSettingsRangeLowest, kSettingsRangeHighest);
        max = std::clamp(max, kSettingsRangeLowest, kSettingsRangeHighest);
        return min < max;
    }

    /// Build the path of a file in the plugin's own folder, next to FovControl.dll.
    /// \param name File name.
    /// \return Full path, or an empty string if the module path is not available.
    std::wstring GetPluginFile(const wchar_t *name)
    {
        HMODULE module = nullptr;
        wchar_t path[MAX_PATH] = {};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&GetPluginFile), &module) ||
            !GetModuleFileNameW(module, path, MAX_PATH))
            return {};

        std::wstring file(path);
        return file.substr(0, file.find_last_of(L"\\/") + 1) + name;
    }

    /// Read a number from the GraphicsSettingsFOV section of config.ini.
    /// \param key Key name.
    /// \param value Number on success.
    /// \return true if the key exists.
    bool ReadConfigNumber(const wchar_t *key, float &value)
    {
        const auto file = GetPluginFile(L"config.ini");
        wchar_t text[32] = {};
        if (file.empty() || !GetPrivateProfileStringW(kConfigSection, key, L"", text, 32, file.c_str()))
            return false;

        value = static_cast<float>(_wtof(text));
        return true;
    }

    /// Write a number to the GraphicsSettingsFOV section of config.ini, creating
    /// the file if needed. A value that is already there is not written again.
    /// \param key Key name.
    /// \param value Number to write.
    /// \param changed Set to true if the file was actually written.
    /// \return false if writing failed.
    bool WriteConfigNumber(const wchar_t *key, float value, bool &changed)
    {
        changed = false;
        float current = 0.0f;
        if (ReadConfigNumber(key, current) && current == value)
            return true;

        const auto file = GetPluginFile(L"config.ini");
        wchar_t text[32] = {};
        std::swprintf(text, 32, L"%g", value);
        changed = !file.empty() && WritePrivateProfileStringW(kConfigSection, key, text, file.c_str());
        return changed;
    }

    /// Set the slider range in the settings var, without touching config.ini. The first
    /// change keeps the original range from options.json for ResetSettingsFovRange.
    /// \param min Lowest display FOV.
    /// \param max Highest display FOV.
    /// \return false if the settings var is not available.
    bool ApplySettingsFovRange(float min, float max)
    {
        float *range = LocateFovSettingRange();
        if (!range)
        {
            Log(true, "Settings FOV range could not be located");
            return false;
        }

        if (!g_hasSettingsOriginal)
        {
            g_settingsOriginalMin = range[0];
            g_settingsOriginalMax = range[1];
            g_hasSettingsOriginal = true;
        }

        if (range[0] == min && range[1] == max)
            return true;

        range[0] = min;
        range[1] = max;
        Log(false, "Settings FOV range set to %.1f - %.1f", min, max);
        return true;
    }

    /// Remember the current FOV of the settings in config.ini. Only while a range is configured.
    /// \return true if the value was written to config.ini.
    bool RememberSettingsFov()
    {
        if (!g_settingsRangeConfigured)
            return false;

        auto var = GetFovSettingVar();
        float value = 0.0f;
        if (!var || !CallVarGetter(var.GetPtr(), "GetValue", value))
        {
            Log(true, "Settings FOV could not be read after a confirmed change");
            return false;
        }

        bool changed = false;
        if (!WriteConfigNumber(L"Value", value, changed))
        {
            Log(true, "Settings FOV %.1f could not be written to config.ini", value);
            return false;
        }

        if (changed)
            Log(false, "Settings FOV %.1f remembered in config.ini", value);
        return true;
    }

    /// Start the REDscript listener that reports confirmed FOV changes. The handle is never released,
    /// because a static Handle would be destroyed at process exit after the game freed its scripts.
    void StartSettingsListener()
    {
        static Handle<IScriptable> *listener = nullptr;
        if (listener)
            return;

        auto *type = CRTTISystem::Get()->GetClass("FovControlSettingsListener");
        auto *registerFunc = type ? type->GetFunction("Register") : nullptr;
        auto *instance = registerFunc ? static_cast<IScriptable *>(type->CreateInstance(true)) : nullptr;
        if (!instance)
        {
            Log(true, "Settings FOV listener could not be started, changes are not remembered");
            return;
        }

        Handle<IScriptable> created(instance);
        CName group = "/graphics/basic";
        uint64_t ignored[4] = {};
        StackArgs_t args;
        args.emplace_back(nullptr, &group);
        if (!ExecuteFunction(instance, registerFunc, ignored, args))
        {
            Log(true, "Settings FOV listener could not be registered, changes are not remembered");
            return;
        }

        listener = new Handle<IScriptable>(created);
    }

    /// Put the remembered FOV back into the settings var if the game dropped it for being
    /// outside the original range. Called right after the range from config.ini is applied.
    /// \param min Lowest display FOV of the configured range.
    /// \param max Highest display FOV of the configured range.
    void RestoreRememberedSettingsFov(float min, float max)
    {
        float saved = 0.0f;
        auto var = GetFovSettingVar();
        if (!var || !ReadConfigNumber(L"Value", saved) || saved != saved)
            return;

        saved = saved < min ? min : (saved > max ? max : saved);

        float current = 0.0f;
        if (!CallVarGetter(var.GetPtr(), "GetValue", current) || saved == current)
            return;

        // A script SetValue() leaves the change waiting for confirmation, which the Graphics menu marks
        // and reverts unless the player confirms. Other pending changes must not be confirmed with it.
        auto settings = GetSettingsSystem();
        auto *needsConfirm = settings ? settings->GetType()->GetFunction("NeedsConfirmation") : nullptr;
        auto *confirm = settings ? settings->GetType()->GetFunction("ConfirmChanges") : nullptr;
        bool pending = true;
        if (!needsConfirm || !confirm || !ExecuteFunction(settings.GetPtr(), needsConfirm, &pending) || pending)
        {
            Log(true, "Settings FOV %.1f from config.ini not restored, other changes await confirmation", saved);
            return;
        }

        uint64_t ignored[4] = {};
        auto *setValue = var->GetType()->GetFunction("SetValue");
        StackArgs_t args;
        args.emplace_back(nullptr, &saved);
        if (!setValue || !ExecuteFunction(var.GetPtr(), setValue, ignored, args))
        {
            Log(true, "Settings FOV %.1f from config.ini could not be restored", saved);
            return;
        }

        StackArgs_t noArgs;
        ExecuteFunction(settings.GetPtr(), confirm, ignored, noArgs);
        Log(false, "Settings FOV %.1f restored from config.ini", saved);
    }

    /// Change the range of the FOV slider in the Graphics settings and keep it in config.ini, which
    /// is created if needed. From then on confirmed FOV changes are remembered there as well.
    /// \param min Lowest display FOV, clamped to 30 to 170.
    /// \param max Highest display FOV, clamped to 30 to 170.
    /// \param value FOV to keep as Value in config.ini, clamped to min and max. 0 or NaN leaves Value alone.
    /// \return false if min or max is NaN, min is not below max after clamping, the settings var is not
    ///         available or config.ini could not be written.
    bool SetSettingsFovRange(float min, float max, float value)
    {
        if (!ClampSettingsRange(min, max) || !ApplySettingsFovRange(min, max))
            return false;

        bool changed = false;
        if (!WriteConfigNumber(L"MinValue", min, changed) || !WriteConfigNumber(L"MaxValue", max, changed))
        {
            Log(true, "Settings FOV range could not be written to config.ini");
            return false;
        }

        if (value > 0.0f)
        {
            value = value < min ? min : (value > max ? max : value);
            if (!WriteConfigNumber(L"Value", value, changed))
            {
                Log(true, "Settings FOV %.1f could not be written to config.ini", value);
                return false;
            }
        }

        g_settingsRangeConfigured = true;
        StartSettingsListener();
        return true;
    }

    /// Restore the range of the FOV slider from options.json and delete
    /// config.ini, so the plugin leaves the slider alone from then on.
    /// \return true if the original range is in place.
    bool ResetSettingsFovRange()
    {
        const bool restored = g_hasSettingsOriginal
                                  ? ApplySettingsFovRange(g_settingsOriginalMin, g_settingsOriginalMax)
                                  : LocateFovSettingRange() != nullptr;
        if (!restored)
            return false;

        const auto file = GetPluginFile(L"config.ini");
        if (!file.empty() && !DeleteFileW(file.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
            Log(true, "config.ini could not be deleted");

        g_settingsRangeConfigured = false;
        return true;
    }

    /// Tell whether a slider range from config.ini is in use.
    /// \return true while a range from config.ini or SetSettingsFovRange is applied.
    bool IsSettingsFovRangeConfigured()
    {
        return g_settingsRangeConfigured;
    }

    /// Read one bound of the FOV slider in the Graphics settings.
    /// \param getter "GetMinValue" or "GetMaxValue".
    /// \return Display FOV, or -1 if the settings var is not available.
    float GetSettingsFovBound(const char *getter)
    {
        auto var = GetFovSettingVar();
        float value = -1.0f;
        return var && CallVarGetter(var.GetPtr(), getter, value) ? value : -1.0f;
    }

    /// Get the lowest display FOV of the slider in the Graphics settings.
    float GetSettingsFovMin()
    {
        return GetSettingsFovBound("GetMinValue");
    }

    /// Get the highest display FOV of the slider in the Graphics settings.
    float GetSettingsFovMax()
    {
        return GetSettingsFovBound("GetMaxValue");
    }

    /// Apply the slider range from config.ini next to the DLL. Without a config.ini that
    /// holds both MinValue and MaxValue, the plugin leaves the slider and its value alone.
    /// \return true once there is nothing left to do, false while the settings var is not available yet.
    bool TryApplySettingsConfig()
    {
        if (g_settingsConfigDone)
            return true;

        float min = 0.0f;
        float max = 0.0f;
        if (!ReadConfigNumber(L"MinValue", min) || !ReadConfigNumber(L"MaxValue", max))
        {
            g_settingsConfigDone = true;
            return true;
        }

        if (!ClampSettingsRange(min, max))
        {
            g_settingsConfigDone = true;
            Log(true, "Settings FOV range in config.ini ignored, MinValue must stay below MaxValue within 30 to 170");
            return true;
        }

        if (!GetFovSettingVar())
            return false;

        g_settingsConfigDone = true;
        if (!ApplySettingsFovRange(min, max))
            return true;

        g_settingsRangeConfigured = true;
        RestoreRememberedSettingsFov(min, max);
        StartSettingsListener();
        return true;
    }

    /// Game state callback that retries the config every frame until the settings system answers.
    /// \return Always true, as RED4ext expects for game state callbacks.
    bool ApplySettingsConfig(CGameApplication *)
    {
        TryApplySettingsConfig();
        return true;
    }

    /// REDscript wrapper for `Bool OnSettingsVarModified(CName varName, Int32 reason)`, called by
    /// FovControlSettingsListener for every change in /graphics/basic. Reason 0 is Accepted.
    void RS_OnSettingsVarModified(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
    {
        CName varName;
        int32_t reason = -1;
        GetParameter(frame, &varName);
        GetParameter(frame, &reason);
        frame->code++;

        const bool ok = varName == CName("FieldOfView") && reason == 0 && RememberSettingsFov();
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for static Float() functions without parameters.
    template <float (*Fn)()>
    void RS_FloatNoArgs(IScriptable *, CStackFrame *frame, float *out, const rtti::IType *)
    {
        frame->code++;
        if (out)
            *out = Fn();
    }

    /// REDscript wrapper for `Bool SetSettingsFOVRange(Float min, Float max, opt Float value)`.
    void RS_SetSettingsFovRange(IScriptable *, CStackFrame *frame, bool *out, const rtti::IType *)
    {
        float min = 0.0f;
        float max = 0.0f;
        float value = 0.0f;
        GetParameter(frame, &min);
        GetParameter(frame, &max);
        GetParameter(frame, &value);
        frame->code++;

        const bool ok = SetSettingsFovRange(min, max, value);
        if (out)
            *out = ok;
    }

    /// REDscript wrapper for `OnBraindanceStateChanged(Bool active, Bool firstPerson)`, called by
    /// FovControlBraindanceSystem whenever the Braindance blackboard changes.
    void RS_OnBraindanceStateChanged(IScriptable *, CStackFrame *frame, void *, const rtti::IType *)
    {
        bool active = false;
        bool firstPerson = false;
        GetParameter(frame, &active);
        GetParameter(frame, &firstPerson);
        frame->code++;

        const bool playback = active && firstPerson;
        if (g_braindanceActive.exchange(active) != active || g_braindancePlayback.exchange(playback) != playback)
            Log(false, "Braindance %s", !active ? "ended" : (playback ? "playback" : "editing"));

        if (!playback)
            SetTrackedCamera(g_braindanceCamera, nullptr);
    }

    /// Tell whether a braindance runs, in playback or in the editing mode.
    bool IsBraindanceActive()
    {
        return g_braindanceActive.load(std::memory_order_relaxed);
    }

    /// REDscript wrapper for `ref<CameraComponent> GetBraindanceCamera()`. Returns the camera a
    /// braindance plays back through, or null outside playback.
    void RS_GetBraindanceCamera(IScriptable *, CStackFrame *frame, Handle<IScriptable> *out, const rtti::IType *)
    {
        frame->code++;
        if (out && g_braindancePlayback.load(std::memory_order_relaxed))
            *out = GetTrackedCamera(g_braindanceCamera);
    }

    /// REDscript wrapper for `ref<vehicleTPPCameraComponent> GetVehicleCamera()`. Returns the player's
    /// vehicle TPP camera once the game has used it, or null before.
    void RS_GetVehicleCamera(IScriptable *, CStackFrame *frame, Handle<IScriptable> *out, const rtti::IType *)
    {
        frame->code++;
        if (out)
            *out = GetTrackedCamera(g_vehicleCamera);
    }

    /// REDscript wrapper for `String Version()`.
    void RS_Version(IScriptable*, CStackFrame* frame, CString* out, const rtti::IType *)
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
        addFloatCam("GetSuppressedFOV", &RS_FloatCam<GetSuppressedFov>);
        addFloatCam("GetSuppressedDisplayFOV", &RS_FloatCam<GetSuppressedDisplayFov>);
        addFloatCam("GetCameraOverrideWeight", &RS_FloatCam<GetCameraOverrideWeight>);

        auto *ro = CClassStaticFunction::Create(&s_type, "ResetCameraOverride", "ResetCameraOverride",
                                                &RS_BoolCam<ResetCameraOverride>, flags);
        ro->AddParam("handle:IScriptable", "cam");
        ro->SetReturnType("Bool");
        s_type.RegisterFunction(ro);

        auto *cf = CClassStaticFunction::Create(&s_type, "ConvertFormat", "ConvertFormat", &RS_ConvertFormat, flags);
        cf->AddParam("Float", "value");
        cf->AddParam("Bool", "inverse");
        cf->SetReturnType("Float");
        s_type.RegisterFunction(cf);

        auto* fv = CClassStaticFunction::Create(&s_type, "Version", "Version", &RS_Version, flags);
        fv->SetReturnType("String");
        s_type.RegisterFunction(fv);

        addBoolNoArgs("IsBraindanceActive", &RS_BoolNoArgs<IsBraindanceActive>);

        auto *bs = CClassStaticFunction::Create(&s_type, "OnBraindanceStateChanged", "OnBraindanceStateChanged",
                                                &RS_OnBraindanceStateChanged, flags);
        bs->AddParam("Bool", "active");
        bs->AddParam("Bool", "firstPerson");
        s_type.RegisterFunction(bs);

        auto *bc = CClassStaticFunction::Create(&s_type, "GetBraindanceCamera", "GetBraindanceCamera",
                                                &RS_GetBraindanceCamera, flags);
        bc->SetReturnType("handle:gameCameraComponent");
        s_type.RegisterFunction(bc);

        auto *vc = CClassStaticFunction::Create(&s_type, "GetVehicleCamera", "GetVehicleCamera", &RS_GetVehicleCamera,
                                                flags);
        vc->SetReturnType("handle:vehicleTPPCameraComponent");
        s_type.RegisterFunction(vc);

        auto *sr = CClassStaticFunction::Create(&s_type, "SetSettingsFOVRange", "SetSettingsFOVRange",
                                                &RS_SetSettingsFovRange, flags);
        sr->AddParam("Float", "min");
        sr->AddParam("Float", "max");
        sr->AddParam("Float", "value", false, true);
        sr->SetReturnType("Bool");
        s_type.RegisterFunction(sr);

        addBoolNoArgs("ResetSettingsFOVRange", &RS_BoolNoArgs<ResetSettingsFovRange>);
        addBoolNoArgs("IsSettingsFOVRangeConfigured", &RS_BoolNoArgs<IsSettingsFovRangeConfigured>);

        auto *sm = CClassStaticFunction::Create(&s_type, "OnSettingsVarModified", "OnSettingsVarModified",
                                                &RS_OnSettingsVarModified, flags);
        sm->AddParam("CName", "varName");
        sm->AddParam("Int32", "reason");
        sm->SetReturnType("Bool");
        s_type.RegisterFunction(sm);

        auto addFloatNoArgs = [&](const char *name, auto func)
        {
            auto *fn = CClassStaticFunction::Create(&s_type, name, name, func, flags);
            fn->SetReturnType("Float");
            s_type.RegisterFunction(fn);
        };

        addFloatNoArgs("GetSettingsFOVMin", &RS_FloatNoArgs<GetSettingsFovMin>);
        addFloatNoArgs("GetSettingsFOVMax", &RS_FloatNoArgs<GetSettingsFovMax>);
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

        static RED4ext::v1::GameState running{nullptr, ApplySettingsConfig, nullptr};
        if (sdk->gameStates)
            sdk->gameStates->Add(handle, RED4ext::EGameStateType::Running, &running);
    }
    return true;
}

/// Provide plugin metadata to RED4ext.
RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo *info)
{
    info->name = L"FovControl";
    info->author = L"koryboc";
    info->version = RED4EXT_V1_SEMVER(FOVCONTROL_VERSION_MAJOR, FOVCONTROL_VERSION_MINOR, FOVCONTROL_VERSION_PATCH);
    // Every hook target is found by pattern, so the plugin does not depend on one game build. RED4ext
    // would refuse to load it on any patch other than the one named here.
    info->runtime = RED4EXT_V1_RUNTIME_VERSION_INDEPENDENT;
    info->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

/// Report supported RED4ext API version.
RED4EXT_C_EXPORT uint32_t RED4EXT_CALL Supports()
{
    return RED4EXT_API_VERSION_1;
}

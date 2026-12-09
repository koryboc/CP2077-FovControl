# FOV Control

Native **RED4ext** plugin for **Cyberpunk 2077** that provides:

- A **FOV lock** for the player's cameras that blocks every FOV change by the game (scenes, settings, `SetFOV()`), without side effects on other cameras. Several mods can hold the lock at once, each under its own ID.
- **`ForceFOV`** to apply your own FOV immediately, even inside scenes and while the FOV is locked, without giving control back to the game (see [ForceFOV](#2-forcefov)).
- A **safe FOV range** that clamps `SetFOV()` values outside the renderable range instead of letting them break the image.
- A precise **FOV conversion** between the engine's **internal FOV** and the **display FOV** shown in the game's Graphics settings.
- A global **lock gate** to temporarily block any lock state change (Lock/Unlock/Toggle).

Works with the latest **RED4ext**. All native functions are exposed to **REDscript** and therefore callable from **CET**.

---

## How it works

The plugin installs two function hooks at load. Both targets are located by unique instruction patterns in `.text`. If a pattern is not found exactly once, only the affected feature is disabled and the reason is logged (see [Logging](#logging)).

- The **FOV resolve hook** sits in the function where the engine, once per frame, blends all FOV inputs of a camera component (script `SetFOV`, camera update, scene overrides, transitions) into the effective FOV and pushes it to the renderer. While locked, the plugin writes the frozen value in place of the engine's result, inside the same call. The engine's value is never stored, so there is no frame with the wrong FOV and no race with the engine. Only the player's **FPP** camera and the **vehicle TPP** camera are affected.
- The **FOV setter hook** clamps every `SetFOV()` value to the supported range.

No executable code is patched apart from these two hooks.

---

## Features

### 1) FOV lock
While locked, the effective FOV of the player's FPP and vehicle TPP cameras stays at the value it had when the lock was taken. Every FOV change in the meantime is ignored, whether it comes from scenes, settings or `SetFOV()` from scripts. Other cameras (holocalls, scene cameras, lighting views) are unaffected. Once the lock is released, the engine takes over again and applies its current FOV inputs.

```julia
public native class FovControl extends IScriptable {
    public static native func IsLocked() -> Bool
    public static native func Lock(opt id: String) -> Bool
    public static native func Unlock(opt id: String) -> Bool
    public static native func ToggleLock(opt id: String) -> Bool
    public static native func GetLockOwners() -> array<String>
```

#### Owner IDs
Every lock has an owner. Pass an ID that is unique to your mod, usually its name, to `Lock()`, `Unlock()`, `ToggleLock()` and `ForceFOV()`. The ID is optional. Calls without one all share the owner `"Default"`, which is how older mods keep working unchanged.

The lock stays active as long as at least one owner holds it. `Unlock("MyMod")` only removes your own entry, so it never releases a lock that another mod still needs. `IsLocked()` tells you whether anyone holds the lock, and `GetLockOwners()` returns the IDs of everyone who does.

```julia
FovControl.Lock("MyMod");
// ...
FovControl.Unlock("MyMod");
```

- All calls are **idempotent**. Locking twice with the same ID returns `true` and does nothing more.
- If the lock gate is **closed** (see below) or the FOV resolve hook is not installed, Lock/Unlock/Toggle return `false` and change nothing.
- A plain `SetFOV()` made while locked is not shown, but it still reaches the engine's FOV input. Whether it becomes visible after `Unlock()` depends on what the game does in the meantime (leaving a scene resets it to the game's own FOV first). Use `ForceFOV` for changes that must apply deterministically.

#### Locked and requested FOV
Two getters show both sides of the lock. `GetLockedFOV()` returns the FOV the lock holds on a camera, which is the value you see. `GetRequestedFOV()` returns the last value that something tried to set through the regular setter since the lock was taken. That can be the game itself, for example the camera update, or another mod that still calls a plain `SetFOV()`. You see what was asked for without letting it through.

```julia
    public static native func GetLockedFOV(cam: ref<IScriptable>) -> Float             // internal FOV, -1 if none
    public static native func GetLockedDisplayFOV(cam: ref<IScriptable>) -> Float      // display FOV, -1 if none
    public static native func GetRequestedFOV(cam: ref<IScriptable>) -> Float          // internal FOV, -1 if none
    public static native func GetRequestedDisplayFOV(cam: ref<IScriptable>) -> Float   // display FOV, -1 if none
```

Both return `-1` while unlocked or when `cam` is not a player camera. Directly after `Lock()`, `GetLockedFOV()` returns the current FOV, which is the value the lock captures in the next frame. `GetRequestedFOV()` is also `-1` as long as nothing has tried to set the FOV since the lock was taken. Its value is clamped to the supported range like every `SetFOV()` call, and your own `ForceFOV()` calls are not counted. Scene overrides may not show up there if they bypass the setter.

### 2) ForceFOV
The game changes the player's FOV on its own all the time, for example when sitting down at a bar, during transitions or after a settings change. Without this plugin, a mod that wants to control the FOV can only call `SetFOV()` and watch the game overwrite it a moment later, or keep calling `SetFOV()` over and over. Inside scenes the game wins either way.

With this plugin you lock the FOV once and apply every change of your own with `ForceFOV()`. The lock keeps the game out, and `ForceFOV()` lets exactly your changes through.

`ForceFOV()` works when nobody holds the lock, or when your ID is the only owner. If another mod holds the lock, or several mods hold it at the same time, the call is rejected and the FOV stays as it is. That way a mod cannot override a lock it does not own, and two mods that both want the FOV cannot fight over it.

- The new FOV is visible in the **next frame**, also while locked and **inside scenes**.
- An active lock stays in place and holds the new value from then on, so the game cannot take it back.
- The value is also passed to the engine's own setter, so it stays in effect after `Unlock()` outside of scenes.
- Without a lock it behaves like `SetFOV()`, so the same code works in both states.
- Values outside the supported range (`0.3375` to `172.18606` internally) are rejected instead of breaking the image.

```julia
    public static native func ForceFOV(cam: ref<IScriptable>, fov: Float, opt id: String) -> Bool                 // internal FOV
    public static native func ForceDisplayFOV(cam: ref<IScriptable>, displayFov: Float, opt id: String) -> Bool   // display FOV
```
```julia
@addMethod(CameraComponent)
public func ForceFOV(fov: Float, opt id: String) -> Bool // internal FOV, same as FovControl.ForceFOV(this, fov, id)

@addMethod(CameraComponent)
public func ForceDisplayFOV(displayFov: Float, opt id: String) -> Bool // display FOV as in the Graphics settings
```

`true` means the value is applied. `false` means it was rejected because of the lock owners, the FOV resolve hook is inactive (see [Logging](#logging)), `cam` is not a camera component, or the value is outside the supported range.

#### Usage in REDscript
```julia
let cam = GetPlayer(game).GetFPPCameraComponent();

FovControl.Lock("MyMod");                // the game can no longer change the FOV
cam.ForceDisplayFOV(100.0, "MyMod");     // your change, applied immediately, also inside scenes
// ...later, e.g. a zoom feature of your mod
cam.ForceDisplayFOV(60.0, "MyMod");
// ...when your mod should give control back to the game
FovControl.Unlock("MyMod");
```

#### Usage in CET
```lua
local cam = Game.GetPlayer():GetFPPCameraComponent()
FovControl.Lock("MyMod")
cam:ForceDisplayFOV(100, "MyMod")
```

For the vehicle TPP camera use the component from `GetTPPCameraComponent()` (see [Codeware integration](#optional-codeware-integration)). FPP and TPP keep separate frozen values.

#### Which call to use

| Call | While unlocked | While locked | Inside scenes |
|---|---|---|---|
| `SetFOV()` / `SetDisplayFOV()` | applied | not visible, may show up after `Unlock()` | overwritten by the game |
| `PendingSetFOV()` + `SetFOV()` (deprecated) | not available, returns `false` | applied after a short unlock window, only without other owners | the scene can win during the window |
| `ForceFOV()` / `ForceDisplayFOV()` | applied | **applied immediately if you are the only owner, lock stays** | **applied immediately** |

#### Migrating from PendingSetFOV
```lua
-- before
component:PendingSetFOV()
component:SetFOV(value)

-- after
FovControl.ForceFOV(component, value, "MyMod")
```

### 3) SetFOV range clamp
The game itself accepts any value in `SetFOV()` (e.g. `600`), which breaks rendering. The plugin clamps every call to the range of the conversion table, which is `0.3375` to `172.18606` internally and `0` to `175` in display units. `NaN` becomes the lower bound. This is always active, independent of the lock, and also covers vehicle cameras.

### 4) Internal ↔ Display FOV conversion
Convert between the engine's **internal FOV** and the **display FOV** seen in the Graphics settings.<br>
The mapping uses a **monotonic piecewise‑linear** curve handcrafted from measured values. Values between anchors are linearly interpolated, and values outside the table are clamped to its ends.

```julia
    public static native func ConvertFormat(fov: Float, isSettingsFormat: Bool) -> Float
    public static native func GetDisplayFOV(cam: ref<IScriptable>) -> Float                 // -1 if cam is not a camera
    public static native func SetDisplayFOV(cam: ref<IScriptable>, displayFov: Float) -> Bool
```
- `isSettingsFormat = false` → interpret `fov` as **internal**, return **display** (UI) value.
- `isSettingsFormat = true`  → interpret `fov` as **display** (UI), return **internal** value.

```julia
let displayValue: Float = FovControl.ConvertFormat(68.2379837, false); // internal → display
let engineValue: Float = FovControl.ConvertFormat(100.0, true);        // display  → internal
```

Every FovControl function that takes or returns a FOV also has a display variant (`ForceDisplayFOV`, `GetLockedDisplayFOV`, `GetRequestedDisplayFOV`), so you rarely need `ConvertFormat()` yourself. `GetDisplayFOV()` and `SetDisplayFOV()` work like the game's own `GetFOV()` and `SetFOV()`, only in display units.

### 5) Lock gate
Allows or denies any lock state change, making it possible to hard-block Lock/Unlock/Toggle in certain moments.

```julia
    public static native func IsPatchingAllowed() -> Bool
    public static native func PreventPatching() -> Bool   // returns true if blocking is now active (idempotent)
    public static native func ReleasePatching() -> Bool   // returns true if changes are allowed again
```

`IsPatchingAllowed()` returns `true` if the FOV resolve hook is installed and the gate is open. If it returns `false`, Lock/Unlock/Toggle are ignored. `PreventPatching()` closes the gate and keeps the current lock state, and `ReleasePatching()` opens it again. Both are safe to call repeatedly.

### 6) Version
```julia
    public static native func Version() -> String
}
```
Returns the plugin version, e.g. `"2.50.1"`.

---

## REDscript integrations

### CameraComponent helpers
Every helper calls the `FovControl` native of the same name with the camera itself, so `cam.GetLockedFOV()` is the same as `FovControl.GetLockedFOV(cam)`.

```julia
@addMethod(CameraComponent)
public func GetDisplayFOV() -> Float

@addMethod(CameraComponent)
public func SetDisplayFOV(displayFov: Float) -> Void

@addMethod(CameraComponent)
public func ForceFOV(fov: Float, opt id: String) -> Bool

@addMethod(CameraComponent)
public func ForceDisplayFOV(displayFov: Float, opt id: String) -> Bool

@addMethod(CameraComponent)
public func GetLockedFOV() -> Float

@addMethod(CameraComponent)
public func GetLockedDisplayFOV() -> Float

@addMethod(CameraComponent)
public func GetRequestedFOV() -> Float

@addMethod(CameraComponent)
public func GetRequestedDisplayFOV() -> Float
```

- `GetDisplayFOV()` returns the **Graphics‑style** FOV for the camera.
- `SetDisplayFOV()` accepts a **display FOV** and sets the corresponding **internal FOV** through the regular setter, clamped to the supported range. While locked it is not shown.
- `ForceFOV()` / `ForceDisplayFOV()` apply a FOV immediately, also while locked and inside scenes (see [ForceFOV](#2-forcefov)).
- `GetLockedFOV()` / `GetLockedDisplayFOV()` and `GetRequestedFOV()` / `GetRequestedDisplayFOV()` show both sides of the lock (see [Locked and requested FOV](#locked-and-requested-fov)).

### PendingSetFOV (deprecated)
```julia
@addMethod(CameraComponent)
public func PendingSetFOV() -> Bool

@addMethod(CameraComponent)
public func IsPendingSchedulerActive() -> Bool
```

`PendingSetFOV()` temporarily unlocks the FOV so that a following `SetFOV()` can apply, waits until the FOV is stable and locks again. It only starts while `"Default"` is the only lock owner, that is, while the lock was taken without an ID and no other mod holds it. Otherwise it returns `false`. It still works, but scenes can override the FOV during its unlock window. Use `ForceFOV()` / `ForceDisplayFOV()` instead (see [Migrating from PendingSetFOV](#migrating-from-pendingsetfov)). `IsPendingSchedulerActive()` returns whether such a window is currently open.

### Optional Codeware integration
If **Codeware** is present, light helpers give access to the **vehicle TPP** camera from both `PlayerPuppet` and `VehicleComponent`.

```julia
@addMethod(PlayerPuppet)
public func GetTPPCameraComponent() -> wref<vehicleTPPCameraComponent>

@addMethod(VehicleComponent)
public func GetCameraComponent() -> wref<vehicleTPPCameraComponent>
```

The helpers exist either way, but return `null` without Codeware. `GetTPPCameraComponent()` follows the same usage pattern as `GetFPPCameraComponent()`.

```lua
local player = Game.GetPlayer()

-- Variant A
if player then
  local camera = player:GetTPPCameraComponent()
  camera:SetDisplayFOV(100)
end

-- Variant B
if player then
  local vehicle = Game.GetMountedVehicle(player)
  if vehicle then
    vehicle:GetCameraComponent():SetFOV(68.2379837)
  end
end
```

Both variants set the internal engine FOV to `68.2379837` (display `100`) for the vehicle TPP camera. Variant A also works when no vehicle is mounted.

---

## Requirements

### For users
- [Cyberpunk 2077](https://www.gog.com/de/game/cyberpunk_2077) (version 2.5)
- [RED4ext](https://github.com/wopss/RED4ext) (loader)
- [REDscript](https://github.com/jac3km4/redscript) (library)

**Optional**
- [Cyber Engine Tweaks](https://github.com/maximegmd/CyberEngineTweaks) for quick testing
- [Codeware](https://github.com/psiberx/cp2077-codeware) (for the vehicle TPP camera helpers)

### For developers (to build from source)
- [CMake ≥ 3.20](https://cmake.org/cmake/help/v3.20/release/3.20.html)
- [RED4ext.SDK](https://github.com/WopsS/RED4ext.SDK) (submodule in `deps/red4ext.sdk`)
- Either **Windows (x64)** with [MSVC 2022](https://aka.ms/vc14/vc_redist.x64.exe) (or compatible)
- Or **Linux** with `clang-cl`, `lld-link`, the LLVM tools (`llvm-lib`, `llvm-mt`, `llvm-rc`), Ninja and a Windows SDK/CRT splatted by [xwin](https://github.com/Jake-Shadle/xwin) to `~/.xwin`

---

## Installation (User)

1. Drop the built DLL into:
   ```
   <Cyberpunk 2077>\red4ext\plugins\FovControl\FovControl.dll
   ```
2. Place the REDscript file:
   ```
   <Cyberpunk 2077>\r6\scripts\FovControl\FovControl.reds
   ```
3. Launch the game. Check the hook status at:
   ```
   <Cyberpunk 2077>\red4ext\plugins\FovControl\FovControl.log
   ```

---

## Build (Developer)

The relevant parts of the project layout look like this.
```
FovControl/
  CMakeLists.txt
  build.sh                 (Linux cross-build, also works around case mismatches in the SDK)
  xwin-toolchain.cmake     (Linux cross-build toolchain)
  deps/
    red4ext.sdk/           (RED4ext.SDK as submodule)
  src/red4ext/
    main.cpp               (plugin code)
    version.rc             (Windows version resource)
  src/redscript/
    FovControl.reds        (REDscript API)
```

#### Windows
```bash
git submodule update --init --recursive
cmake -S . -B build -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

#### Linux (cross-build with xwin)
```bash
git submodule update --init --recursive
./build.sh  # or: ./build.sh --clean
```

The SDK is written on Windows and some of its include paths differ in case from the files on disk. `build.sh` creates symlinks under the expected spelling in `build/sdk-case-fix/`, and CMake adds that directory to the include paths. The links are created again whenever the SDK commit changes.

The build writes the plugin to `bin/red4ext/plugins/FovControl/FovControl.dll` and the script to `bin/r6/scripts/FovControl/FovControl.reds`.

---

## CET (Lua) smoke test (optional)

A good place to test is the seat next to Mateo in Lizzie's Bar. While you sit there, the scene controls the FOV and the game ignores every normal change. Sit down first, then check that the plugin is loaded and lock the FOV.

```lua
print("Version:", FovControl.Version(), "Allowed:", FovControl.IsPatchingAllowed(), "Locked:", FovControl.Lock(), FovControl.IsLocked())
```

Now force a different FOV. It changes right away, even though you are still sitting in the scene.

```lua
print("Forced:", Game.GetPlayer():GetFPPCameraComponent():ForceDisplayFOV(100))
```

To see which FOV the game tries to set in the meantime, ask for the requested value.

```lua
print("Requested:", Game.GetPlayer():GetFPPCameraComponent():GetRequestedDisplayFOV())
```

Release the lock afterwards so the game decides the FOV on its own again.

```lua
print("Unlocked:", FovControl.Unlock())
```

---

## Logging

The hook status is always written to `<CP2077>\red4ext\plugins\FovControl\FovControl.log`.

- `FOV resolve hooked at exe+0x...` means the lock and `ForceFOV` are available.
- `FOV resolve pattern matched N times` means a game update or another mod changed the target, so the lock and `ForceFOV` are disabled.
- `FOV resolve hook could not be attached` means RED4ext refused the hook, so the lock and `ForceFOV` are disabled.
- `FOV setter hooked at exe+0x...` means the `SetFOV()` range clamp is active. If this hook fails, only the clamp is disabled.

Errors are additionally sent to the **RED4ext logger** (`<CP2077>\red4ext\logs\fovcontrol-*.log`), which only shows them if the RED4ext log level allows it (the default level `critical` drops them).

---

## Troubleshooting

- **No effect / IsLocked() always false / IsPatchingAllowed() false**
  - Check `FovControl.log` for the `FOV resolve` and `FOV setter` lines.
- **Lock/Unlock/Toggle return false although the hook is installed**
  - `PreventPatching()` blocks **all** lock state changes until `ReleasePatching()`.
- **SetFOV() has no visible effect**
  - The FOV is locked. Use `ForceFOV()` / `ForceDisplayFOV()` or call `Unlock()` first.

---

## Versioning

- Major and minor follow the targeted game version. Game `2.5` becomes `2.50`, so it sorts correctly after `2.31`. The last number counts releases of this mod for that game version.
- Targets the **latest** RED4ext loader/SDK and the current game build.
- The hook targets are located by instruction patterns, so **major codegen changes** in a game update may require updating them.

---

## Contributing

- PRs welcome for:
  - Additional diagnostics in logs
  - Safer patterning / alt signatures
  - New FOV-related features or utility functions
  - CI packaging
- AI-assisted PRs are welcome, fully AI-generated ones are not

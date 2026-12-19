# FOV Control

Native **RED4ext** plugin for **Cyberpunk 2077** that provides:

- A **FOV lock** for the player's cameras, braindances included, that blocks every FOV change by the game (scenes, settings, `SetFOV()`), without side effects on other cameras. Several mods can hold the lock at once, each under its own ID.
- **`ForceFOV`** to apply your own FOV immediately, even inside scenes and while the FOV is locked, without giving control back to the game (see [ForceFOV](#2-forcefov)).
- A **camera override reset** that ends a scene FOV the game forgot to release, without reloading the save.
- A **safe FOV range** that clamps `SetFOV()` values outside the renderable range instead of letting them break the image.
- A precise **FOV conversion** between the engine's **internal FOV** and the **display FOV** shown in the game's Graphics settings.
- A wider **FOV slider range** in the Graphics settings, without editing the game's `options.json` after every update.
- A global **lock gate** to temporarily block any lock state change (Lock/Unlock/Toggle).

Works with the latest **RED4ext**. All native functions are exposed to **REDscript** and therefore callable from **CET**.

---

## How it works

The plugin installs four hooks at load. All targets are located by unique instruction patterns in `.text`. If a pattern is not found exactly once, only the affected feature is disabled and the reason is logged (see [Logging](#logging)).

- The **FOV resolve hook** sits inside the camera update, where the engine, once per frame, blends all FOV inputs of a camera component (script `SetFOV`, camera update, scene overrides, transitions) into the effective FOV. The hook sits right where the engine stores that result and passes it on to the renderer. While locked, the plugin hands over the frozen value there instead, so the engine stores and renders it in place of its own result. The engine's value is never stored, so there is no frame with the wrong FOV and no race with the engine. This covers the player's **FPP** camera.
- The **vehicle TPP camera** does not go through that code. It computes its FOV whenever something reads it, so the **TPP FOV getter hook** returns the locked value there instead. The camera a braindance plays back through works the same way and is held by the same hook.
- The **FOV setter hook** and the **TPP FOV setter hook** clamp every `SetFOV()` value to the supported range. The vehicle TPP camera has its own setter, which is why it needs a second one.

No executable code is patched apart from these four hooks.

---

## Features

### 1) FOV lock
While locked, the effective FOV of the player's FPP and vehicle TPP cameras and of the braindance camera stays at the value the active camera had when the lock was taken. All of them share this one value. If you lock in FPP at 120 and get into a car, the vehicle camera shows 120 as well, and if you lock inside the car at 110 and get out, FPP stays at 110. Every FOV change in the meantime is ignored, whether it comes from scenes, settings or `SetFOV()` from scripts. Other cameras (holocalls, scene cameras, lighting views) are unaffected. Once the lock is released, the engine takes over again and each camera returns to its own FOV.

```julia
public native class FovControl extends IScriptable {
    public static native func IsLocked() -> Bool
    public static native func Lock(opt id: String) -> Bool
    public static native func Unlock(opt id: String) -> Bool
    public static native func ToggleLock(opt id: String) -> Bool
    public static native func GetLockOwners() -> array<String>
    public static native func IsBraindanceActive() -> Bool
```

#### Owner IDs
Every lock has an owner. Use an ID that is unique to your mod, usually its name. Calls without an ID all share the owner `"Default"`, which is how older mods keep working unchanged.

The recommended way is a handle for your mod. Call `FovControl.Init("MyMod")` once and keep the result. The handle and the camera objects it hands out pass your ID to every call by themselves, so you never have to repeat it. Every mod keeps its own handle, so handles of different mods never get in each other's way.

```julia
let fov = FovControl.Init("MyMod");
let cam = fov.FPP();

fov.Lock();
cam.ForceDisplayFOV(100.0);
// ...
fov.Unlock();
```

```julia
public class FovControlOwner extends IScriptable {
    public func GetId() -> String
    public func HoldsLock() -> Bool
    public func Lock() -> Bool
    public func Unlock() -> Bool
    public func ToggleLock() -> Bool
    public func FPP() -> ref<FovControlCamera>                              // player FPP camera
    public func TPP() -> ref<FovControlCamera>                              // vehicle TPP camera, needs Codeware
    public func BD() -> ref<FovControlCamera>                               // braindance camera
    public func Camera(comp: ref<CameraComponent>) -> ref<FovControlCamera> // any camera component
}

public class FovControlCamera extends IScriptable {
    public func GetComponent() -> ref<CameraComponent>
    public func GetId() -> String
    public func GetFOV() -> Float
    public func SetFOV(fov: Float) -> Bool
    public func GetDisplayFOV() -> Float
    public func SetDisplayFOV(displayFov: Float) -> Bool
    public func ForceFOV(fov: Float) -> Bool
    public func ForceDisplayFOV(displayFov: Float) -> Bool
    public func GetLockedFOV() -> Float
    public func GetLockedDisplayFOV() -> Float
    public func GetRequestedFOV() -> Float
    public func GetRequestedDisplayFOV() -> Float
    public func GetSuppressedFOV() -> Float
    public func GetSuppressedDisplayFOV() -> Float
    public func GetCameraOverrideWeight() -> Float
    public func ResetCameraOverride() -> Bool
    public func PendingSetFOV() -> Bool              // deprecated, see PendingSetFOV below
    public func IsPendingSchedulerActive() -> Bool
}
```

`FPP()`, `TPP()` and `BD()` look up their camera on every call, so a stored camera object keeps working after a save is loaded. Without a camera, the getters return `-1` and the other methods `false`.

During braindance playback the game renders from a camera that `FPP()` does not cover. `BD()` returns that camera during playback and the free camera in the editing mode. Outside a braindance it has no camera, and `IsBraindanceActive()` tells whether one runs.

The static functions and the `CameraComponent` helpers still take the ID as an optional last argument, e.g. `FovControl.Lock("OtherMod")` or `cam.ForceDisplayFOV(100.0, "OtherMod")`. Use that for single calls under a different ID, for example in a compatibility patch that has to release the lock of a mod that conflicts with yours.

The lock stays active as long as at least one owner holds it. Unlocking only removes your own entry, so it never releases a lock that another mod still needs. `IsLocked()` tells you whether anyone holds the lock, and `GetLockOwners()` returns the IDs of everyone who does.

- All calls are **idempotent**. Locking twice with the same ID returns `true` and does nothing more.
- If the lock gate is **closed** (see below) or the FOV resolve hook is not installed, Lock/Unlock/Toggle return `false` and change nothing.
- A plain `SetFOV()` made while locked is not shown, but it still reaches the engine's FOV input. Whether it becomes visible after `Unlock()` depends on what the game does in the meantime (leaving a scene resets it to the game's own FOV first). Use `ForceFOV` for changes that must apply deterministically.

#### Locked, requested and suppressed FOV
Three getters show both sides of the lock. `GetLockedFOV()` returns the FOV the lock holds, which is the value you see and the same for FPP and vehicle TPP. `GetRequestedFOV()` returns the last value that something tried to set through the regular setter since the lock was taken. That can be the game itself or another mod that still calls a plain `SetFOV()`. `GetSuppressedFOV()` returns the FOV the engine would show right now if the lock were released. It covers every source, also scenes and effects that never call the setter, for example in front of a mirror.

```julia
    public static native func GetLockedFOV(cam: ref<IScriptable>) -> Float             // internal FOV, -1 if none
    public static native func GetLockedDisplayFOV(cam: ref<IScriptable>) -> Float      // display FOV, -1 if none
    public static native func GetRequestedFOV(cam: ref<IScriptable>) -> Float          // internal FOV, -1 if none
    public static native func GetRequestedDisplayFOV(cam: ref<IScriptable>) -> Float   // display FOV, -1 if none
    public static native func GetSuppressedFOV(cam: ref<IScriptable>) -> Float         // internal FOV, -1 if none
    public static native func GetSuppressedDisplayFOV(cam: ref<IScriptable>) -> Float  // display FOV, -1 if none
```

All of them return `-1` while unlocked or when `cam` is not a player camera. `GetRequestedFOV()` is also `-1` as long as nothing has tried to set the FOV since the lock was taken. Its value is clamped to the supported range like every `SetFOV()` call, and your own `ForceFOV()` calls are not counted. Scene overrides that bypass the setter do not show up there, `GetSuppressedFOV()` covers those. It is `-1` until the next frame after the lock was taken.

### 2) ForceFOV
The game changes the player's FOV on its own all the time, for example when sitting down at a bar, during transitions or after a settings change. Without this plugin, a mod that wants to control the FOV can only call `SetFOV()` and watch the game overwrite it a moment later, or keep calling `SetFOV()` over and over. Inside scenes the game wins either way.

With this plugin you lock the FOV once and apply every change of your own with `ForceFOV()`. The lock keeps the game out, and `ForceFOV()` lets exactly your changes through.

`ForceFOV()` works when nobody holds the lock, or when your ID is the only owner. If another mod holds the lock, or several mods hold it at the same time, the call is rejected and the FOV stays as it is. That way a mod cannot override a lock it does not own, and two mods that both want the FOV cannot fight over it.

- The new FOV is visible in the **next frame**, also while locked and **inside scenes**.
- An active lock stays in place and holds the new value from then on for FPP and vehicle TPP, so the game cannot take it back.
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
let fov = FovControl.Init("MyMod");
let cam = fov.FPP();

fov.Lock();                    // the game can no longer change the FOV
cam.ForceDisplayFOV(100.0);    // your change, applied immediately, also inside scenes
// ...later, e.g. a zoom feature of your mod
cam.ForceDisplayFOV(60.0);
// ...when your mod should give control back to the game
fov.Unlock();
```

#### Usage in CET
```lua
local fov = FovControl.Init("MyMod")
local cam = fov:FPP()
fov:Lock()
cam:ForceDisplayFOV(100)
```

For the vehicle TPP camera use `fov.TPP()`, which needs Codeware (see [Codeware integration](#optional-codeware-integration)). Both cameras share the locked value, so a `ForceFOV()` on one of them while locked applies to the other as well.

#### Which call to use

| Call | While unlocked | While locked | Inside scenes |
|---|---|---|---|
| `SetFOV()` / `SetDisplayFOV()` | applied | not visible, may show up after `Unlock()` | overwritten by the game |
| `PendingSetFOV()` + `SetFOV()` (deprecated) | not available, returns `false` | applied after a short unlock window, only if your ID is the only owner | the scene can win during the window |
| `ForceFOV()` / `ForceDisplayFOV()` | applied | **applied immediately if you are the only owner, lock stays** | **applied immediately** |

#### Migrating from PendingSetFOV
```lua
-- before
component:PendingSetFOV()
component:SetFOV(value)

-- after
FovControl.Init("MyMod"):Camera(component):ForceFOV(value)
```

### 3) Camera override reset
Scenes set the FOV through a camera override that blends over the regular FOV and fades out again when the scene ends. Some scenes never fade it out, so their FOV stays after they are over until the next load, and `SetFOV()` has no visible effect in the meantime. `GetCameraOverrideWeight()` tells how much of the FOV comes from that override, and `ResetCameraOverride()` drops it the same way a load does. A scene that sets a new override later works as usual.

```julia
    public static native func GetCameraOverrideWeight(cam: ref<IScriptable>) -> Float  // 0 to 1, -1 if cam is not the FPP camera
    public static native func ResetCameraOverride(cam: ref<IScriptable>) -> Bool        // false if cam is not the FPP camera
```

The weight is `0` without an override and `1` when the override decides the FOV alone. Values in between mean it is fading in or out. A weight of `1` is normal while a scene runs, so it only means the FOV is stuck once the scene is over. Deciding when that is the case is up to your mod, the plugin never resets anything on its own. Both functions only work on the player's FPP camera, the vehicle TPP camera computes its FOV without this override.

```lua
local cam = FovControl.Init("MyMod"):FPP()
if cam:GetCameraOverrideWeight() >= 1 then
    cam:ResetCameraOverride()
end
```

Loading a save replaces the player's cameras, so do not keep the component itself across loads. A camera object from `FPP()` looks it up on every call. While locked, a stuck override is not visible, and `GetSuppressedFOV()` shows the FOV it would cause.

### 4) SetFOV range clamp
The game's own `SetFOV()` accepts any value, including values it cannot render, which breaks the image. The plugin clamps every call to the range of the conversion table, which is `0.3375` to `172.18606` internally and `0` to `175` in display units. `NaN` becomes the lower bound. This is always active, independent of the lock, and also covers vehicle cameras.

### 5) Internal ↔ Display FOV conversion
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

Every FovControl function that takes or returns a FOV also has a display variant (`ForceDisplayFOV`, `GetLockedDisplayFOV`, `GetRequestedDisplayFOV`, `GetSuppressedDisplayFOV`), so you rarely need `ConvertFormat()` yourself. `GetDisplayFOV()` and `SetDisplayFOV()` work like the game's own `GetFOV()` and `SetFOV()`, only in display units.

### 6) Lock gate
Allows or denies any lock state change, making it possible to hard-block Lock/Unlock/Toggle in certain moments.

```julia
    public static native func IsPatchingAllowed() -> Bool
    public static native func PreventPatching() -> Bool   // returns true if blocking is now active (idempotent)
    public static native func ReleasePatching() -> Bool   // returns true if changes are allowed again
```

`IsPatchingAllowed()` returns `true` if the FOV resolve hook is installed and the gate is open. If it returns `false`, Lock/Unlock/Toggle are ignored. `PreventPatching()` closes the gate and keeps the current lock state, and `ReleasePatching()` opens it again. Both are safe to call repeatedly.

### 7) Settings FOV range
The FOV slider in the Graphics settings only goes from 70 to 100, because that range comes from the game's `options.json`. Editing that file works, but every game update replaces it. `SetSettingsFOVRange()` changes the range instead and keeps it. The slider then shows the new range, and the game's own `ConfigVarFloat.SetValue()` accepts every value within it.

```julia
    public static native func SetSettingsFOVRange(min: Float, max: Float, opt value: Float) -> Bool  // display FOV, clamped to 30 to 170
    public static native func ResetSettingsFOVRange() -> Bool                                        // range from options.json
    public static native func IsSettingsFOVRangeConfigured() -> Bool                                 // true while FOV Control manages the range
    public static native func GetSettingsFOVMin() -> Float                                           // display FOV, -1 if not available yet
    public static native func GetSettingsFOVMax() -> Float                                           // display FOV, -1 if not available yet
```

All values are display FOV as shown in the menu and are clamped to `30` to `170`. If `min` is not below `max` after that, `SetSettingsFOVRange()` returns `false` and nothing changes. Narrowing the range leaves the current value alone, so a mod that does it should set a value within the new range itself, for example with `ConfigVarFloat.SetValue()` followed by `UserSettings.ConfirmChanges()`. The functions return `false` or `-1` until the game has finished starting up.

The range is kept in `config.ini` next to the DLL, which `SetSettingsFOVRange()` creates if needed. Its optional `value` is written there as `Value` too, clamped to the new range, so a mod can hand over the FOV the player had before when it sets up the range again after a reset. FOV Control does not ship this file, and as long as it has no `MinValue` and `MaxValue`, the plugin leaves the slider and its value alone. The file can also be written by hand.

```ini
[GraphicsSettingsFOV]
MinValue=70
MaxValue=120
```

The plugin applies the range as soon as the game runs, clamped the same way, and ignores it with a log line if `MinValue` is not below `MaxValue`. While a range is configured, every FOV you confirm in the Graphics settings is remembered as `Value` in the same section. `ResetSettingsFOVRange()` restores the range from `options.json` and deletes `config.ini` again. `IsSettingsFOVRangeConfigured()` tells other mods whether FOV Control manages the range at the moment, so they can leave the slider alone.

The remembered value is needed because the game drops a saved FOV outside the original range while it loads. On the next start the plugin puts `Value` back, clamped to `MinValue` and `MaxValue`, and confirms it, so the Graphics menu shows no pending change. If other settings are still waiting for confirmation at that moment, the FOV is left alone and the log says so. A FOV above the original maximum that was saved before the range was configured has to be set once more in the menu.

### 8) Version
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

@addMethod(CameraComponent)
public func GetSuppressedFOV() -> Float

@addMethod(CameraComponent)
public func GetSuppressedDisplayFOV() -> Float

@addMethod(CameraComponent)
public func GetCameraOverrideWeight() -> Float

@addMethod(CameraComponent)
public func ResetCameraOverride() -> Bool
```

- `GetDisplayFOV()` returns the **Graphics‑style** FOV for the camera.
- `SetDisplayFOV()` accepts a **display FOV** and sets the corresponding **internal FOV** through the regular setter, clamped to the supported range. While locked it is not shown.
- `ForceFOV()` / `ForceDisplayFOV()` apply a FOV immediately, also while locked and inside scenes (see [ForceFOV](#2-forcefov)).
- `GetLockedFOV()`, `GetRequestedFOV()` and `GetSuppressedFOV()` with their display variants show both sides of the lock (see [Locked, requested and suppressed FOV](#locked-requested-and-suppressed-fov)).
- `GetCameraOverrideWeight()` and `ResetCameraOverride()` find and end a scene FOV that stays after the scene (see [Camera override reset](#3-camera-override-reset)).

### PendingSetFOV (deprecated)
```julia
@addMethod(CameraComponent)
public func PendingSetFOV(opt id: String) -> Bool

@addMethod(CameraComponent)
public func IsPendingSchedulerActive() -> Bool
```

`PendingSetFOV()` temporarily unlocks the FOV so that a following `SetFOV()` can apply, waits until the FOV is stable and locks again. It works for one owner at a time. The lock of the given ID, `"Default"` without one, is released and taken again afterwards, and it only starts while that ID is the only lock owner. Otherwise it returns `false`. The camera objects from `FovControl.Init()` offer it with their ID as well. It still works, but scenes can override the FOV during its unlock window. Use `ForceFOV()` / `ForceDisplayFOV()` instead (see [Migrating from PendingSetFOV](#migrating-from-pendingsetfov)). `IsPendingSchedulerActive()` returns whether such a window is currently open.

### Optional Codeware integration
If **Codeware** is present, light helpers give access to the **vehicle TPP** camera from both `PlayerPuppet` and `VehicleComponent`.

```julia
@addMethod(PlayerPuppet)
public func GetTPPCameraComponent() -> wref<vehicleTPPCameraComponent>

@addMethod(VehicleComponent)
public func GetCameraComponent() -> wref<vehicleTPPCameraComponent>
```

These helpers only exist with Codeware, so a mod that uses them lists Codeware as its own requirement. FovControl itself works without Codeware, only `fov.TPP()` finds no camera then. `GetTPPCameraComponent()` follows the same usage pattern as `GetFPPCameraComponent()`.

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
- [Cyberpunk 2077](https://www.gog.com/de/game/cyberpunk_2077) (version 2.51)
- [RED4ext](https://github.com/wopss/RED4ext) (loader)
- [REDscript](https://github.com/jac3km4/redscript) (library)

**Optional**
- [Cyber Engine Tweaks](https://github.com/maximegmd/CyberEngineTweaks) for quick testing
- [Codeware](https://github.com/psiberx/cp2077-codeware) (for the vehicle TPP camera helpers)

### For developers (to build from source)
- [CMake ≥ 3.25](https://cmake.org/cmake/help/v3.25/release/3.25.html)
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
3. Launch the game. Check the hook status in the newest log file at:
   ```
   <Cyberpunk 2077>\red4ext\logs\fovcontrol-*.log
   ```
4. Optionally, widen the FOV slider in the Graphics settings. The range is kept in a `config.ini` next to the DLL (see [Settings FOV range](#7-settings-fov-range)):
   ```
   <Cyberpunk 2077>\red4ext\plugins\FovControl\config.ini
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

The plugin writes to the RED4ext log, one file per game start at `<CP2077>\red4ext\logs\fovcontrol-*.log`. RED4ext's default log level `info` keeps every line below. At level `error` in `<CP2077>\red4ext\config.ini` only the errors remain, and `critical` drops them as well.

- `FOV resolve hooked at exe+0x...` means the lock and `ForceFOV` are available.
- `FOV resolve pattern matched N times` means a game update or another mod changed the target, so the lock and `ForceFOV` are disabled.
- `FOV resolve hook could not be attached` means RED4ext refused the hook, so the lock and `ForceFOV` are disabled.
- `FOV setter hooked at exe+0x...` means the `SetFOV()` range clamp is active. If this hook fails, only the clamp is disabled.
- `TPP FOV getter hooked at exe+0x...` means the lock also holds the vehicle TPP camera. If this hook fails, the lock only covers FPP.
- `TPP FOV setter hooked at exe+0x...` means the range clamp also covers the vehicle TPP camera.
- `Lock taken by MyMod (owners: MyMod)` and `Lock released by MyMod (owners: none)` are written for every owner change and list who holds the lock afterwards.
- `Lock captured active camera FOV ...` shows the internal FOV the lock holds after it was turned on.
- `Braindance playback`, `Braindance editing` and `Braindance ended` follow the braindance state the lock and `BD()` go by.
- `Settings FOV range set to 70.0 - 120.0` shows the slider range after `config.ini` or `SetSettingsFOVRange()` changed it. Without a range in `config.ini` there is no such line, which is the default.
- `Settings FOV range in config.ini ignored` means `MinValue` is not below `MaxValue` once both are clamped to `30` to `170`.
- `Settings FOV 115.0 remembered in config.ini` is written whenever a FOV is confirmed in the Graphics settings while a range is configured.
- `Settings FOV 115.0 restored from config.ini` means the game dropped the saved FOV because it was outside the original range, and the remembered value has been put back.
- `Settings FOV listener could not be started` means confirmed FOV changes are no longer remembered, usually because `FovControl.reds` is missing or outdated.
- `Settings FOV range could not be located` and the other `Settings FOV range: ...` errors mean the game changed how it stores its settings, so the slider keeps its original range.
- `Camera override reset` is written for every `ResetCameraOverride()` call that reached the FPP camera.

---

## Troubleshooting

- **No effect / IsLocked() always false / IsPatchingAllowed() false**
  - Check the FovControl log for the `FOV resolve` and `FOV setter` lines.
- **The lock does not hold inside vehicles**
  - Check the FovControl log for the `TPP FOV getter` line.
- **ForceFOV returns false or Unlock has no visible effect**
  - Another mod may hold the lock. The `Lock taken by` lines in the FovControl log show who.
- **Lock/Unlock/Toggle return false although the hook is installed**
  - `PreventPatching()` blocks **all** lock state changes until `ReleasePatching()`.
- **The FOV slider still ends at 100**
  - Check the FovControl log for the `Settings FOV range` lines and make sure `config.ini` sits next to `FovControl.dll`.
- **SetFOV() has no visible effect**
  - The FOV is locked. Use `ForceFOV()` / `ForceDisplayFOV()` or call `Unlock()` first.
  - Without a lock, a scene override may still be active. If `GetCameraOverrideWeight()` returns `1` after the scene is over, `ResetCameraOverride()` ends it.

---

## Versioning

- Major and minor follow the targeted game version. Game `2.5` becomes `2.50`, so it sorts correctly after `2.31`. The last number counts releases of this mod for that game version.
- Targets the **latest** RED4ext loader/SDK and the current game build.
- The hook targets are located by instruction patterns, so **major codegen changes** in a game update may require updating them.

---

## Older game versions

Game updates move the code the hooks attach to, so a build only works with the game version it was made for. This branch targets the current game version. For game version 2.5, use the last commit that supported it, [`e9966bb`](https://github.com/Si13n7/CP2077-FovControl/tree/e9966bb6bc2c9d6155e461050f2dd6da1733ba57), together with the RED4ext SDK it pins.

```sh
git checkout e9966bb6bc2c9d6155e461050f2dd6da1733ba57
git submodule update --init --recursive
```

Then build it as described under [Build (Developer)](#build-developer).

---

## Contributing

- PRs welcome for:
  - Additional diagnostics in logs
  - Safer patterning / alt signatures
  - New FOV-related features or utility functions
  - CI packaging
- AI-assisted PRs are welcome, fully AI-generated ones are not

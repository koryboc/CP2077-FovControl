/// Native API of the FovControl RED4ext plugin. Internal FOV is the value the engine uses, display
/// FOV is the value shown in the Graphics settings. FOV getters return -1 when there is no value.
public native class FovControl extends IScriptable {
	/// Check whether Lock/Unlock/Toggle may change the lock state.
	/// \return true if the FOV lock hook is installed and the lock gate is open.
	public static native func IsPatchingAllowed() -> Bool

	/// Close the lock gate. Lock/Unlock/Toggle are ignored until
	/// ReleasePatching(), and the current lock state is kept.
	/// \return Always true.
	public static native func PreventPatching() -> Bool

	/// Open the lock gate again.
	/// \return Always true.
	public static native func ReleasePatching() -> Bool

	/// Check whether anyone holds the lock.
	/// \return true if at least one owner holds the lock.
	public static native func IsLocked() -> Bool

	/// Add an owner to the lock. While locked, the game cannot change the FOV of the player's
	/// FPP and vehicle TPP cameras. Both share the FOV the active camera had when the lock
	/// was taken, and each returns to its own FOV once the lock is released.
	/// \param id Owner ID, usually the mod name. Calls without one share the owner "Default".
	/// \return true if the owner holds the lock afterwards,
	///         false if the gate is closed or the hook is not installed.
	public static native func Lock(opt id: String) -> Bool

	/// Remove an owner from the lock. The lock stays active while other owners remain.
	/// \param id Owner ID, defaults to "Default".
	/// \return true if the owner no longer holds the lock afterwards.
	public static native func Unlock(opt id: String) -> Bool

	/// Add the owner if it does not hold the lock yet, remove it otherwise.
	/// \param id Owner ID, defaults to "Default".
	/// \return true if the change was applied.
	public static native func ToggleLock(opt id: String) -> Bool

	/// List everyone who currently holds the lock.
	/// \return IDs of all lock owners, empty while unlocked.
	public static native func GetLockOwners() -> array<String>

	/// Get the current FOV of a camera in display units, like GetFOV() as seen in the settings.
	/// \param cam Camera component.
	/// \return Display FOV, or -1 if cam is not a camera component.
	public static native func GetDisplayFOV(cam: ref<IScriptable>) -> Float

	/// Set a display FOV through the regular setter, like SetFOV() in display units.
	/// The value is clamped to the supported range and is not shown while locked.
	/// \param cam Camera component.
	/// \param displayFov FOV as shown in the Graphics settings.
	/// \return false if cam is not a camera component or displayFov is NaN.
	public static native func SetDisplayFOV(cam: ref<IScriptable>, displayFov: Float) -> Bool

	/// Apply an internal FOV immediately, also while locked and inside scenes. An active lock stays
	/// in place and holds the new value for FPP and vehicle TPP alike. Rejected while another owner
	/// or several owners hold the lock.
	/// \param cam Camera component.
	/// \param fov Internal FOV, 0.3375 to 172.18606.
	/// \param id Owner ID, defaults to "Default".
	/// \return true if applied, false if rejected, out of range or cam is not a camera component.
	public static native func ForceFOV(cam: ref<IScriptable>, fov: Float, opt id: String) -> Bool

	/// Display variant of ForceFOV(). Values outside 0 to 175 are clamped, NaN is rejected.
	/// \param cam Camera component.
	/// \param displayFov FOV as shown in the Graphics settings.
	/// \param id Owner ID, defaults to "Default".
	/// \return true if applied, false otherwise.
	public static native func ForceDisplayFOV(cam: ref<IScriptable>, displayFov: Float, opt id: String) -> Bool

	/// Get the FOV the lock holds, which is the same for the FPP and the vehicle TPP camera.
	/// \param cam Camera component.
	/// \return Internal FOV, or -1 while unlocked or if cam is not a player camera.
	public static native func GetLockedFOV(cam: ref<IScriptable>) -> Float

	/// Display variant of GetLockedFOV().
	/// \param cam Camera component.
	/// \return Display FOV, or -1.
	public static native func GetLockedDisplayFOV(cam: ref<IScriptable>) -> Float

	/// Get the last FOV that the game or another mod tried to set through the regular setter since
	/// the lock was taken. The value is clamped like every SetFOV() call, ForceFOV() is not counted.
	/// \param cam Camera component.
	/// \return Internal FOV, or -1 while unlocked, if nothing tried yet or if cam is not a player camera.
	public static native func GetRequestedFOV(cam: ref<IScriptable>) -> Float

	/// Display variant of GetRequestedFOV().
	/// \param cam Camera component.
	/// \return Display FOV, or -1.
	public static native func GetRequestedDisplayFOV(cam: ref<IScriptable>) -> Float

	/// Get the FOV the engine would show right now if the lock were released. Unlike GetRequestedFOV()
	/// this covers every source, also scenes and effects that do not go through the regular setter.
	/// \param cam Camera component.
	/// \return Internal FOV, or -1 while unlocked, before the next frame or if cam is not a player camera.
	public static native func GetSuppressedFOV(cam: ref<IScriptable>) -> Float

	/// Display variant of GetSuppressedFOV().
	/// \param cam Camera component.
	/// \return Display FOV, or -1.
	public static native func GetSuppressedDisplayFOV(cam: ref<IScriptable>) -> Float

	/// Get how much of the FPP camera's FOV comes from the camera override that scenes set. Some
	/// scenes never fade it out again, so their FOV stays after they end until the next load.
	/// \param cam Camera component.
	/// \return 0 without an override, 1 if it decides the FOV alone, values in between while it fades,
	///         or -1 if cam is not the FPP camera.
	public static native func GetCameraOverrideWeight(cam: ref<IScriptable>) -> Float

	/// Drop the FPP camera's override, as a load does. Scenes that set a new override later work as usual.
	/// \param cam Camera component.
	/// \return false if cam is not the FPP camera.
	public static native func ResetCameraOverride(cam: ref<IScriptable>) -> Bool

	/// Convert between internal and display FOV. Values outside the table are clamped to its ends.
	/// \param fov Value to convert.
	/// \param isSettingsFormat true if fov is a display FOV, false if it is an internal FOV.
	/// \return The value in the other format.
	public static native func ConvertFormat(fov: Float, isSettingsFormat: Bool) -> Float

	/// Change the range of the FOV slider in the Graphics settings, in display FOV, and keep it in
	/// config.ini next to the plugin. The game's own SetValue() and the slider accept the new range
	/// afterwards. The current value is not changed, even if it lies outside the new range.
	/// \param min Lowest display FOV, clamped to 30 to 170.
	/// \param max Highest display FOV, clamped to 30 to 170.
	/// \param value FOV to keep as Value in config.ini, clamped to min and max. Leave it out to keep
	///        Value as it is.
	/// \return false if min is not below max after clamping, the settings are not available yet or
	///         config.ini could not be written.
	public static native func SetSettingsFOVRange(min: Float, max: Float, opt value: Float) -> Bool

	/// Restore the range of the FOV slider from options.json and delete config.ini.
	/// \return false if the settings are not available yet.
	public static native func ResetSettingsFOVRange() -> Bool

	/// Tell whether FOV Control manages the slider range, from config.ini or SetSettingsFOVRange().
	/// \return false without config.ini, with an unusable range in it or after ResetSettingsFOVRange().
	public static native func IsSettingsFOVRangeConfigured() -> Bool

	/// Get the lowest display FOV of the slider in the Graphics settings.
	/// \return Display FOV, or -1 if the settings are not available yet.
	public static native func GetSettingsFOVMin() -> Float

	/// Get the highest display FOV of the slider in the Graphics settings.
	/// \return Display FOV, or -1 if the settings are not available yet.
	public static native func GetSettingsFOVMax() -> Float

	/// Internal, called by FovControlSettingsListener for every change in /graphics/basic.
	/// \param varName Name of the changed var.
	/// \param reason ConfigChangeReason as a number.
	/// \return true if a confirmed FOV was remembered in config.ini.
	public static native func OnSettingsVarModified(varName: CName, reason: Int32) -> Bool

	/// Tell whether a braindance runs, in playback or in the editing mode.
	/// \return true during a braindance.
	public static native func IsBraindanceActive() -> Bool

	/// Get the camera a braindance plays back through. In the editing mode the free camera is the
	/// player's FPP camera instead, which FovControlOwner.BD() returns in that case.
	/// \return The playback camera, or null outside braindance playback.
	public static native func GetBraindanceCamera() -> ref<CameraComponent>

	/// Internal, called by FovControlBraindanceSystem whenever the Braindance blackboard changes.
	/// \param active Whether a braindance runs.
	/// \param firstPerson Whether it plays back in first person.
	public static native func OnBraindanceStateChanged(active: Bool, firstPerson: Bool)

	/// Get the plugin version.
	/// \return Version string, e.g. "2.50.1".
	public static native func Version() -> String

	/// Create a per-mod handle for an owner ID. This is the recommended way to use an ID,
	/// because the handle and its camera objects pass it to every call by themselves.
	/// \param id Owner ID, usually the mod name.
	/// \return New handle, see FovControlOwner.
	public static func Init(id: String) -> ref<FovControlOwner> = FovControlOwner.Create(id);
}

/// Per-mod handle that carries a fixed owner ID. Create it once with FovControl.Init() and use it
/// for lock calls and for camera objects, so the ID does not have to be passed to every call. Each
/// mod keeps its own handle, the handles of other mods are not affected.
public class FovControlOwner extends IScriptable {
	private let m_id: String;

	/// Create a handle for an owner ID.
	/// \param id Owner ID, usually the mod name. An empty ID becomes "Default".
	/// \return New handle.
	public static func Create(id: String) -> ref<FovControlOwner> {
		let handle = new FovControlOwner();
		handle.m_id = StrLen(id) > 0 ? id : "Default";
		return handle;
	}

	/// Get the owner ID of this handle.
	/// \return The ID passed to FovControl.Init().
	public func GetId() -> String = this.m_id;

	/// Check whether this owner currently holds the lock.
	/// \return true if the ID is among the lock owners.
	public func HoldsLock() -> Bool {
		let owners = FovControl.GetLockOwners();
		return ArrayContains(owners, this.m_id);
	}

	/// Same as FovControl.Lock() with this handle's ID.
	public func Lock() -> Bool = FovControl.Lock(this.m_id);

	/// Same as FovControl.Unlock() with this handle's ID.
	public func Unlock() -> Bool = FovControl.Unlock(this.m_id);

	/// Same as FovControl.ToggleLock() with this handle's ID.
	public func ToggleLock() -> Bool = FovControl.ToggleLock(this.m_id);

	/// Get the player's FPP camera. The component is looked up on every
	/// call, so the object keeps working after a save is loaded.
	/// \return Camera object that uses this handle's ID.
	public func FPP() -> ref<FovControlCamera> = FovControlCamera.Create(this.m_id, 1, null);

	/// Get the player's vehicle TPP camera, looked up on every call. It is only found with Codeware.
	/// \return Camera object that uses this handle's ID.
	public func TPP() -> ref<FovControlCamera> = FovControlCamera.Create(this.m_id, 2, null);

	/// Get the camera of a running braindance, looked up on every call. During playback this is the
	/// recording's camera, in the editing mode the free camera.
	/// \return Camera object that uses this handle's ID.
	public func BD() -> ref<FovControlCamera> = FovControlCamera.Create(this.m_id, 3, null);

	/// Wrap any camera component.
	/// \param comp Camera component.
	/// \return Camera object that uses this handle's ID.
	public func Camera(comp: ref<CameraComponent>) -> ref<FovControlCamera> = FovControlCamera.Create(this.m_id, 0, comp);
}

/// Camera bound to an owner ID, created by FovControlOwner.FPP(), TPP(), BD() or Camera().
/// Every method calls the FovControl native of the same name with the camera and the ID.
/// Without a camera, the getters return -1 and the other methods return false.
public class FovControlCamera extends IScriptable {
	private let m_id: String;
	private let m_kind: Int32;
	private let m_comp: wref<CameraComponent>;

	/// Create a camera object.
	/// \param id Owner ID.
	/// \param kind 0 for a fixed component, 1 for the player's FPP camera, 2 for the vehicle TPP camera,
	///        3 for the braindance camera.
	/// \param comp Fixed component, only used with kind 0.
	/// \return New camera object.
	public static func Create(id: String, kind: Int32, comp: ref<CameraComponent>) -> ref<FovControlCamera> {
		let cam = new FovControlCamera();
		cam.m_id = id;
		cam.m_kind = kind;
		cam.m_comp = comp;
		return cam;
	}

	/// Get the camera component this object stands for.
	/// \return The component, or null if there is none right now.
	public func GetComponent() -> ref<CameraComponent> {
		if this.m_kind == 0 {
			return this.m_comp;
		}

		let player = GetPlayer(GetGameInstance());
		if !IsDefined(player) {
			return null;
		}

		if this.m_kind == 1 {
			return player.GetFPPCameraComponent();
		}

		if this.m_kind == 3 {
			if !FovControl.IsBraindanceActive() {
				return null;
			}
			let playback = FovControl.GetBraindanceCamera();
			return IsDefined(playback) ? playback : player.GetFPPCameraComponent();
		}

		return FovControlFindTPPCamera(player);
	}

	/// Get the owner ID this camera uses.
	/// \return The owner ID.
	public func GetId() -> String = this.m_id;

	/// Same as CameraComponent.GetFOV().
	/// \return Internal FOV, or -1 without a camera.
	public func GetFOV() -> Float {
		let comp = this.GetComponent();
		return IsDefined(comp) ? comp.GetFOV() : -1.0;
	}

	/// Same as CameraComponent.SetFOV(). Not shown while locked.
	/// \param fov Internal FOV.
	/// \return false without a camera.
	public func SetFOV(fov: Float) -> Bool {
		let comp = this.GetComponent();
		if !IsDefined(comp) {
			return false;
		}
		comp.SetFOV(fov);
		return true;
	}

	/// Same as FovControl.GetDisplayFOV().
	public func GetDisplayFOV() -> Float = FovControl.GetDisplayFOV(this.GetComponent());

	/// Same as FovControl.SetDisplayFOV().
	public func SetDisplayFOV(displayFov: Float) -> Bool = FovControl.SetDisplayFOV(this.GetComponent(), displayFov);

	/// Same as FovControl.ForceFOV() with this camera's ID.
	public func ForceFOV(fov: Float) -> Bool = FovControl.ForceFOV(this.GetComponent(), fov, this.m_id);

	/// Same as FovControl.ForceDisplayFOV() with this camera's ID.
	public func ForceDisplayFOV(displayFov: Float) -> Bool = FovControl.ForceDisplayFOV(this.GetComponent(), displayFov, this.m_id);

	/// Same as FovControl.GetLockedFOV().
	public func GetLockedFOV() -> Float = FovControl.GetLockedFOV(this.GetComponent());

	/// Same as FovControl.GetLockedDisplayFOV().
	public func GetLockedDisplayFOV() -> Float = FovControl.GetLockedDisplayFOV(this.GetComponent());

	/// Same as FovControl.GetRequestedFOV().
	public func GetRequestedFOV() -> Float = FovControl.GetRequestedFOV(this.GetComponent());

	/// Same as FovControl.GetRequestedDisplayFOV().
	public func GetRequestedDisplayFOV() -> Float = FovControl.GetRequestedDisplayFOV(this.GetComponent());

	/// Same as FovControl.GetSuppressedFOV().
	public func GetSuppressedFOV() -> Float = FovControl.GetSuppressedFOV(this.GetComponent());

	/// Same as FovControl.GetSuppressedDisplayFOV().
	public func GetSuppressedDisplayFOV() -> Float = FovControl.GetSuppressedDisplayFOV(this.GetComponent());

	/// Same as FovControl.GetCameraOverrideWeight().
	public func GetCameraOverrideWeight() -> Float = FovControl.GetCameraOverrideWeight(this.GetComponent());

	/// Same as FovControl.ResetCameraOverride().
	public func ResetCameraOverride() -> Bool = FovControl.ResetCameraOverride(this.GetComponent());

	/// Deprecated, use ForceFOV() or ForceDisplayFOV() instead. Same as CameraComponent.PendingSetFOV()
	/// with this camera's ID.
	/// \return false without a camera, otherwise see CameraComponent.PendingSetFOV().
	public func PendingSetFOV() -> Bool {
		let comp = this.GetComponent();
		return IsDefined(comp) ? comp.PendingSetFOV(this.m_id) : false;
	}

	/// Same as CameraComponent.IsPendingSchedulerActive().
	/// \return false without a camera.
	public func IsPendingSchedulerActive() -> Bool {
		let comp = this.GetComponent();
		return IsDefined(comp) ? comp.IsPendingSchedulerActive() : false;
	}
}

/// Remembers the FOV from the Graphics settings in config.ini whenever the player confirms a change.
/// The plugin creates and registers it once a slider range is configured, it is not meant for mods.
public class FovControlSettingsListener extends ConfigVarListener {
	protected cb func OnVarModified(groupPath: CName, varName: CName, varType: ConfigVarType, reason: ConfigChangeReason) {
		FovControl.OnSettingsVarModified(varName, EnumInt(reason));
	}
}

/// Reports the braindance state from the Braindance blackboard to the plugin, so the lock and
/// FovControlOwner.BD() know when the recording's camera is the one on screen. Not meant for mods.
public class FovControlBraindanceSystem extends ScriptableSystem {
	private let m_activeListener: ref<CallbackHandle>;
	private let m_firstPersonListener: ref<CallbackHandle>;

	private func OnAttach() -> Void {
		let def = GetAllBlackboardDefs().Braindance;
		let board = GameInstance.GetBlackboardSystem(this.GetGameInstance()).Get(def);
		this.m_activeListener = board.RegisterListenerBool(def.IsActive, this, n"OnStateChanged");
		this.m_firstPersonListener = board.RegisterListenerBool(def.IsFPP, this, n"OnStateChanged");
		this.Report();
	}

	private func OnDetach() -> Void {
		let def = GetAllBlackboardDefs().Braindance;
		let board = GameInstance.GetBlackboardSystem(this.GetGameInstance()).Get(def);
		board.UnregisterListenerBool(def.IsActive, this.m_activeListener);
		board.UnregisterListenerBool(def.IsFPP, this.m_firstPersonListener);
		FovControl.OnBraindanceStateChanged(false, false);
	}

	protected cb func OnStateChanged(value: Bool) -> Bool {
		this.Report();
	}

	/// Pass the current state of both blackboard values to the plugin.
	private func Report() -> Void {
		let def = GetAllBlackboardDefs().Braindance;
		let board = GameInstance.GetBlackboardSystem(this.GetGameInstance()).Get(def);
		FovControl.OnBraindanceStateChanged(board.GetBool(def.IsActive), board.GetBool(def.IsFPP));
	}
}

/// Find the player's vehicle TPP camera for FovControlCamera.
/// \param player Player puppet.
/// \return The vehicle TPP camera, or null.
@if(ModuleExists("Codeware"))
public func FovControlFindTPPCamera(player: ref<PlayerPuppet>) -> ref<CameraComponent> = player.GetTPPCameraComponent();

/// Without Codeware the player's components cannot be enumerated, so there is no TPP camera.
@if(!ModuleExists("Codeware"))
public func FovControlFindTPPCamera(player: ref<PlayerPuppet>) -> ref<CameraComponent> = null;

/// Same as FovControl.GetDisplayFOV(this).
@addMethod(CameraComponent)
public func GetDisplayFOV() -> Float = FovControl.GetDisplayFOV(this);

/// Same as FovControl.SetDisplayFOV(this, displayFov).
@addMethod(CameraComponent)
public func SetDisplayFOV(displayFov: Float) -> Void {
	FovControl.SetDisplayFOV(this, displayFov);
}

/// Same as FovControl.ForceFOV(this, fov, id).
@addMethod(CameraComponent)
public func ForceFOV(fov: Float, opt id: String) -> Bool = FovControl.ForceFOV(this, fov, id);

/// Same as FovControl.ForceDisplayFOV(this, displayFov, id).
@addMethod(CameraComponent)
public func ForceDisplayFOV(displayFov: Float, opt id: String) -> Bool = FovControl.ForceDisplayFOV(this, displayFov, id);

/// Same as FovControl.GetLockedFOV(this).
@addMethod(CameraComponent)
public func GetLockedFOV() -> Float = FovControl.GetLockedFOV(this);

/// Same as FovControl.GetLockedDisplayFOV(this).
@addMethod(CameraComponent)
public func GetLockedDisplayFOV() -> Float = FovControl.GetLockedDisplayFOV(this);

/// Same as FovControl.GetRequestedFOV(this).
@addMethod(CameraComponent)
public func GetRequestedFOV() -> Float = FovControl.GetRequestedFOV(this);

/// Same as FovControl.GetRequestedDisplayFOV(this).
@addMethod(CameraComponent)
public func GetRequestedDisplayFOV() -> Float = FovControl.GetRequestedDisplayFOV(this);

/// Same as FovControl.GetSuppressedFOV(this).
@addMethod(CameraComponent)
public func GetSuppressedFOV() -> Float = FovControl.GetSuppressedFOV(this);

/// Same as FovControl.GetSuppressedDisplayFOV(this).
@addMethod(CameraComponent)
public func GetSuppressedDisplayFOV() -> Float = FovControl.GetSuppressedDisplayFOV(this);

/// Same as FovControl.GetCameraOverrideWeight(this).
@addMethod(CameraComponent)
public func GetCameraOverrideWeight() -> Float = FovControl.GetCameraOverrideWeight(this);

/// Same as FovControl.ResetCameraOverride(this).
@addMethod(CameraComponent)
public func ResetCameraOverride() -> Bool = FovControl.ResetCameraOverride(this);

/// Cached vehicle TPP camera of the player, filled by GetTPPCameraComponent().
@if(ModuleExists("Codeware"))
@addField(PlayerPuppet)
private let m_tppCamComp: wref<vehicleTPPCameraComponent>;

/// Find the player's vehicle TPP camera, the counterpart to GetFPPCameraComponent().
/// Needs Codeware to enumerate the player's components.
/// \return The vehicle TPP camera, or null if the player has none.
@if(ModuleExists("Codeware"))
@addMethod(PlayerPuppet)
public func GetTPPCameraComponent() -> wref<vehicleTPPCameraComponent>
{
	if IsDefined(this.m_tppCamComp) {
		return this.m_tppCamComp;
	}
	let comps = this.GetComponents();
	for comp in comps {
		let tpp = comp as vehicleTPPCameraComponent;
		if IsDefined(tpp) {
			this.m_tppCamComp = tpp;
			return tpp;
		}
	}
	return null;
}

/// Get the vehicle TPP camera from a vehicle. The camera belongs to the player,
/// so this is the same as GetPlayer().GetTPPCameraComponent(). Needs Codeware.
/// \return The vehicle TPP camera, or null if there is no player.
@if(ModuleExists("Codeware"))
@addMethod(VehicleComponent)
public func GetCameraComponent() -> wref<vehicleTPPCameraComponent> {
	let player = GetPlayer(this.GetVehicle().GetGame());
	if !IsDefined(player) {
		return null;
	}
	return player.GetTPPCameraComponent();
}

/// Delay callback that drives FovControlScheduler.
/// The scheduler reference is cleared when it stops.
public class FovControlSchedulerTick extends DelayCallback {
	public let m_scheduler: ref<FovControlScheduler>;

	/// Called by the delay system, forwards to FovControlScheduler.Tick().
	public func Call() -> Void {
		if IsDefined(this.m_scheduler) {
			this.m_scheduler.Tick();
		}
	}
}

/// Backend of the deprecated PendingSetFOV(). It releases the lock of one owner, waits until
/// the FOV stays the same for one tick of 0.1 seconds and then locks again under the same owner.
public class FovControlScheduler extends IScriptable {
	private let m_id: String;
	private let m_camComp: wref<CameraComponent>;
	private let m_lastFov: Float;
	private let m_active: Bool;
	private let m_callback: ref<FovControlSchedulerTick>;

	/// Check whether the unlock window is open.
	/// \return true while the scheduler waits for the FOV to settle.
	public func IsActive() -> Bool {
		return this.m_active;
	}

	/// Check whether this scheduler watches a camera.
	/// \param comp Camera component.
	/// \return true if comp is the watched camera.
	public func IsFor(comp: ref<CameraComponent>) -> Bool {
		let own: ref<CameraComponent> = this.m_camComp;
		return IsDefined(own) && own == comp;
	}

	/// Open the unlock window for a camera.
	/// \param camComp Camera whose FOV is watched.
	/// \param id Owner ID that is released and locked again, an empty ID becomes "Default".
	/// \return false unless the owner is the only lock owner
	///         and the gate is open, or if the unlock failed.
	public func Start(camComp: wref<CameraComponent>, id: String) -> Bool {
		if !IsDefined(camComp) {
			return false;
		}

		if !FovControl.IsPatchingAllowed() {
			return false;
		}

		// Unlock() and Lock() below act on this owner only. With any other owner
		// present, the unlock would release nothing and the relock would block it.
		this.m_id = StrLen(id) > 0 ? id : "Default";
		let owners = FovControl.GetLockOwners();
		if ArraySize(owners) != 1 || !Equals(owners[0], this.m_id) {
			return false;
		}

		this.m_camComp = camComp;
		this.m_active = true;
		this.m_lastFov = -1.0;

		if !IsDefined(this.m_callback) {
			this.m_callback = new FovControlSchedulerTick();
		}
		this.m_callback.m_scheduler = this;

		if !FovControl.Unlock(this.m_id) {
			this.Stop();
			return false;
		}

		this.Schedule();
		return true;
	}

	/// End the window without locking and detach the callback.
	private func Stop() -> Void {
		this.m_active = false;
		if IsDefined(this.m_callback) {
			this.m_callback.m_scheduler = null;
		}
	}

	/// Queue the next tick in 0.1 seconds. Stops
	/// if the delay system is not available.
	private func Schedule() -> Void {
		if !this.m_active {
			return;
		}

		let ds = GameInstance.GetDelaySystem(GetGameInstance());
		if !IsDefined(ds) {
			this.Stop();
			return;
		}

		ds.DelayCallback(this.m_callback, 0.1, false);
	}

	/// Compare the FOV with the last tick. While it still changes,
	/// wait another tick. Once it is stable, lock again and stop.
	public func Tick() -> Void {
		if !this.m_active {
			return;
		}

		if !IsDefined(this.m_camComp) || !FovControl.IsPatchingAllowed() {
			this.Stop();
			return;
		}

		let current: Float = this.m_camComp.GetFOV();
		if AbsF(current - this.m_lastFov) > 0.00001 {
			this.m_lastFov = current;
			this.Schedule();
			return;
		}

		if !FovControl.Lock(this.m_id) {
			return;
		}

		this.Stop();
	}
}

/// Keeps the open PendingSetFOV() windows, one scheduler per camera. The game creates every
/// ScriptableSystem by itself, so no field has to be added to the engine's CameraComponent.
public class FovControlSystem extends ScriptableSystem {
	private let m_schedulers: array<ref<FovControlScheduler>>;

	/// Get the system of the current game instance.
	/// \return The system, or null if it is not available.
	public static func Get() -> ref<FovControlSystem> {
		let container = GameInstance.GetScriptableSystemsContainer(GetGameInstance());
		return IsDefined(container) ? container.Get(n"FovControlSystem") as FovControlSystem : null;
	}

	/// Find the open window of a camera.
	/// \param comp Camera component.
	/// \return The active scheduler, or null if there is none.
	public func Find(comp: ref<CameraComponent>) -> ref<FovControlScheduler> {
		for scheduler in this.m_schedulers {
			if scheduler.IsActive() && scheduler.IsFor(comp) {
				return scheduler;
			}
		}
		return null;
	}

	/// Open a window on a camera, unless one is already open there.
	/// \param comp Camera component.
	/// \param id Owner ID, an empty ID becomes "Default".
	/// \return true if the window was opened.
	public func Open(comp: ref<CameraComponent>, id: String) -> Bool {
		let active: array<ref<FovControlScheduler>>;
		for scheduler in this.m_schedulers {
			if scheduler.IsActive() {
				ArrayPush(active, scheduler);
			}
		}
		this.m_schedulers = active;

		if IsDefined(this.Find(comp)) {
			return false;
		}

		let scheduler = new FovControlScheduler();
		if !scheduler.Start(comp, id) {
			return false;
		}

		ArrayPush(this.m_schedulers, scheduler);
		return true;
	}
}

/// Check whether a PendingSetFOV() window is open on this camera.
/// \return true while the window is open.
@addMethod(CameraComponent)
public func IsPendingSchedulerActive() -> Bool {
	let system = FovControlSystem.Get();
	return IsDefined(system) && IsDefined(system.Find(this));
}

/// Deprecated, use ForceFOV() or ForceDisplayFOV() instead. Opens a short unlock window so that a
/// following SetFOV() can apply, then locks again. Scenes can override the FOV during the window.
/// \param id Owner ID whose lock is released and taken again, defaults to "Default".
/// \return false if a window is already open, unless the owner
///         is the only lock owner, or if the gate is closed.
@addMethod(CameraComponent)
public func PendingSetFOV(opt id: String) -> Bool {
	let system = FovControlSystem.Get();
	return IsDefined(system) && system.Open(this, id);
}

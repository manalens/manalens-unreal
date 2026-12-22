// Copyright (c) 2026 Manalens. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "ManalensHangWatchdog.h"
#include "ManalensTypes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

MANALENS_API DECLARE_LOG_CATEGORY_EXTERN(LogManalens, Log, All);

/**
 * Device details (P-2893, exact since P-3030), as the engine gives them.
 * FManalensClient::Init() reads them once with ReadDeviceDetails and sends the
 * same values on every event as context.screen, context.system, and
 * context.app.engine_version (sdks/SPEC.md "Device details"). Device facts
 * only: no serial numbers, no hardware or advertising IDs, no MAC addresses.
 * A value of 0 or an empty string is not known and is not sent.
 */
struct MANALENS_API FManalensDeviceDetails
{
	/** The primary screen (monitor) size in pixels. 0: no display (a dedicated server or a headless run). */
	int32 ScreenWidth = 0;
	int32 ScreenHeight = 0;
	/** The screen DPI: FPlatformApplicationMisc::GetDPIScaleFactorAtPoint() on the primary screen x 96. */
	int32 Dpi = 0;
	/** The refresh rate in Hz of the primary screen size (RHIGetAvailableResolutions). Sent with at most two decimals. */
	double RefreshRate = 0.0;
	/** The OS family for the OS version rules: "windows", "macos", "linux", or another name. */
	FString OsPlatform;
	/** FPlatformMisc::GetOSVersion() (on Linux the kernel version). Init() sends the numeric version (see FManalensClient::OsVersionOf). */
	FString OsVersion;
	/** The CPU model name: FPlatformMisc::GetCPUBrand(). */
	FString Cpu;
	/** x64, x86, arm64, arm, or other (the PLATFORM_CPU_* macros). Another value is not sent. */
	FString CpuArch;
	/** Logical processors: FPlatformMisc::NumberOfCoresIncludingHyperthreads(). */
	int32 CpuCores = 0;
	/** Physical memory in bytes: FPlatformMemory::GetConstants().TotalPhysical. Sent as memory_mb (1 MB = 1048576 bytes). */
	uint64 MemoryBytes = 0;
	/** The GPU model name: GRHIAdapterName. Empty without graphics (NullRHI, a dedicated server). */
	FString Gpu;
	/** The GPU driver version: GRHIAdapterUserDriverVersion. */
	FString GpuDriver;
	/** Dedicated video memory in bytes, when the RHI gives it (RHIGetTextureMemoryStats). Sent as vram_mb. */
	uint64 VramBytes = 0;
	/** d3d11, d3d12, vulkan, metal, opengl, opengles, or other (see FManalensClient::GraphicsApiOf). Another value is not sent. */
	FString GraphicsApi;
	/** The device model on Android and iOS (FPlatformMisc::GetDeviceMakeAndModel() without the make). Empty on desktop. */
	FString DeviceModel;
	/** context.app.engine_version: FEngineVersion::Current() as major.minor.patch, for example 5.4.4. */
	FString EngineVersion;
};

/** Options of the client. UManalensSubsystem fills them from the project settings. */
struct MANALENS_API FManalensConfig
{
	/** The project Publishable key (mana_pk_...). A Secret key or an API key is refused. */
	FString PublishableKey;
	/** The Manalens ingest URL, without /v0/events. */
	FString Endpoint;
	/** The API URL of LinkSteamTicket(). Empty: the Endpoint with an events. host changed to api. (https://events.manalens.dev gives https://api.manalens.dev); another endpoint is used as it is. */
	FString ApiEndpoint;
	FString AppVersion;
	FString Build;
	/**
	 * steam, itch, epic, gog, app_store, play, psn, xbox, nintendo, other, or
	 * empty. Empty: steam when ReadStoreAppId gives the Steam App ID (P-2978).
	 * A value here wins.
	 */
	FString Storefront;
	/**
	 * The store's app ID of this build (P-2905): 1 to 10 digits, for example the
	 * Steam App ID "1234560". A Steam demo has its own App ID, so Manalens can
	 * tell the demo from the full game. Sent as context.app.store_app_id. Empty:
	 * the value of ReadStoreAppId (UManalensSubsystem: the Steam Online
	 * Subsystem). A value here wins. Another value is ignored with a warning.
	 */
	FString StoreAppId;
	/** true: no events and no stored ID until SetConsent(true). */
	bool bConsentRequired = false;
	bool bDebug = false;
	double FlushIntervalSeconds = 10.0;
	/** Send when this many events are queued. Also the batch size (at most 50). */
	int32 FlushAt = 20;
	int32 MaxQueue = 1000;
	int32 MaxAutoErrorsPerSession = 50;
	/**
	 * Steam Link: verify the Steam account once per launch, after consent, with a
	 * ticket from RequestSteamTicket (UManalensSubsystem: the Steam Online
	 * Subsystem). The client asks for it SteamLinkDelaySeconds after the first
	 * accepted event batch of the launch, so the install's events are stored
	 * before the link (Manalens merges installs only then). Off by default.
	 */
	bool bSteamLink = false;
	/** Folder for the state, the queue, and the opt-out marker. Empty: Saved/Manalens. */
	FString StorageDir;
	/** Empty: the platform of this build (PLATFORM_* macros). Else one of Platforms(). */
	FString Platform;
	/** Empty: the current culture, for example en-US. */
	FString Locale;
	/** Minutes from UTC (480 for UTC+8). MAX_int32: read the system clock. Out of -720 to 840: not sent. */
	int32 UtcOffsetMinutes = MAX_int32;
	/**
	 * true in a Play in Editor run (UManalensSubsystem: GIsEditor). Such a run
	 * sends no game_updated and does not change the stored app version and
	 * build, so an editor session does not count as an update.
	 */
	bool bPlayInEditor = false;
	/** true in a dedicated server (UManalensSubsystem: IsRunningDedicatedServer()). */
	bool bServerBuild = false;
	/**
	 * A dedicated server is not a player. false (default): on a server build the
	 * client sends no game_open, session_start, session_end, or game_crash,
	 * so the server does not count as an install or a session. Track() and
	 * Identify() still work. true: a server build sends them as a client does.
	 */
	bool bTrackServerBuilds = false;
	/**
	 * Crash stacks (sdks/SPEC.md, P-2831). At the next launch on Windows, macOS,
	 * and Linux, add the crash data that the engine wrote for the crashed run
	 * (CrashContext.runtime-xml in a crash folder) to game_crash.
	 */
	bool bCaptureCrashStacks = true;
	/**
	 * Folders that hold crash folders (each with CrashContext.runtime-xml).
	 * Empty: none. UManalensSubsystem sets Saved/Crashes of the project and the
	 * engine user folder (macOS writes there).
	 */
	TArray<FString> CrashDirs;
	/** The project name in CrashContext GameName (UE-<name>). Empty: any. */
	FString CrashGameName;
	/**
	 * Hang detection (P-2833): an error with error_type game_hang when one frame
	 * takes longer than this many seconds (the game thread is stuck). 0 turns it
	 * off; other values are clamped to 1 to 60. Not on a quiet server build.
	 */
	double HangThresholdSeconds = 5.0;
	/**
	 * true: run the hang watchdog on its own thread (UManalensSubsystem).
	 * false (tests): call CheckHang() to run one check.
	 */
	bool bHangWatchdogThread = false;
};

/** The result of one HTTP request. Status 0 is a network error. */
struct FManalensHttpResult
{
	int32 Status = 0;
	FString RetryAfter;
	FString Body;
};

/**
 * The answer of the Google Play Install Referrer API (P-3032, sdks/SPEC.md
 * "Android install referrer"). The Android glue (Manalens_UPL.xml and
 * ManalensAndroid.cpp) fills it from InstallReferrerClient; tests fake it.
 */
struct MANALENS_API FManalensInstallReferrer
{
	/** InstallReferrerClient.InstallReferrerResponse codes. */
	static constexpr int32 Ok = 0;
	static constexpr int32 ServiceUnavailable = 1;
	static constexpr int32 FeatureNotSupported = 2;
	static constexpr int32 DeveloperError = 3;
	static constexpr int32 ServiceDisconnected = -1;
	/** Not a Play code: the glue could not ask (no Java method, an exception). Tried again at the next launch. */
	static constexpr int32 NoAnswer = -100;

	/** Ok: the values are set. FeatureNotSupported, DeveloperError: never asked again. Another code: asked again at the next launch. */
	int32 ResponseCode = NoAnswer;
	/** ReferrerDetails.getInstallReferrer(), for example utm_source=google-play&utm_medium=organic. */
	FString Referrer;
	/** ReferrerDetails.getReferrerClickTimestampSeconds(); 0: not known. */
	int64 ReferrerClickSeconds = 0;
	/** ReferrerDetails.getInstallBeginTimestampSeconds(); 0: not known. */
	int64 InstallBeginSeconds = 0;
};

using FManalensSendDone = TFunction<void(const FManalensHttpResult&)>;
using FManalensTransport = TFunction<void(const FString& Url, const TArray<TPair<FString, FString>>& Headers, const FString& Body, FManalensSendDone Done)>;

/** What to do with a batch after a response. */
enum class EManalensSendOutcome : uint8
{
	/** 2xx: the batch is stored. */
	Sent,
	/** Network error, 5xx, 408, or 429: keep the batch, back off, and send it again with the same message_id values. */
	Retry,
	/** Another 4xx: the same batch would be refused again, so drop it. */
	Drop,
	/**
	 * 413: the batch is too large. With more than 1 event, keep the events and
	 * send again at once with half the batch (no backoff, not a failure). With
	 * 1 event, drop it as Drop does.
	 */
	Split,
};

/**
 * The Manalens client: identity, sessions, the offline queue, consent, errors,
 * and sending. It has no UObject and no engine state, so the automation tests
 * drive it with a fake clock, fake IDs, and a fake transport. Use it on the
 * game thread only. Games use UManalensSubsystem.
 */
class MANALENS_API FManalensClient
{
public:
	static constexpr const TCHAR* LibraryName = TEXT("Manalens Unreal SDK");
	static constexpr const TCHAR* LibraryVersion = TEXT("0.16.0");
	/** The source of an error: a Track Error call, or an automatic capture. */
	static constexpr const TCHAR* SourceManual = TEXT("manual");
	static constexpr const TCHAR* SourceAuto = TEXT("auto");
	static constexpr double SessionTimeoutSeconds = 30.0 * 60.0;
	static constexpr double SessionMaxAgeSeconds = 24.0 * 60.0 * 60.0;
	/** The collector accepts app events up to 7 days old. Keep 1 hour of margin for clock skew. */
	static constexpr double MaxEventAgeSeconds = 7.0 * 24.0 * 3600.0 - 3600.0;
	static constexpr double MaxBackoffSeconds = 300.0;
	static constexpr int32 MaxBatch = 50;
	static constexpr int32 MaxPropertyKeys = 50;
	static constexpr int32 MaxPropertyBytes = 8 * 1024;
	static constexpr int32 MaxString = 1024;
	static constexpr int32 Breadcrumbs = 20;
	/** How many queued events GetRecentEvents() keeps (as RecentCount in the Unity SDK). */
	static constexpr int32 RecentCount = 20;
	/** Error limits (as the Godot and Unity SDKs): one fingerprint at most once a second, at most 20 errors in 10 seconds. */
	static constexpr double ErrorDedupeSeconds = 1.0;
	static constexpr double ErrorWindowSeconds = 10.0;
	static constexpr int32 ErrorWindowMax = 20;
	static constexpr const TCHAR* CrossDomainParam = TEXT("mn_aid");
	static constexpr const TCHAR* StateFileName = TEXT("manalens_state.json");
	/** Android install referrer (P-3032): the event, and its key in the state file ("sent" or "unavailable": never asked again). */
	static constexpr const TCHAR* InstallReferrerEvent = TEXT("install_referrer");
	static constexpr const TCHAR* InstallReferrerStateKey = TEXT("install_referrer");
	/**
	 * game_updated (P-2978): sent at launch, after game_open, when the app version
	 * or the build differs from the stored values of the last launch. The state
	 * file keeps the values of the last launch under these keys.
	 */
	static constexpr const TCHAR* GameUpdatedEvent = TEXT("game_updated");
	static constexpr const TCHAR* LastAppVersionStateKey = TEXT("last_app_version");
	static constexpr const TCHAR* LastBuildStateKey = TEXT("last_build");
	static constexpr const TCHAR* QueueFileName = TEXT("manalens_queue.txt");
	static constexpr const TCHAR* OptOutFileName = TEXT("manalens_optout");
	/**
	 * The hang that the watchdog thread saw while the game thread was stuck
	 * (P-2833). The game thread sends it when it recovers; when the game was
	 * killed during the hang, the next launch sends it.
	 */
	static constexpr const TCHAR* HangFileName = TEXT("manalens_hang.json");
	static constexpr const TCHAR* HangErrorType = TEXT("game_hang");
	/** LinkSteamTicket(): the identity of the Steam Web API ticket. The server accepts only this one. */
	static constexpr const TCHAR* SteamTicketIdentity = TEXT("manalens");
	/** LinkSteamTicket() waits for a 429 Retry-After of at most this many seconds, once. */
	static constexpr double LinkMaxRetryAfterSeconds = 60.0;
	/** bSteamLink: the link starts this many seconds after the first accepted batch of the launch. */
	static constexpr double SteamLinkDelaySeconds = 20.0;
	/** bSteamLink: tries to get a ticket (Steam may start after the plugin), one every SteamLinkRetrySeconds. */
	static constexpr int32 SteamLinkTries = 6;
	static constexpr double SteamLinkRetrySeconds = 10.0;
	/** Device details (P-3030): the limits of the collector (sdks/SPEC.md "Device details"). */
	static constexpr int32 GpuMaxLength = 128;
	static constexpr int32 CpuMaxLength = 128;
	static constexpr int32 GpuDriverMaxLength = 64;
	static constexpr int32 DeviceModelMaxLength = 64;
	static constexpr int32 EngineVersionMaxLength = 32;
	static constexpr int32 ScreenMaxPixels = 100000;
	static constexpr int32 DpiMax = 10000;
	static constexpr double RefreshRateMax = 1000.0;
	static constexpr int32 CpuCoresMax = 1024;
	static constexpr int64 MemoryMbMax = 16777216;
	static constexpr int64 VramMbMax = 1048576;
	/** Protected traits (P-2814): only a server with the secret key may set them. Traits() does not send them. */
	static const TArray<FString>& ProtectedTraits();
	/**
	 * FPlatformMisc::GetNetworkConnectionType() is None or AirplaneMode. Only
	 * those values count: Unknown (a platform without a network monitor, or an
	 * older engine) and every connected type do not stop a send.
	 */
	static bool EngineReportsNoNetwork();

	FManalensClient();
	~FManalensClient();

	/** Unix seconds. Tests replace it. */
	TFunction<double()> Now;
	/** A new UUID v4. Tests replace it. */
	TFunction<FString()> NewId;
	/** A number in [0, 1) for the backoff jitter. Tests replace it. */
	TFunction<double()> Random;
	/**
	 * True when the engine reliably reports that the device has no network
	 * (P-2853). Empty (default) or false: the client sends as usual.
	 * UManalensSubsystem sets it to EngineReportsNoNetwork(). Called on the game
	 * thread before each send. While it is true the client starts no request,
	 * keeps the events, and does not change the failure counter or the backoff.
	 * When it is false again, the client clears the backoff and sends at the
	 * next tick.
	 */
	TFunction<bool()> IsOffline;
	/** Sends one request. The default uses the engine HTTP module. */
	FManalensTransport Transport;
	/** Events were dropped and will never be sent. Status is the HTTP status of a refusal, or 0 when the SDK dropped them itself. */
	TFunction<void(int32 /*Status*/, int32 /*Dropped*/)> OnSendFailed;
	/** After each response. bOk is false for a network error or a retried status. */
	TFunction<void(int32 /*Sent*/, bool /*bOk*/)> OnFlushed;
	/**
	 * The answer to LinkSteamTicket() (P-2815): bLinked, the HTTP status (0 when no
	 * request was made or the network failed), and the API error code (for example
	 * STEAM_TICKET_INVALID or STEAM_NOT_CONNECTED) or NETWORK_ERROR,
	 * CONSENT_REQUIRED, or IDENTITY_CHANGED. Empty on success.
	 */
	TFunction<void(bool /*bLinked*/, int32 /*Status*/, const FString& /*Code*/)> OnSteamLinked;
	/**
	 * bSteamLink: asks Steam for a Web API ticket with the identity "manalens" and
	 * calls Done once with the ticket as hex, or with an empty string when Steam
	 * gave none (not running, not logged on). Empty function: no Steam, nothing
	 * happens. UManalensSubsystem sets it from the Steam Online Subsystem.
	 */
	TFunction<void(TFunction<void(const FString& /*TicketHex*/)> /*Done*/)> RequestSteamTicket;
	/**
	 * Android install referrer (P-3032): asks Google Play for the install
	 * referrer and calls Done once, on the game thread, with the answer (or
	 * never, when Play does not answer). Update() calls it once per launch,
	 * after consent, until the state file says it was sent or Play does not
	 * support it, and only when the storefront is play or not set.
	 * UManalensSubsystem sets it on Android (Manalens_UPL.xml). Empty
	 * function (other platforms): nothing happens.
	 */
	TFunction<void(TFunction<void(const FManalensInstallReferrer& /*Answer*/)> /*Done*/)> RequestInstallReferrer;
	/**
	 * Gets a copy of each event before it is queued: track events (also error and the
	 * automatic events such as session_start), identify, and traits. Fields: type, event,
	 * properties, traits, user_id, message_id, anonymous_id, session_id, context, ...
	 * Return the event to send (changed or not), or nullptr to drop it. The SDK takes
	 * event, properties, traits, and user_id from the result and keeps the other fields.
	 * When the result changes or removes type, message_id, anonymous_id, session_id, or
	 * context.app, the original event is sent. Errors pass the error limits first.
	 * Events recorded inside the callback are dropped.
	 */
	TFunction<TSharedPtr<FJsonObject>(TSharedPtr<FJsonObject>)> BeforeSend;
	/** A monotonic clock in seconds for the hang watchdog (FPlatformTime::Seconds). Tests replace it. */
	TFunction<double()> MonotonicNow;
	/**
	 * Watchdog thread: the raw stack addresses of the stuck game thread, read
	 * under the watchdog lock (UManalensSubsystem: GameThreadStackAddresses).
	 * Empty function: hangs have no stack.
	 */
	TFunction<TArray<uint64>()> CaptureHangStackAddresses;
	/**
	 * Watchdog thread, outside the watchdog lock: the stack text of the
	 * addresses (UManalensSubsystem: SymbolizeStack).
	 */
	TFunction<FString(const TArray<uint64>&)> SymbolizeHangStack;
	/** Watchdog thread: true while the game thread is stopped on purpose (a debugger or Blueprint breakpoint). */
	TFunction<bool()> IsHangDebuggerPaused;
	/**
	 * Reads an environment variable (FPlatformMisc::GetEnvironmentVariable).
	 * Init() calls it once, for SteamDeck: when it is "1" (Steam sets it on a
	 * Steam Deck), every event has context.app.device "steam_deck". Tests
	 * replace it.
	 */
	TFunction<FString(const FString& /*Name*/)> ReadEnvironment;
	/**
	 * Reads the device details (P-2893, P-3030). Init() calls it once; every
	 * event then has the same context.screen, context.system, and
	 * context.app.engine_version. The default reads the engine
	 * (FManalensClient::ReadEngineDeviceDetails). Tests replace it. Empty
	 * function: no device details.
	 */
	TFunction<FManalensDeviceDetails()> ReadDeviceDetails;
	/**
	 * The device details from the engine. Call it on the game thread after the
	 * RHI started (UManalensSubsystem starts with the game instance, after it).
	 * The screen: the primary display of FDisplayMetrics, the DPI scale there,
	 * and the refresh rate (none on a dedicated server or when the game cannot
	 * render). The system: FPlatformMisc::GetOSVersion() (on Linux the kernel
	 * version), GetCPUBrand(), the PLATFORM_CPU_* macros,
	 * NumberOfCoresIncludingHyperthreads(), FPlatformMemory TotalPhysical, and,
	 * only with a real RHI (not NullRHI), GRHIAdapterName,
	 * GRHIAdapterUserDriverVersion, the dedicated video memory, and
	 * GDynamicRHI->GetName(). On Android and iOS also the device model.
	 */
	static FManalensDeviceDetails ReadEngineDeviceDetails();
	/**
	 * The numeric OS version (sdks/SPEC.md "OS version rules"), or empty when
	 * it does not give a match. The version is the dotted numbers at its start
	 * (after spaces), without the text after them. Platform "windows": the
	 * first three numbers, major.minor.build ("10.0.22631.1.256.64bit" is
	 * "10.0.22631"). Another platform: all of them ("6.5.0-41-generic" is
	 * "6.5.0"). The result must match ^[0-9]{1,6}(\.[0-9]{1,6}){0,3}$, else it
	 * is empty.
	 */
	static FString OsVersionOf(const FString& Platform, const FString& Version);
	/**
	 * context.system.graphics_api of an RHI name (GDynamicRHI->GetName()):
	 * D3D11 d3d11, D3D12 d3d12, Vulkan vulkan, Metal metal, OpenGL opengl (or
	 * opengles when bOpenGlEs: Android), Null or empty: empty (not sent),
	 * another name: other. Case does not matter.
	 */
	static FString GraphicsApiOf(const FString& RhiName, bool bOpenGlEs);
	/** The model of FPlatformMisc::GetDeviceMakeAndModel() ("Google|Pixel 8" is "Pixel 8"): the text after the last |, else all of it. */
	static FString DeviceModelOf(const FString& MakeAndModel);
	/** context.screen, or nullptr when it is not sent. Set once in Init(). */
	const TSharedPtr<FJsonObject>& GetScreenContext() const { return ScreenContext; }
	/** context.system, or nullptr when it is not sent. Set once in Init(). */
	const TSharedPtr<FJsonObject>& GetSystemContext() const { return SystemContext; }

	/** Checks the options and starts. Returns false and logs why when an option is wrong. */
	bool Init(const FManalensConfig& InConfig);

	/** Record a named event with scalar properties (strings, numbers, booleans, or null). */
	void Track(const FString& Event, const TSharedPtr<FJsonObject>& Properties = nullptr);
	/** Attach a known player ID (1 to 255 characters) and traits to this install. */
	void Identify(const FString& UserId, const TSharedPtr<FJsonObject>& Traits = nullptr);
	/**
	 * Set traits on this player, with or without a user ID (P-2814). Before Identify()
	 * they belong to this install's anonymous ID; after it, to the user. Scalars only;
	 * null clears a trait. At most 50 keys and 8 KB. Waits for consent: calls before
	 * consent are merged and sent then. Protected traits (email, itch_user_id,
	 * stripe_customer_id, paddle_customer_id) are not sent (one warning).
	 */
	void Traits(const TSharedPtr<FJsonObject>& Traits);
	/**
	 * Verify the Steam account of this player (P-2815). Pass the bytes of a Steam Web API
	 * ticket made with the identity "manalens" (GetAuthTicketForWebApi("manalens"), 16 to
	 * 2048 bytes). The request goes out from Update() after consent, to ApiEndpoint
	 * /v0/link. The answer comes in OnSteamLinked. A refused ticket is not sent again; a
	 * 429 with Retry-After (60 s or less) is tried once more, but not after
	 * SetConsent(false) or Reset() during the wait.
	 */
	void LinkSteamTicket(const TArray<uint8>& Ticket);
	/** LinkSteamTicket() with the ticket as a hex string (32 to 4096 hex characters). */
	void LinkSteamTicketHex(const FString& TicketHex);
	/** The URL of LinkSteamTicket(). */
	const FString& GetLinkUrl() const { return LinkUrlValue; }
	/** true when a batch of this launch was accepted (2xx) at least SteamLinkDelaySeconds ago: bSteamLink links only then. */
	bool IsSteamLinkReady() const { return FirstBatchAcceptedAt >= 0.0 && Now() >= FirstBatchAcceptedAt + SteamLinkDelaySeconds; }
	/** true while a link waits for Update() or consent, runs, or waits for its retry. */
	bool IsLinking() const { return bLinkInFlight || !PendingLinkTicket.IsEmpty(); }
	/** Record an error event. Extra holds more scalar properties. */
	void TrackError(const FString& Message, const FManalensErrorOptions& Options = FManalensErrorOptions(), const TSharedPtr<FJsonObject>& Extra = nullptr);
	/** An error from the engine log (UE_LOG with Error verbosity). Counts toward MaxAutoErrorsPerSession. */
	void TrackLogError(const FString& Category, const FString& Message, bool bWarning);
	/** true starts the identity and sends game_open. false deletes the ID, the session, and every queued event. */
	void SetConsent(bool bGranted);
	/** Ends the session, clears the user ID, makes a new anonymous ID, and starts a new session. */
	void Reset();
	/** Sends one batch now, unless a request is in flight or the backoff wait is not over. */
	void Flush();
	/** Call often (each frame). Sends on the flush interval and when a send was requested. */
	void Update();
	/** The game lost or got focus (or went to the background). */
	void SetFocused(bool bFocused);
	/** Quit: ends the session, saves, clears the backoff, and starts a send. Then wait for IsSending() to become false. */
	void BeginShutdown();
	/**
	 * Quit, after BeginShutdown(): sends the queue (session_end and any other event) in
	 * batches until it is empty, a send fails, or TimeoutSeconds (MonotonicNow) pass.
	 * Pump runs while a request is in flight: it must let the transport finish (the
	 * subsystem ticks the HTTP manager and sleeps 10 ms). Never blocks longer than the
	 * timeout. Sends nothing without consent or after an opt-out. Returns true when the
	 * queue is empty. Unsent events stay queued; FinishShutdown() saves them to disk.
	 */
	bool FlushBeforeExit(double TimeoutSeconds, const TFunction<void()>& Pump);
	/** A normal exit: marks the saved session as exited (not a crash) and saves the queue. */
	void FinishShutdown();
	/**
	 * Open your website from the game: adds mn_aid=<anonymous ID> to the URL. The web SDK on
	 * your website links the browser to this game install (an alias event), so reports count one
	 * player. Keeps the query and the fragment, and replaces a mn_aid that is already there.
	 * Before consent, or without an anonymous ID, the URL is unchanged.
	 */
	FString GetCrossDomainUrl(const FString& Url);
	/** Change the collector URL. */
	void SetEndpoint(const FString& InEndpoint);
	/** Runs one check of the hang watchdog now (tests; the subsystem runs it on a thread). */
	void CheckHang();
	/**
	 * Any thread: no hang while bPaused is true (a map load). Focus loss needs no
	 * call: SetFocused covers it with its own flag, so one does not clear the
	 * other. A map load that never ends stops this pause after
	 * FManalensHangWatchdog::MapLoadPauseTimeoutSeconds.
	 */
	void SetHangPaused(bool bPaused);
	/** Stops the hang watchdog thread (quit). */
	void StopHangWatchdog();
	/**
	 * The raw return addresses of the game thread, captured from another thread
	 * with FPlatformStackWalk::CaptureThreadStackBackTrace (as the engine's hitch
	 * detector does). Fast: no symbol lookup. Empty when the platform gives none.
	 */
	static TArray<uint64> GameThreadStackAddresses();
	/**
	 * The stack text of addresses: Module!Function [File:Line] frames, cleaned
	 * of home folders, at most 1024 characters. Slow (symbol lookup).
	 */
	static FString SymbolizeStack(const TArray<uint64>& Addresses);

	bool IsInitialized() const { return bInitialized; }
	bool IsIdentityActive() const { return bIdentityActive; }
	bool IsSending() const { return bSending; }
	int32 GetQueueSize() const { return Queue.Num(); }
	double GetBackoffUntil() const { return BackoffUntil; }
	const FString& GetAnonymousId() const { return AnonymousId; }
	const FString& GetSessionId() const { return SessionId; }
	const FString& GetUserId() const { return UserId; }
	const FManalensConfig& GetConfig() const { return Config; }
	/** The JSON of each queued event, oldest first. */
	TArray<FString> GetQueuedEvents() const;
	/** The result of the last send, for example "HTTP 202: 12 events stored". Empty before the first response. */
	const FString& GetLastSendResult() const { return LastSendResult; }
	/** The JSON of the last RecentCount queued events, oldest first, also after they were sent. */
	const TArray<FString>& GetRecentEvents() const { return RecentEvents; }

	// Pure helpers (public for the tests) ------------------------------------

	/** A random RFC 4122 version 4 UUID, lower case. */
	static FString NewUuidV4();
	static bool IsUuidV4(const FString& Value);
	/** Why the value cannot be the Publishable key, or an empty string when it may be one. */
	static FString PublishableKeyRefusal(const FString& Key);
	/** The 8-character base62 CRC32 checksum of prefix and body (packages/shared/src/keys.ts). */
	static FString KeyChecksum(const FString& PrefixAndBody);
	static EManalensSendOutcome ClassifyStatus(int32 Status);
	/** Seconds to wait from a Retry-After header (seconds or an HTTP date). 0 when absent or not valid. */
	static double ParseRetryAfter(const FString& Header, double NowUnix);
	/**
	 * The refused events of an accepted batch (P-2787): the "rejected" count, and
	 * the reason codes of "errors" in OutCodes. 0 when the body has no count. The
	 * count is read from the text, so it works on a body cut at 4096 characters.
	 */
	static int32 ParseRejected(const FString& Body, FString& OutCodes);
	/**
	 * The reason of a refusal in a collector response body: each reason code once
	 * (for example INVALID_EVENT, SESSION_ID_REQUIRED), then the first message.
	 * At most 300 characters. Empty when the body has none.
	 */
	static FString RefusalReason(const FString& Body);
	/**
	 * The text of GetLastSendResult() for one response: Total events were sent,
	 * Stored of them were stored (a 2xx), InBatchLimit is the batch size after a 413.
	 */
	static FString DescribeSend(int32 Status, EManalensSendOutcome Outcome, int32 Total, int32 Stored, int32 InBatchLimit, const FString& Body);
	/** Groups errors as the Godot and Unity SDKs do: 16 hex characters of SHA-1. */
	static FString Fingerprint(const FString& ErrorType, const FString& Message, const FString& File, const FString& Function);
	/** ISO 8601 UTC with milliseconds and Z, for example 2027-01-15T08:00:00.000Z. */
	static FString FormatTimestamp(double Unix);
	/** A JSON number: integers without a fraction, other values with the shortest exact form. */
	static FString FormatNumber(double Value);
	/** The platform of this build: windows, macos, linux, android, ios, ps5, xbox_series, xbox_one, switch, switch2, or other. */
	static FString BuildPlatform();
	/** The platform values that the collector accepts. */
	static const TArray<FString>& Platforms();
	static const TArray<FString>& Storefronts();
	static const TCHAR* SeverityName(EManalensSeverity Severity);
	/**
	 * A captured log line without personal data: home folders become ~, URLs lose
	 * user:pass@, the query, and the fragment, emails become [email], and values
	 * after key=, token=, secret=, password=, authorization:, or bearer, and runs
	 * of 24 or more key characters, become [redacted].
	 */
	static FString CleanLogMessage(const FString& Message);
	static FString CleanLogMessage(const FString& Message, const TArray<FString>& HomeDirs);
	/**
	 * A crash stack frame without personal data: home folders become ~, URLs lose
	 * user:pass@, the query, and the fragment, and emails become [email]. Long
	 * names stay: a C++ symbol is code, not a token.
	 */
	static FString CleanStackFrame(const FString& Frame, const TArray<FString>& HomeDirs);
	/**
	 * The game_crash properties from a CrashContext.runtime-xml (crash stacks):
	 * stack, error_type, message, fingerprint, crash_source, symbolicated.
	 * nullptr when the file is not a crash of this game (another GameName, an
	 * ensure, or a stall). GameName empty: any game.
	 */
	static TSharedPtr<FJsonObject> ParseCrashContext(const FString& Xml, const FString& GameName, const TArray<FString>& HomeDirs);
	/** The collector refuses a whole event with a property string over 1024 characters. */
	static constexpr int32 MaxCrashStack = 1024;
	static constexpr int64 MaxCrashFileBytes = 256 * 1024;
	/** Log categories that are never captured: LogManalens, LogHttp, LogSlate, LogSteamShared, LogOnline*, and LogEOS*. */
	static bool IsSkippedLogCategory(const FString& Category);
	/**
	 * Log categories of editor modules (Blueprint compiler, shader compiler, DDC, source
	 * control, editor tools). The editor runs them in the same process as Play In Editor,
	 * so the log capture skips them in the editor (P-2792). A packaged game has none of them.
	 */
	static bool IsEditorLogCategory(const FString& Category);

private:
	// The store app ID (P-2905) is internal: UManalensSubsystem sets ReadStoreAppId,
	// and the test Manalens.Context.StoreAppId reads the rest. Games set only
	// FManalensConfig::StoreAppId (the Store App ID setting).
	friend class UManalensSubsystem;
	friend class FManalensStoreAppIdTest;
	friend class FManalensStorefrontSteamTest;
	/** context.app.store_app_id: at most this many digits. */
	static constexpr int32 StoreAppIdMaxLength = 10;
	/** ReadStoreAppId: Steam may start after the plugin, so the client reads again every StoreAppIdRetrySeconds, at most this many reads in all. */
	static constexpr int32 StoreAppIdReads = 6;
	static constexpr double StoreAppIdRetrySeconds = 10.0;
	/**
	 * The store's app ID of the running build (P-2905), or empty or "0" when the
	 * store API is not started yet. Used for the App ID when Config.StoreAppId is
	 * empty, and for the storefront when Config.Storefront is empty.
	 * Init() calls it, and Update() again every StoreAppIdRetrySeconds until it
	 * gives a value, at most StoreAppIdReads calls in all. UManalensSubsystem
	 * sets it to IOnlineSubsystem::GetAppId() of the Steam Online Subsystem
	 * (SteamUtils()->GetAppID()). Empty function: no store API. The value is a
	 * Steam App ID: when it gives a valid value and Config.Storefront is empty,
	 * the storefront becomes steam (P-2978), also when Config.StoreAppId is set.
	 */
	TFunction<FString()> ReadStoreAppId;
	/** context.app.store_app_id: Config.StoreAppId, or the value of ReadStoreAppId. Empty: not sent. */
	const FString& GetStoreAppId() const { return StoreAppId; }
	/** true when the text can be context.app.store_app_id: 1 to StoreAppIdMaxLength ASCII digits. */
	static bool IsStoreAppId(const FString& Value);

	struct FQueueEntry
	{
		double At = 0.0;
		FString MessageId;
		FString Json;
	};

	bool IdentityAllowed() const;
	void StartIdentity();
	/** At launch, after game_open: send game_updated when the app version or build changed, then store them (P-2978). */
	void UpdateStoredVersion(bool bFirstOpen);
	void StartSession(double At);
	void EndSession(double At);
	void Touch();
	/** The crash data of the session that started at StartedAt, or nullptr (crash stacks). */
	TSharedPtr<FJsonObject> CrashData(double StartedAt);
	/** Returns false when BeforeSend dropped the event. */
	bool Enqueue(const FString& Type, const FString& Event, const TSharedPtr<FJsonObject>& Properties, double At = -1.0, const TSharedPtr<FJsonObject>& Traits = nullptr, const FString& InMessageId = FString());
	/** Runs BeforeSend on a copy of the envelope. nullptr: drop the event. */
	TSharedPtr<FJsonObject> ApplyBeforeSend(const TSharedRef<FJsonObject>& Envelope);
	void Prune();
	void TrySend();
	/** Asks IsOffline(). On the change back to online, clears the backoff and the failure counter. */
	bool CheckOffline();
	void OnResponse(const FManalensHttpResult& Result, const TSet<FString>& Ids);
	/**
	 * Returns the message_id of the queued error, or an empty string when it was
	 * dropped. At, MessageId, and bTouch are for hangs (P-2833): the time and the
	 * ID that the watchdog saved, and no session activity at the next launch.
	 */
	FString RecordError(const FString& Message, const FManalensErrorOptions& Options, const FString& Source, const TSharedPtr<FJsonObject>& Extra, double At = -1.0, const FString& MessageId = FString(), bool bTouch = true);
	void StartHangWatchdog();
	/** Watchdog thread: writes the hang file. Uses no client state but the storage folder. */
	void SaveHang(const FManalensHangWatchdog::FHang& Hang) const;
	void RecordRecoveredHang(const FManalensHangWatchdog::FHang& Hang);
	/** Next launch: sends the hang that the game never recovered from. Returns its message_id, or empty. */
	FString SendSavedHang();
	/** The text of every game_hang (as the web SDK): the duration of a hang that ended, the threshold of one that never ended. */
	static FString HangMessage(double Seconds);
	bool ErrorAllowed(const FString& FingerprintValue, bool bAuto);
	void ClearErrorHistory();
	TSharedRef<FJsonObject> BuildContext() const;
	TSharedRef<FJsonObject> Fit(const TSharedPtr<FJsonObject>& Values, const TCHAR* Field) const;
	TSharedRef<FJsonObject> Scalars(const TSharedPtr<FJsonObject>& Values) const;
	void RaiseSendFailed(int32 Status, int32 Dropped);
	void SendTraits(const TSharedRef<FJsonObject>& Values);
	void UpdateLink();
	void UpdateSteamLink();
	/** Android install referrer (P-3032): one call of RequestInstallReferrer per launch, when it is wanted. */
	void UpdateInstallReferrer();
	void OnInstallReferrer(const FManalensInstallReferrer& Answer);
	/** Sets ScreenContext and SystemContext from the details: control characters to spaces, trimmed, cut, and only the values the collector accepts. */
	void SetDeviceDetails(const FManalensDeviceDetails& Details);
	/** One call of ReadStoreAppId when a read is left and due. */
	void UpdateStoreAppId();
	void SendLink();
	void OnLinkResponse(const FManalensHttpResult& Result);
	void FinishLink(bool bLinked, int32 Status, const FString& Code);

	FString PathOf(const TCHAR* Name) const;
	void LoadState();
	void SaveState();
	void SaveSession();
	void LoadQueue();
	void SaveQueue();
	void WriteOptOut();
	bool WriteAtomically(const FString& Path, const FString& Text) const;
	void DefaultTransport(const FString& Url, const TArray<TPair<FString, FString>>& Headers, const FString& Body, FManalensSendDone Done);

	FManalensConfig Config;
	FString Url;
	bool bInitialized = false;
	bool bIdentityActive = false;
	/** A server build without bTrackServerBuilds: no automatic client events. */
	bool bServerQuiet = false;
	/** The state file exists but could not be read: record nothing and never overwrite it (until SetConsent(true)). */
	bool bStateUnreadable = false;
	/** SetConsent(false) could not write the opt-out marker: stay off and retry. */
	bool bOptOutPending = false;
	bool bSending = false;
	bool bFlushRequested = false;
	bool bQueueDirty = false;
	bool bFocused = true;
	TSharedPtr<FJsonObject> State;
	TArray<FQueueEntry> Queue;
	/** Calls of GetCrossDomainUrl in this time share one link code and one event. */
	static constexpr double LinkCodeReuseSeconds = 60.0;
	/**
	 * The link code of a cross-domain link: a UUID of version 8, so the server can tell it from an
	 * anonymous ID (version 4). Empty when the alias event is not recorded.
	 */
	FString CrossDomainCode();
	FString LinkCode;
	FString LinkCodeOwner;
	double LinkCodeAt = 0.0;
	FString AnonymousId;
	FString UserId;
	FString SessionId;
	/** context.app.device: "steam_deck" or empty (the key is not sent). Set once in Init(). */
	FString Device;
	/** context.app.store_app_id, or empty (the key is not sent). */
	FString StoreAppId;
	int32 StoreAppIdReadsLeft = 0;
	/** context.screen and context.system (P-2893), or nullptr (the key is not sent). Set once in Init(). */
	TSharedPtr<FJsonObject> ScreenContext;
	TSharedPtr<FJsonObject> SystemContext;
	/** context.app.engine_version, or empty (the key is not sent). Set once in Init(). */
	FString EngineVersion;
	double NextStoreAppIdAt = 0.0;
	double SessionStartedAt = 0.0;
	double LastActivityAt = 0.0;
	double NextTickAt = 0.0;
	double BackoffUntil = 0.0;
	int32 Failures = 0;
	/** The last IsOffline() result that TrySend() saw. */
	bool bOffline = false;
	/** The batch limit after a 413: half the last batch. Back to no limit after any 2xx. */
	int32 BatchLimit = MAX_int32;
	TOptional<TPair<FString, TSharedPtr<FJsonObject>>> DeferredIdentify;
	/** Traits() before consent, merged. */
	TSharedPtr<FJsonObject> HeldTraits;
	bool bWarnedProtectedTraits = false;
	FString LinkUrlValue;
	/** A Steam ticket (hex) that waits for consent or Update(). */
	FString PendingLinkTicket;
	/** The body of the link request in flight or waiting for its retry, and its anonymous ID. */
	FString LinkBody;
	FString LinkAnonymousId;
	bool bLinkInFlight = false;
	int32 LinkAttempt = 0;
	double LinkRetryAt = -1.0;
	/** Now() of the first 2xx batch of this launch; -1: none yet. */
	double FirstBatchAcceptedAt = -1.0;
	/** bSteamLink: the automatic link ran (or the game linked itself) in this launch. */
	bool bSteamLinkDone = false;
	bool bSteamTicketPending = false;
	int32 SteamLinkTriesLeft = SteamLinkTries;
	double NextSteamLinkAt = 0.0;
	/** Android install referrer: RequestInstallReferrer was called in this launch, and its answer is not here yet. */
	bool bInstallReferrerAsked = false;
	bool bInstallReferrerPending = false;
	/** The install_referrer event is queued; its "sent" state is written after the queue is on disk. */
	bool bInstallReferrerSentPending = false;
	/** The names of the last Breadcrumbs track events (the breadcrumbs of errors and hangs). */
	TArray<FString> BreadcrumbEvents;
	/** The JSON of the last RecentCount queued events, oldest first. Cleared by SetConsent(false). */
	TArray<FString> RecentEvents;
	FString LastSendResult;
	bool bInBeforeSend = false;
	TMap<FString, double> ErrorSeen;
	TArray<double> ErrorTimes;
	int32 AutoErrors = 0;
	int32 ErrorsDropped = 0;
	/** Hang detection (P-2833); null when off. */
	TUniquePtr<FManalensHangWatchdog> Hang;
	/** The message_id of the last hang of this session (saved with the session, for game_crash). */
	FString SessionHangId;
	/** Set to false on destruction, so a late HTTP callback does nothing. */
	TSharedRef<bool, ESPMode::ThreadSafe> Alive;
};

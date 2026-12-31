# Changelog

## 0.17.1 (2027-01-01)

- The plugin logs a warning when **Endpoint** or **Api Endpoint** is an `http://` URL, because the data is then sent without encryption. The plugin still sends. A server on the same machine (`localhost`, `127.0.0.1`, `[::1]`) gives no warning.

## 0.17.0 (2026-12-25)

- Mobile games are not supported. Manalens is for games on PC, Mac, Linux, consoles, and the web, so the code for Android and iOS is removed:
  - The `Manalens` module has `Android` and `IOS` in its `PlatformDenyList`, so it does not build for mobile. If your project also has a mobile build, add `Manalens` to your `Build.cs` only for other platforms, and put the calls to the plugin behind the same check.
  - The Google Play install referrer. The plugin sends no `install_referrer` event. `Manalens_UPL.xml`, the JNI code, and the dependency on the engine module Launch are removed.
  - `context.system.device_model`, and the Android and iOS code for the device details and for the state folder.
  - C++: `FManalensInstallReferrer`, `FManalensClient::RequestInstallReferrer`, `FManalensClient::DeviceModelOf()`, and `FManalensDeviceDetails::DeviceModel` are removed. `FManalensClient::GraphicsApiOf()` has one parameter.
- Desktop and console builds send the same events as before.
- The platform values `android` and `ios` and the storefront value `play` are removed. The ingestion API does not accept them. `EManalensStorefront::Play` is removed.
- Tests: `Manalens.Android.InstallReferrer` is removed.

## 0.16.0 (2026-12-22)

- Cross-domain links have a new code for each link: `GetCrossDomainUrl()` now puts a random link code (a UUID, version 8) in `mn_aid`, not the anonymous ID. The SDK sends one `alias` event with `link_id`, so Manalens knows that the code belongs to this game install. Only the first browser that opens a link joins the player, so a shared link no longer joins other players. The anonymous ID is no longer in the URL.
  - Calls in the same 60 seconds return the same code and send one event. Call the function when the player clicks.
  - When the event is not recorded (for example, `BeforeSend` drops it), the URL is returned unchanged.
  - Your website needs no change.
- `FManalensClient::GetCrossDomainUrl()` is no longer `const`. The Blueprint node does not change.
- Tests: `Manalens.Identity.GetCrossDomainUrlAndReset` checks the code, the event, the reuse, and `Reset()`.

## 0.15.0 (2026-12-04)

- Check that events arrive (P-3042): three new functions on `UManalensSubsystem`, also as Blueprint nodes. They work as `Manalens.IsTracking`, `Manalens.LastSendResult`, and `Manalens.RecentEvents` in the Unity SDK.
  - `IsTracking()` (**Is Tracking**): `true` when the SDK records events. It is `false` when the SDK is off or did not start, and before consent when **Consent Required** is on. `IsActive()` does not change: it is `true` when the SDK started, also before consent.
  - `GetLastSendResult()` (**Get Last Send Result**): the result of the last send, with the same text as the Unity SDK. Examples: `HTTP 202: 12 events stored`, `HTTP 202: 11 events stored, 1 refused (INVALID_EVENT)`, `HTTP 400 INVALID_EVENT: bad: 1 events dropped`, `HTTP 503: kept in the queue, sent again later`, `HTTP 413: batch of 20 events too large, sent again in batches of 10`, and `network error: kept in the queue, sent again later`. It is empty before the first response. `SetConsent(false)` and `Reset()` do not change it.
  - `GetRecentEvents()` (**Get Recent Events**): the JSON of the last 20 queued events, oldest first, after `BeforeSend`. The SDK keeps them after the send. `SetConsent(false)` clears them. `Reset()` does not. Events that were loaded from the queue file at start are not in the list.
- New on `FManalensClient` for C++ and tests: `GetLastSendResult()`, `GetRecentEvents()`, `RecentCount` (20), `RefusalReason()`, and `DescribeSend()`. The private list of breadcrumb event names is now `BreadcrumbEvents`. The breadcrumbs do not change.
- No **Send test event** button: the plugin has no editor module. Use Play in Editor with the functions above.
- Tests: `Manalens.Debug.LastSendResultAndRecentEvents` and `Manalens.Debug.IsTracking`, and the new functions in `Manalens.Docs.SnippetsCompileAndAreSafeWhenOff`. The request fixtures do not change.

## 0.14.0 (2026-12-04)

- Game updates (P-2978): at launch, after `game_open`, the plugin sends the track event `game_updated` when the app version or the build differs from the last launch. It has `previous_version` and `previous_build`, the values of the last launch (an empty value is left out). The conditions are the same as for `game_open`: after consent, and not on a dedicated server unless **Track Server Builds** is on. The first open of an install sends no `game_updated`. Play in Editor runs send no `game_updated` and do not change the stored values (new `FManalensConfig::bPlayInEditor`, from `GIsEditor`). The state file keeps the values of the last launch as `last_app_version` and `last_build`; an opt-out removes them. `game_crash` keeps its own `previous_app_version` and `previous_build` from the open session, which a normal quit removes, so `game_updated` does not use them. The event is written to disk with `game_open`, before any send. An install that updates from an older plugin version has no stored values, so its first launch with this version sends no `game_updated`. The request fixtures change: the second launch of the test scenario has a new version and build, so it sends `game_updated` (as the Unity SDK 0.13.0 fixtures). Test: `Manalens.Session.GameUpdated`.
- Storefront from Steam (P-2978): when **Storefront** is not set and the plugin reads the Steam App ID from the Steam Online Subsystem, events from then on have `context.app.storefront` = `steam`. A **Storefront** that you set wins. The plugin reads Steam for the storefront also when **Store App ID** is set (your App ID stays the one that is sent), and also when Steam starts after the plugin (the events from then on have `steam`). Test: `Manalens.Context.StorefrontFromSteam`.
- Console targets (P-2970): the `Manalens` module now has a `PlatformDenyList` of `TVOS` and `VisionOS` in place of the `PlatformAllowList`, so console targets (PlayStation 5, Xbox Series X|S, Xbox One, Nintendo Switch, and Switch 2) can build it. A stock engine builds it for the same platforms as before (Win64, Mac, Linux, LinuxArm64, Android, and IOS). The console names are not in an allow list: an engine without the console SDKs does not know them, and UnrealBuildTool then writes the warning "Unknown platform" for each name on every build. The `ManalensTests` module does not change. The `PLATFORM_*` checks of the consoles in `BuildPlatform()` already test `defined()` first, so they do not change.
- `Tests/run-tests.sh` keeps a `MANALENS_UNITY_FIXTURES` that is already set, so you can compare with Unity fixtures from another folder.

## 0.13.2 (2026-12-04)

- `context.screen.dpi` is now the DPI as the platform gives it, as in the Godot and Unity SDKs: the physical density on Android and iOS (`GetPhysicalScreenDensity()`) and on macOS (the main display width in points / its width in inches), and the logical DPI (the scale factor x 96) on Windows and Linux, as before. Before, every platform sent the scale factor x 96.
- `context.screen.refresh_rate` is now the current refresh rate, as in the Godot and Unity SDKs: Windows and iOS `FPlatformMisc::GetMaxRefreshRate()` (the current display mode), Android `GetNativeDisplayRefreshRate()`, and macOS the current display mode. Before, it was the highest rate of the primary screen size. Linux has no engine call for the current rate, so it still sends the highest rate.

## 0.13.1 (2026-12-04)

Found in an Android 15 emulator test (UE 5.8.4, NDK r27c).

- Fix: the plugin did not compile for Android. Two loops over `FJsonObject::Values` named an `FString` key type, but UE 5.8 uses a different key type there. Android builds treat the copy as an error. The loops now use `const auto&` and convert the key one time.
- Fix: on Android the SDK could not save its state, because a packaged game cannot write to the project `Saved` folder. Each launch got a new anonymous ID, `is_first_open: true`, and another `install_referrer` event. On Android the state and the queue are now in the internal files folder (`Context.getFilesDir()/Manalens`), which only the app can read.
- Fix: on Android, `device_model` was the hardware board name (for example `ranchu`), and `cpu` was the device model. Now `device_model` is the model (`Build.MODEL`) and `cpu` is the chipset.

## 0.13.0 (2026-12-03)

- Breaking: `GetHandoffUrl()` is renamed `GetCrossDomainUrl()` (client and subsystem), and the Blueprint node **Get Handoff URL** is now **Get Cross Domain URL**. The URL parameter is now `mn_aid=<anonymous id>` (was `mana_handoff`), without a timestamp. Open your website from the game: the web SDK on your website links the browser to this game install (an `alias` event), so reports count one player. A `mn_aid` that is already in the URL is replaced. The anonymous ID is URL-encoded. Before consent, after an opt-out, or without an anonymous ID, the URL is unchanged, as before. The query and the fragment are kept. `GetHandoffUrl` and `mana_handoff` are removed, with no alias: replace the old node in your Blueprints. Test: `Manalens.Identity.GetCrossDomainUrlAndReset`.
- Device details are exact (P-3030, sdks/SPEC.md "Device details"). Crash triage needs the exact CPU, GPU, driver, and memory, so every event now has the values the engine gives, not bands. `context.screen`: `width`, `height` (the primary display of `FDisplayMetrics`), `dpi` (`FPlatformApplicationMisc::GetDPIScaleFactorAtPoint()` x 96), and `refresh_rate` (the highest refresh rate of the primary screen size in `RHIGetAvailableResolutions()`, at most two decimals). `context.system`: `os_version` (the numeric version: `10.0.22631` on Windows, `14.5.0` on macOS, `6.5.0` on Linux from the kernel version, `14` on Android), `cpu` (`FPlatformMisc::GetCPUBrand()`), `cpu_arch` (`x64`, `x86`, `arm64`, `arm`, or `other` from the `PLATFORM_CPU_*` macros), `cpu_cores` (the exact `NumberOfCoresIncludingHyperthreads()`), `memory_mb` (`TotalPhysical` / 1048576), `gpu` (`GRHIAdapterName`), `gpu_driver` (`GRHIAdapterUserDriverVersion`), `vram_mb` (`DedicatedVideoMemory` of `RHIGetTextureMemoryStats()`, when the RHI gives it), `graphics_api` (`GDynamicRHI->GetName()`: `d3d11`, `d3d12`, `vulkan`, `metal`, `opengl`, `opengles` for OpenGL on Android, or `other`), and `device_model` on Android and iOS (`FPlatformMisc::GetDeviceMakeAndModel()` without the make). `context.app.engine_version` is `FEngineVersion::Current()` as `major.minor.patch` (for example `5.4.4`). The GPU values are read only with a real RHI: a dedicated server or a run with `-nullrhi` sends no `gpu`, `gpu_driver`, `vram_mb`, or `graphics_api`, and no `screen`. `memory_gb` and the bands are gone, and so are `FManalensClient::MajorOsVersion()`, `CpuCoresBand()`, and `MemoryGbBand()`; the new helpers are `OsVersionOf()`, `GraphicsApiOf()`, and `DeviceModelOf()`. `FPlatformMisc::GetPrimaryGPUBrand()` is no longer used. The rest does not change: the values are read once in `Init()`, a value the engine does not give is not sent, control characters become spaces, values are trimmed and cut, an empty object is not sent, and `BeforeSend` cannot change `screen`, `system`, or `app`. Still no serial numbers, no hardware or device IDs, no advertising IDs, and no MAC addresses. The test hook gives the full fixed set of the SPEC and `engine_version` `5.4.4`, and the request fixtures change to match. Test: `Manalens.Context.DeviceDetails`.
- Android install referrer (P-3032, sdks/SPEC.md "Android install referrer"): on Android builds with **Storefront** `play` or no storefront, the plugin asks the Google Play Install Referrer API once per launch, after consent, and sends one `install_referrer` track event with `referrer` (1 to 1024 characters), `referrer_click_s`, and `install_begin_s` (the times only when they are not 0). After the event, or when Play answers `FEATURE_NOT_SUPPORTED` or `DEVELOPER_ERROR`, the state file remembers it and the plugin never asks again; `SERVICE_UNAVAILABLE`, `SERVICE_DISCONNECTED`, or no answer ask again at the next launch. No advertising ID, no extra permission, no prompt. The new `Manalens_UPL.xml` (referenced from `Manalens.Build.cs` on Android) adds `com.android.installreferrer:installreferrer:2.2` and a small Java helper to `GameActivity`; `ManalensAndroid.cpp` calls it over JNI and hands the answer to the game thread. On Android the module also depends on the engine module Launch. The logic is in `FManalensClient` behind the new `RequestInstallReferrer` hook (`FManalensInstallReferrer` holds the answer), so the test `Manalens.Android.InstallReferrer` covers it with a fake. The test harness has no Play, so the request fixtures do not change for it.

## 0.12.0 (2026-11-29)

- Device details (P-2893): every event has `context.screen` (`width`, `height`: the primary screen in pixels) and `context.system` (`os_version`, `gpu`, `cpu_cores`, `memory_gb`). The values are coarse, so they cannot help to fingerprint a player. `Init()` reads them once, through the new `FManalensClient::ReadDeviceDetails` (default `FManalensClient::ReadEngineDeviceDetails()`; tests replace it). `os_version` is the major OS version only (`FManalensClient::MajorOsVersion()`), from `FPlatformMisc::GetOSVersion()` (on Linux the kernel version): `11` or `10` on Windows (a build of 22000 or more is `11`), `14` on macOS (`10.15` for macOS 10), `6.5` on Linux, the first number on other platforms. `gpu` is `GRHIAdapterName` (else `FPlatformMisc::GetPrimaryGPUBrand()`; control characters become spaces, then trimmed and cut to 128 characters). `cpu_cores` is the band of `FPlatformMisc::NumberOfCoresIncludingHyperthreads()` (`1`, `4`, `6`, `8`, `12`, or `16`; `FManalensClient::CpuCoresBand()`), and `memory_gb` is the band of `FPlatformMemory::GetConstants().TotalPhysical` rounded to GB (`1`, `4`, `8`, `12`, `16`, `24`, `32`, or `64`; `FManalensClient::MemoryGbBand()`): the largest band that is not more than the value. The screen is the primary display of `FDisplayMetrics`. A value the engine does not give is not sent (memory under 0.5 GB rounds to 0, and a version that does not match), and an empty object is not sent. A dedicated server or a run that cannot render sends no `screen`. `BeforeSend` can read `screen` and `system` but cannot change them. No CPU name, no exact core count, no exact memory, no OS build, no serial numbers, no device IDs. The module now depends on ApplicationCore, RHI, Slate, and SlateCore. The request fixtures use fixed values from the test hook. Test: `Manalens.Context.DeviceDetails` (the OS version rules, both bands at their edges, no CPU name).

## 0.11.1 (2026-11-29)

- Smaller public API (P-2905): `FManalensClient::ReadStoreAppId`, `GetStoreAppId()`, `IsStoreAppId()`, and the constants `StoreAppIdMaxLength`, `StoreAppIdReads`, and `StoreAppIdRetrySeconds` are now private. `UManalensSubsystem` (it sets `ReadStoreAppId` from the Steam Online Subsystem) and the test `Manalens.Context.StoreAppId` are friends of the class. The setting **Store App ID** (`FManalensConfig::StoreAppId`) does not change. The behavior does not change, and the request fixtures do not change.
- Fix: events sent `library_version` and `version` "0.6.0" since 0.6.0. They now send the plugin version (0.11.1).

## 0.11.0 (2026-11-29)

- Store app ID (P-2905): every event has `context.app.store_app_id`, the Steam App ID of the running build as text (for example `"1234560"`). A Steam demo has its own App ID, so Manalens can tell the demo from the full game. With the Steam Online Subsystem loaded, the plugin reads it with `IOnlineSubsystem::GetAppId()` (`SteamUtils()->GetAppID()`), with no code from the game. Until Steam starts the value is `0`, and the client reads again from `Update()` every 10 seconds, at most 6 reads in all (about one minute), as Steam Link does. It reads only the App ID. The new setting **Store App ID** (`FManalensConfig::StoreAppId`) sets the value by hand and wins over Steam. Only 1 to 10 digits are sent; another value is ignored with a warning. Without a value and without Steam, the key is absent. New on `FManalensClient`: `ReadStoreAppId`, `GetStoreAppId()`, and `IsStoreAppId()`. Test: `Manalens.Context.StoreAppId`. The test harness has no store API, so the request fixtures do not change.

## 0.10.0 (2026-11-28)

- Breaking (P-2889): `LinkUrl` is now `GetHandoffUrl` (client and subsystem), and the Blueprint node **Link URL** is now **Get Handoff URL**. It makes a link to your website that keeps this player. The URL parameter is now `mana_handoff` (was `mana_hid`), with the same value: `<anonymous ID>.<unix seconds>`. The value holds the current time, so call it when the player clicks (the link works for 10 minutes). Before consent, or without an anonymous ID, the URL is unchanged, as before. The query, the fragment, and the encoding do not change. `LinkUrl` and `mana_hid` are removed, with no alias and no redirect: replace the old node in your Blueprints. Test: `Manalens.Identity.GetHandoffUrlAndReset`.

## 0.9.0 (2026-11-28)

- Steam Deck (P-2882): when the environment variable `SteamDeck` is `1` (Steam sets it on a Steam Deck), every event has `context.app.device` = `steam_deck`. On other devices the key is not sent. `context.app.platform` does not change (`linux` on SteamOS, `windows` on a Steam Deck with Windows). The plugin reads the variable once in `Init()`, through the new `FManalensClient::ReadEnvironment` (tests replace it). Test: `Manalens.Context.SteamDeckDevice`.

## 0.8.1 (2026-11-28)

- Quit (P-2873): the send of `session_end` and the rest of the queue before the game exits is now a client method, `FManalensClient::FlushBeforeExit(TimeoutSeconds, Pump)`, with tests. It sends in batches until the queue is empty, a send fails, or **Quit Timeout Seconds** (default 2 s) pass. A transport that answers at once no longer stops the send after the first batch. It never waits longer than the timeout, stops at once with no network or after a failed send, and sends nothing without consent or after an opt-out. Unsent events stay on disk for the next launch, as before.
- The plugin also runs the quit send from `FCoreDelegates::OnEnginePreExit` and `OnPreExit`, in addition to the game instance shutdown and `ApplicationWillTerminate`. So an exit that skips the game instance shutdown still sends `session_end`. It runs once per launch.
- Tests: `Manalens.Exit.FlushSendsWithinLimit`, `Manalens.Exit.FlushTimesOut`, `Manalens.Exit.NoConsentSendsNothing`.

## 0.8.0 (2026-11-28)

- Breaking: the crash event is now `game_crash` (was `app_crash`), the hang `error_type` is now `game_hang` (was `app_hang`), and `hang_duration_ms` is now `hang_duration_s` in seconds (one decimal, for example `6.2`). The plugin does not send or accept the old names. Events that an older version queued on disk keep their old name.

## 0.7.0 (2026-11-28)

- Fix (P-2865): an Endpoint written by hand as `Endpoint=https://events.manalens.dev` in `DefaultGame.ini` made the plugin log "the endpoint must start with https://" and stay off. Unreal reads an unquoted `//` in a `.ini` value as the start of a comment, so the value arrived as `https:`. The plugin now names the cause: "Unreal reads // in a .ini value as a comment. Put the URL in quotes: Endpoint=\"https://events.manalens.dev\"". An **Api Endpoint** cut the same way logs a warning and uses the default API host. Project Settings always wrote the quotes. Test: `Manalens.Config.EndpointCutAtComment`.
- Docs: a macOS Steam build must not use the App Sandbox. UE 5 signs a packaged Mac game with `Sandbox.Server.entitlements` (Development) or `Sandbox.NoNet.entitlements` (Shipping) by default. In the sandbox the Steam API cannot find the Steam client, so **Steam Link** gets no ticket, and `Sandbox.NoNet` blocks all events. Set `PremadeMacEntitlements` and `ShippingSpecificMacEntitlements` to an entitlements file without the sandbox (README, Verify Steam ownership). Tested end to end in a packaged Development Mac build: events first, link `200`, the install trusted in Manalens.
- Hang detection (P-2833): a watchdog thread sends an `error` with `error_type` `app_hang` (severity `error`, `source` `auto`) when the game thread is stuck for longer than **Hang Threshold Seconds** (new option in Project Settings > Plugins > Manalens > Errors, `HangThresholdSeconds`, default `5`; `0` turns it off; other values are clamped to 1 to 60 s). Every hang has `handled` `false` and the message "The main thread was blocked for N s", the same text as the web SDK. The hang has the game thread `stack`: the watchdog thread reads the addresses with `FPlatformStackWalk::CaptureThreadStackBackTrace` and looks up the symbols outside its lock, so the game thread never waits for the lookup. The watchdog writes the hang to disk while the game is stuck, so a game that the player kills keeps it: the next launch sends it in the old session (N is the threshold), and `app_crash` gets the new property `hang_message_id`. A hang that ends is sent once, with `hang_duration_ms` (N is that duration, one decimal). `SetConsent(false)` and `Reset()` also stop the count and clear the session and the breadcrumbs that the watchdog keeps. Focus loss and a map load pause the watchdog with separate flags; a map load with no PostLoadMap (a failed load) turns detection back on at the first frame 120 s after PreLoadMap. Not counted while the game is in the background, during a map load, at a debugger or Blueprint breakpoint, while the editor runs a slow task, in the first 10 frames, or on a quiet dedicated server. The usual error limits and `BeforeSend` apply.
- Tests: `Manalens.Hang.*`.

## 0.6.0 (2026-11-27)

- New option **Steam Link** (Project Settings > Plugins > Manalens > Steam, `bSteamLink`, off by default), as in the Godot and Unity SDKs. Once per launch, after consent, the plugin asks the Steam Online Subsystem for a Web API ticket with the identity `manalens` and links the Steam account (`POST /v0/link`). It waits until the first event batch of the launch was accepted (a 2xx answer), plus 20 seconds, because Manalens merges the installs of one Steam account only when the install has its own events before a link. If Steam gives no ticket (not running yet), it asks again every 10 seconds, at most 6 times. Needs the OnlineSubsystemSteam plugin and the Steam client; without them nothing happens. The plugin has no Steam dependency: it depends on the generic OnlineSubsystem plugin (on by default in the engine). `Link Steam Ticket` from your code does not wait, as before, and stops the option for that launch.
## 0.5.2 (2026-11-27)

- Fix: a crash stack longer than 1024 characters made the collector refuse the whole `app_crash` (`INVALID_EVENT`), so the crash was lost. The stack now keeps the top frames, at most 1024 characters, the collector limit for a property value. Found in a production test of the Godot SDK, which had the same limit.

## 0.5.1 (2026-11-27)

- Crash stacks: the crash message gets the full log cleaning again, so a long token or a `password=` value in an assertion text is masked. Only Windows exception names (`EXCEPTION_ACCESS_VIOLATION` and others) are kept as they are.

## 0.5.0 (2026-11-27)

- Crash stacks (P-2831): on Windows, macOS, and Linux, `app_crash` now says where the game crashed. At the next launch, the plugin reads the `CrashContext.runtime-xml` that the engine wrote for the crashed run (`Saved/Crashes`, and the engine user folder on macOS) and adds `stack`, `error_type`, `message`, `fingerprint`, `crash_source` (`unreal_crash_folder`), and `symbolicated`. No crash handler; at most 256 KB read; no minidump or log sent; each folder once; nothing before consent; ensures and stalls are skipped; folders of other games are skipped. New setting **Capture Crash Stacks** (default on) and `FManalensConfig::bCaptureCrashStacks`, `CrashDirs`, `CrashGameName`. macOS writes the crash folder only when the build includes the crash reporter.

## 0.4.0 (2026-11-27)

- A `413` (batch too large) no longer drops the batch (P-2853). For a batch of more than 1 event, the plugin keeps the events and sends again at once with half the batch. It does not back off and does not count a failure. A `413` for 1 event drops that event and raises **On Send Failed** (`413`, `1`), as the other refused `4xx`. After a `2xx`, batches use the normal size (**Flush At**, at most 50) again. New value `EManalensSendOutcome::Split`, which `ClassifyStatus(413)` now returns.
- No send while the device has no network (P-2853). When `FPlatformMisc::GetNetworkConnectionType()` is `None` or `AirplaneMode`, the plugin starts no request, keeps the events, and does not count a failure or back off. When the device has a network again, the next tick sends at once (before, a long time offline made the plugin wait up to 300 s). A real network error during a send still backs off. `Unknown` (an engine or platform without a network monitor) counts as a network. New `FManalensClient::IsOffline` and `FManalensClient::EngineReportsNoNetwork()`.

## 0.3.0 (2026-11-27)

- Breaking: standard names for error and crash events (the same in the Unity, Godot, and Unreal SDKs).
  - The crash event `app_unclean_exit` is now `app_crash`. Its properties (`previous_session_id`, `previous_build`, `previous_app_version`) and the rule that sends it do not change.
  - The `source` property of an `error` event is now `manual` (a **Track Error** call) or `auto` (any automatic capture). The old value `unreal_log` is now `auto`. The engine is in `context.app.engine`.
  - New `log_type` on an error from the engine log: the verbosity of the line, `error` or `warning` (warnings only with **Capture Log Warnings** on). `log_category` does not change. Fatal lines are not captured, so there is no `fatal` value.
  - The per-session cap (`MaxAutoErrorsPerSession`) applies to `auto` errors only, as before.

## 0.2.0 (2026-11-27)

- New **Traits** (`Traits()`, `TraitsJson()`, and `FManalensClient::Traits()`) (P-2814): set traits on this player, with or without a player ID. Before **Identify** the traits belong to the anonymous ID of this install. The protected traits `email`, `itch_user_id`, `stripe_customer_id`, and `paddle_customer_id` are not sent (one warning). Calls before consent are merged and sent after consent.
- New **Link Steam Ticket** (`LinkSteamTicket(TArray<uint8>)`, `LinkSteamTicketHex(FString)`) and the **On Steam Linked** event (P-2815). The game passes a Steam Web API ticket with the identity `manalens` (from the Steamworks SDK or the Steam Online Subsystem); the plugin posts it to `/v0/link` on the API host (new **Api Endpoint** setting; default: the Endpoint with `events.` changed to `api.`) after consent, from the tick. No Steam module dependency. A refusal is not sent again; a `429` with `Retry-After` of 60 s or less is tried once more, but not after Set Consent (false) or Reset during the wait.
- The shared fixture scenario has a `traits` event.

## 0.1.6 (2026-11-26)

- Console values (P-2776). `context.app.platform` is now `ps5`, `xbox_series`, `xbox_one`, `switch`, or `switch2` in a console build (from `PLATFORM_PS5`, `PLATFORM_XSX`, `PLATFORM_XB1`, `PLATFORM_SWITCH`, and `PLATFORM_SWITCH2`), instead of `other`. New **Platform** setting (and `FManalensConfig::Platform` is now checked): empty detects the platform; set it when the plugin cannot name the console, in that platform's own `Game.ini`. A wrong value logs a warning and the build platform is used. The **Storefront** setting has PlayStation Store (`psn`), Microsoft Store on Xbox (`xbox`), and Nintendo eShop (`nintendo`).

## 0.1.5 (2026-11-26)

- Dedicated servers (G-2533): the SDK now starts on a dedicated server (`IsRunningDedicatedServer()`), but sends no `game_open`, `session_start`, `session_end`, or `app_unclean_exit`, and does not count as an install. Before, it stayed off there. It logs one line that says why. **Track** and **Identify** still work. The new setting **Track Server Builds** (default off, under Advanced) sends the automatic events from a dedicated server. New `FManalensConfig::bServerBuild` and `bTrackServerBuilds`. Commandlets still do not start the SDK. See the new docs page "Multiplayer and dedicated servers".

## 0.1.4 (2026-11-26)

- Each request sends `sent_at`, the device clock at the time of the send. The collector uses it to correct the event times, so a device clock that is fast or slow no longer gives wrong times or refused events (P-2799).
- Changed: `SetBeforeSend()` (and `FManalensClient::BeforeSend`) now runs on every event (track, identify, error, and the automatic events), not only on errors. The callback gets a copy of the whole event (`type`, `event`, `properties`, `traits`, `user_id`, ...) instead of the error properties; return it (changed or not), or `nullptr` to drop it. The SDK takes `event`, `properties`, `traits`, and `user_id` from the result. If the result changes or removes `type`, `message_id`, `anonymous_id`, `session_id`, or `context.app`, the original event is sent. Errors pass the error limits first. Same behavior as the Godot and Unity SDKs (G-2527).
- Privacy: the log message cleaning also redacts quoted values up to the closing quote (`password="a b"`), the JSON and header forms (`"token": "..."`, `"api_key":`, `token: `, `password: `, `"Authorization": "Bearer ..."`), JWTs (`eyJ...` with two dots), and base64 runs of 24 or more characters with `+` or a trailing `=`. Same rules as the Godot and Unity SDKs (P-2783).

## 0.1.2 (2026-11-26)

- Fixed: a focus event after `Shutdown()` started a new, empty session. Now a focus event keeps only an open session alive; the next event starts a new one. Same rule as the flush timer in 0.1.1. Found in the `with-unity` example with 0.1.1.

## 0.1.1 (2026-11-26)

- Fixed: a quit added an empty session. While `Shutdown()` waited for the last send, the flush timer could fire and start a new session after `session_end`. So each quit counted one extra session with no events. Found in the `with-unity` example run (P-2676).
- Fixed: an install could be lost. `game_open` (with `is_first_open`) and `app_unclean_exit` stayed only in memory until the next save of the queue (a full batch, the flush timer, focus loss, or quit). A first launch with no network that was killed before then lost the install, and the next launch sent `is_first_open` false. Now the queue is written to disk as soon as these events are queued, before any send (P-2773).
- Play In Editor: errors of the editor itself are no longer sent as game errors. The editor logs in the same process as the game, so a real Play In Editor session sent `error` events for `LogBlueprint`, `LogEditor`, `LogShaderCompilers`, `LogDerivedDataCache`, `LogSourceControl` and other editor categories. In the editor, the log capture now skips the categories of editor modules (`FManalensClient::IsEditorLogCategory`). A packaged game is not changed (P-2792).

## 0.1.0 (2026-11-24)

First version. Same behavior and wire format as the Godot SDK and the Unity SDK 0.1.0:

- A game instance subsystem (`UManalensSubsystem`) that starts from **Project Settings > Plugins > Manalens**. No init call.
- Blueprint nodes: Track, Identify, Set Consent, Flush, Track Error, Reset, Link URL, Get Anonymous Id, and Get Session Id. C++ also has `TrackJson`, `IdentifyJson`, `TrackErrorJson`, and `SetBeforeSend`.
- Persistent anonymous ID, sessions that rotate after 30 minutes without focus or events and when they are 24 hours old, and automatic `game_open`, `session_start`, and `session_end`.
- Offline queue on disk in `Saved/Manalens` (1000 events, 7 days), batches of up to 50, and retries with backoff and jitter. A `Retry-After` header is honoured. A refused batch is dropped and the reason is logged. Refused events of an accepted batch (`202` with `rejected` above 0, P-2787) are dropped, logged with their reason codes, and reported by On Send Failed.
- Track Error and automatic capture of `Error` lines of the engine log, cleaned of home folders, URL credentials and queries, emails, and tokens. Online, platform, and Slate log categories are skipped. `app_unclean_exit` after a crash.
- On in the editor by default (Enabled In Editor), so Play in Editor sends events like a live game. Off on dedicated servers.
- Editor Build (default `dev`): the build label of Play in Editor runs, so they can be filtered out without a change to Build.
- On Flushed and On Send Failed events.
- Refuses Secret keys and API keys.
- Consent fails closed: an opt-out marker file, atomic writes, and an unreadable state keeps the SDK off.
- Event properties and traits: at most 50 keys and 8 KB.

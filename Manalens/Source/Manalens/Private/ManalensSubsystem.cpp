// Copyright (c) 2026 Manalens. MIT License.

#include "ManalensSubsystem.h"

#include "Async/Async.h"
#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "ManalensAndroid.h"
#include "ManalensClient.h"
#include "ManalensSettings.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Misc/CoreDelegates.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "OnlineSubsystem.h"
#include "OnlineSubsystemNames.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "UObject/UObjectGlobals.h"

/** Collects Error (and optionally Warning) lines of the engine log from any thread. The subsystem sends them on the game thread. */
class FManalensLogCapture : public FOutputDevice
{
public:
	struct FItem
	{
		FString Category;
		FString Message;
		bool bWarning = false;
	};

	FManalensLogCapture(bool bInWarnings, bool bInSkipEditorCategories)
		: bWarnings(bInWarnings)
		, bSkipEditorCategories(bInSkipEditorCategories)
	{
	}

	virtual void Serialize(const TCHAR* Text, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		const ELogVerbosity::Type Level = static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask);
		const bool bWarning = Level == ELogVerbosity::Warning;
		if (Level != ELogVerbosity::Error && !(bWarnings && bWarning))
		{
			return;
		}
		// Skip the SDK's own lines (a loop), failed sends, and online and platform services.
		if (FManalensClient::IsSkippedLogCategory(Category.ToString()))
		{
			return;
		}
		// Play In Editor: the editor's own errors are in the same log, not the game's.
		if (bSkipEditorCategories && FManalensClient::IsEditorLogCategory(Category.ToString()))
		{
			return;
		}
		FScopeLock Lock(&Mutex);
		if (Pending.Num() >= 100)
		{
			return;
		}
		Pending.Add({ Category.ToString(), FString(Text), bWarning });
	}

	virtual bool CanBeUsedOnAnyThread() const override { return true; }
	virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

	/** At most Max items, oldest first. */
	TArray<FItem> Take(int32 Max)
	{
		FScopeLock Lock(&Mutex);
		const int32 Count = FMath::Min(Max, Pending.Num());
		TArray<FItem> Out(Pending.GetData(), Count);
		Pending.RemoveAt(0, Count);
		return Out;
	}

private:
	bool bWarnings = false;
	bool bSkipEditorCategories = false;
	FCriticalSection Mutex;
	TArray<FItem> Pending;
};

void UManalensSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	const UManalensSettings* Settings = GetDefault<UManalensSettings>();
	if (!Settings->bEnabled)
	{
		return; // Every call is a no-op.
	}
	if (GIsEditor && !Settings->bEnabledInEditor)
	{
		if (Settings->bDebug)
		{
			UE_LOG(LogManalens, Log, TEXT("Manalens: off in the editor (Enabled In Editor is false); no events are sent"));
		}
		return;
	}
	if (IsRunningCommandlet())
	{
		return; // A commandlet (cook, build) is not a game.
	}

	FManalensConfig Config;
	Config.PublishableKey = Settings->PublishableKey.TrimStartAndEnd();
	Config.Endpoint = Settings->Endpoint.TrimStartAndEnd();
	Config.ApiEndpoint = Settings->ApiEndpoint.TrimStartAndEnd();
	Config.AppVersion = Settings->AppVersion;
	if (Config.AppVersion.IsEmpty() && GConfig)
	{
		GConfig->GetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"), Config.AppVersion, GGameIni);
	}
	Config.Build = GIsEditor && !Settings->EditorBuild.IsEmpty() ? Settings->EditorBuild : Settings->Build;
	Config.Storefront = UManalensSettings::StorefrontValue(Settings->Storefront);
	Config.StoreAppId = Settings->StoreAppId.TrimStartAndEnd();
	Config.Platform = Settings->Platform.TrimStartAndEnd();
	Config.bConsentRequired = Settings->bConsentRequired;
	Config.bSteamLink = Settings->bSteamLink;
	Config.bDebug = Settings->bDebug;
	// A dedicated server keeps Track() and Identify(), without the client events.
	Config.bServerBuild = IsRunningDedicatedServer();
	// Play in Editor: no game_updated, and the stored app version and build stay as they are.
	Config.bPlayInEditor = GIsEditor;
	Config.bTrackServerBuilds = Settings->bTrackServerBuilds;
	Config.FlushIntervalSeconds = Settings->FlushIntervalSeconds;
	Config.FlushAt = Settings->FlushAt;
	Config.MaxQueue = Settings->MaxQueue;
	Config.MaxAutoErrorsPerSession = Settings->MaxAutoErrorsPerSession;
	// Crash stacks: the engine writes crash folders to the project Saved/Crashes
	// (Windows, Linux) or to the engine user folder (macOS). Not in the editor.
	Config.bCaptureCrashStacks = Settings->bCaptureCrashStacks;
	if (!GIsEditor)
	{
		Config.CrashDirs = { FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Crashes")), FPaths::Combine(FPaths::GameAgnosticSavedDir(), TEXT("Crashes")) };
		Config.CrashGameName = FApp::GetProjectName();
	}
	QuitTimeoutSeconds = FMath::Clamp(Settings->QuitTimeoutSeconds, 0.0f, 10.0f);
	// Hang detection (P-2833): a watchdog thread, with the game thread stack.
	Config.HangThresholdSeconds = FMath::Max(0.0f, Settings->HangThresholdSeconds);
	Config.bHangWatchdogThread = true;

	Client = MakeShared<FManalensClient>();
	// No network (P-2853): skip the send, keep the events, and do not back off.
	Client->IsOffline = []() { return FManalensClient::EngineReportsNoNetwork(); };
	Client->CaptureHangStackAddresses = []() { return FManalensClient::GameThreadStackAddresses(); };
	Client->SymbolizeHangStack = [](const TArray<uint64>& Addresses) { return FManalensClient::SymbolizeStack(Addresses); };
	// A debugger or Blueprint breakpoint stops the game thread on purpose, and the
	// editor's own slow tasks (loading, compiling) are not the game's hangs.
	Client->IsHangDebuggerPaused = []() { return FPlatformMisc::IsDebuggerPresent() || GIntraFrameDebuggingGameThread || (GIsEditor && GIsSlowTask); };
	TWeakObjectPtr<UManalensSubsystem> WeakThis(this);
	Client->OnSendFailed = [WeakThis](int32 Status, int32 Dropped)
	{
		if (WeakThis.IsValid())
		{
			WeakThis->OnSendFailed.Broadcast(Status, Dropped);
		}
	};
	Client->OnFlushed = [WeakThis](int32 Sent, bool bOk)
	{
		if (WeakThis.IsValid())
		{
			WeakThis->OnFlushed.Broadcast(Sent, bOk);
		}
	};
	Client->OnSteamLinked = [WeakThis](bool bLinked, int32 Status, const FString& Code)
	{
		if (WeakThis.IsValid())
		{
			WeakThis->OnSteamLinked.Broadcast(bLinked, Status, Code);
		}
	};
	if (Config.bSteamLink)
	{
		// Steam Link: a Web API ticket from the Steam Online Subsystem, only when it is
		// loaded. The plugin has no Steam dependency: without OnlineSubsystemSteam the
		// ticket is empty and nothing is linked.
		Client->RequestSteamTicket = [](TFunction<void(const FString&)> Done)
		{
			IOnlineSubsystem* Steam = IOnlineSubsystem::IsLoaded(STEAM_SUBSYSTEM) ? IOnlineSubsystem::Get(STEAM_SUBSYSTEM) : nullptr;
			const IOnlineIdentityPtr Identity = Steam ? Steam->GetIdentityInterface() : nullptr;
			if (!Identity.IsValid())
			{
				Done(FString());
				return;
			}
			Identity->GetLinkedAccountAuthToken(0, FString(TEXT("WebAPI:")) + FManalensClient::SteamTicketIdentity,
				IOnlineIdentity::FOnGetLinkedAccountAuthTokenCompleteDelegate::CreateLambda([Done](int32, bool bWasSuccessful, const FExternalAuthToken& Token)
				{
					Done(bWasSuccessful ? Token.TokenString : FString());
				}));
		};
	}
	// The store's app ID (P-2905): the Steam App ID from the Steam Online Subsystem
	// (SteamUtils()->GetAppID()), only when it is loaded. "0" until Steam starts.
	// The Store App ID setting wins. Only the App ID is read.
	Client->ReadStoreAppId = []()
	{
		IOnlineSubsystem* Steam = IOnlineSubsystem::IsLoaded(STEAM_SUBSYSTEM) ? IOnlineSubsystem::Get(STEAM_SUBSYSTEM) : nullptr;
		return Steam ? Steam->GetAppId() : FString();
	};
#if PLATFORM_ANDROID
	// Android install referrer (P-3032): Google Play, through Manalens_UPL.xml. The
	// client asks once per launch after consent, until it was sent.
	Client->RequestInstallReferrer = [](TFunction<void(const FManalensInstallReferrer&)> Done)
	{
		ManalensAndroid::RequestInstallReferrer(MoveTemp(Done));
	};
#endif
	if (!Client->Init(Config))
	{
		Client.Reset();
		return;
	}

	if (Settings->bCaptureLogErrors && GLog)
	{
		LogCapture = MakeShared<FManalensLogCapture>(Settings->bCaptureLogWarnings, GIsEditor);
		GLog->AddOutputDevice(LogCapture.Get());
	}
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UManalensSubsystem::OnTick), 0.0f);
	FCoreDelegates::ApplicationWillDeactivateDelegate.AddUObject(this, &UManalensSubsystem::OnDeactivate);
	FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddUObject(this, &UManalensSubsystem::OnDeactivate);
	FCoreDelegates::ApplicationHasReactivatedDelegate.AddUObject(this, &UManalensSubsystem::OnReactivate);
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddUObject(this, &UManalensSubsystem::OnReactivate);
	FCoreDelegates::GetApplicationWillTerminateDelegate().AddUObject(this, &UManalensSubsystem::OnTerminate);
	// Any normal engine exit (window close, Cmd+Q, the Quit command, SIGINT or SIGTERM,
	// which the engine turns into a normal exit). The game instance usually shuts down
	// first; these cover an exit that skips it. Shutdown() runs once.
	FCoreDelegates::OnPreExit.AddUObject(this, &UManalensSubsystem::OnTerminate);
	FCoreDelegates::OnEnginePreExit.AddUObject(this, &UManalensSubsystem::OnTerminate);
	// A map load blocks the game thread behind a loading screen: not a hang.
	FCoreUObjectDelegates::PreLoadMap.AddUObject(this, &UManalensSubsystem::OnPreLoadMap);
	FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UManalensSubsystem::OnPostLoadMap);
}

void UManalensSubsystem::Deinitialize()
{
	Shutdown();
	if (TickHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
		TickHandle.Reset();
	}
	FCoreDelegates::ApplicationWillDeactivateDelegate.RemoveAll(this);
	FCoreDelegates::ApplicationWillEnterBackgroundDelegate.RemoveAll(this);
	FCoreDelegates::ApplicationHasReactivatedDelegate.RemoveAll(this);
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.RemoveAll(this);
	FCoreDelegates::GetApplicationWillTerminateDelegate().RemoveAll(this);
	FCoreDelegates::OnPreExit.RemoveAll(this);
	FCoreDelegates::OnEnginePreExit.RemoveAll(this);
	FCoreUObjectDelegates::PreLoadMap.RemoveAll(this);
	FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);
	if (LogCapture.IsValid())
	{
		if (GLog)
		{
			GLog->RemoveOutputDevice(LogCapture.Get());
		}
		LogCapture.Reset();
	}
	Client.Reset();
	Super::Deinitialize();
}

UManalensSubsystem* UManalensSubsystem::Get(const UObject* WorldContextObject)
{
	const UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
	return GameInstance ? GameInstance->GetSubsystem<UManalensSubsystem>() : nullptr;
}

bool UManalensSubsystem::OnTick(float DeltaTime)
{
	if (!Client.IsValid())
	{
		return true;
	}
	if (LogCapture.IsValid())
	{
		// At most 5 log errors in one frame; the rest wait for the next frames.
		for (const FManalensLogCapture::FItem& Item : LogCapture->Take(5))
		{
			Client->TrackLogError(Item.Category, Item.Message, Item.bWarning);
		}
	}
	Client->Update();
	return true;
}

void UManalensSubsystem::OnDeactivate()
{
	if (Client.IsValid())
	{
		Client->SetFocused(false);
	}
}

void UManalensSubsystem::OnReactivate()
{
	if (Client.IsValid())
	{
		Client->SetFocused(true);
	}
}

void UManalensSubsystem::OnPreLoadMap(const FString& MapName)
{
	if (Client.IsValid())
	{
		Client->SetHangPaused(true);
	}
}

void UManalensSubsystem::OnPostLoadMap(UWorld* LoadedWorld)
{
	if (Client.IsValid())
	{
		Client->SetHangPaused(false);
	}
}

void UManalensSubsystem::OnTerminate()
{
	Shutdown();
}

void UManalensSubsystem::Shutdown()
{
	if (bShutDown || !Client.IsValid())
	{
		return;
	}
	bShutDown = true;
	// Send session_end and the queue, for at most QuitTimeoutSeconds. Unsent events stay on disk.
	Client->BeginShutdown();
	if (FModuleManager::Get().IsModuleLoaded(TEXT("HTTP")))
	{
		Client->FlushBeforeExit(QuitTimeoutSeconds, []()
		{
			FHttpModule::Get().GetHttpManager().Tick(0.0f);
			FPlatformProcess::Sleep(0.01f);
		});
	}
	Client->FinishShutdown();
}

TSharedPtr<FJsonObject> UManalensSubsystem::ToJson(const TMap<FString, FString>& Strings, const TMap<FString, double>& Numbers, const TMap<FString, bool>& Flags)
{
	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	for (const TPair<FString, FString>& Pair : Strings)
	{
		Out->SetStringField(Pair.Key, Pair.Value);
	}
	for (const TPair<FString, double>& Pair : Numbers)
	{
		Out->SetNumberField(Pair.Key, Pair.Value);
	}
	for (const TPair<FString, bool>& Pair : Flags)
	{
		Out->SetBoolField(Pair.Key, Pair.Value);
	}
	return Out;
}

void UManalensSubsystem::Track(const FString& EventName, const TMap<FString, FString>& Strings, const TMap<FString, double>& Numbers, const TMap<FString, bool>& Flags)
{
	TrackJson(EventName, ToJson(Strings, Numbers, Flags));
}

void UManalensSubsystem::TrackJson(const FString& EventName, const TSharedPtr<FJsonObject>& Properties)
{
	if (!IsInGameThread())
	{
		TWeakObjectPtr<UManalensSubsystem> WeakThis(this);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, EventName, Properties]()
		{
			if (WeakThis.IsValid())
			{
				WeakThis->TrackJson(EventName, Properties);
			}
		});
		return;
	}
	if (Client.IsValid())
	{
		Client->Track(EventName, Properties);
	}
}

void UManalensSubsystem::Identify(const FString& UserId, const TMap<FString, FString>& Strings, const TMap<FString, double>& Numbers, const TMap<FString, bool>& Flags)
{
	IdentifyJson(UserId, ToJson(Strings, Numbers, Flags));
}

void UManalensSubsystem::IdentifyJson(const FString& UserId, const TSharedPtr<FJsonObject>& Traits)
{
	if (Client.IsValid())
	{
		Client->Identify(UserId, Traits);
	}
}

void UManalensSubsystem::Traits(const TMap<FString, FString>& Strings, const TMap<FString, double>& Numbers, const TMap<FString, bool>& Flags)
{
	TraitsJson(ToJson(Strings, Numbers, Flags));
}

void UManalensSubsystem::TraitsJson(const TSharedPtr<FJsonObject>& Traits)
{
	if (Client.IsValid())
	{
		Client->Traits(Traits);
	}
}

void UManalensSubsystem::LinkSteamTicket(const TArray<uint8>& Ticket)
{
	if (Client.IsValid())
	{
		Client->LinkSteamTicket(Ticket);
	}
}

void UManalensSubsystem::LinkSteamTicketHex(const FString& TicketHex)
{
	if (Client.IsValid())
	{
		Client->LinkSteamTicketHex(TicketHex);
	}
}

void UManalensSubsystem::SetConsent(bool bGranted)
{
	if (Client.IsValid())
	{
		Client->SetConsent(bGranted);
	}
}

void UManalensSubsystem::Flush()
{
	if (Client.IsValid())
	{
		Client->Flush();
	}
}

void UManalensSubsystem::TrackError(const FString& Message, const FManalensErrorOptions& Options)
{
	TrackErrorJson(Message, Options, nullptr);
}

void UManalensSubsystem::TrackErrorJson(const FString& Message, const FManalensErrorOptions& Options, const TSharedPtr<FJsonObject>& Properties)
{
	if (!IsInGameThread())
	{
		TWeakObjectPtr<UManalensSubsystem> WeakThis(this);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, Message, Options, Properties]()
		{
			if (WeakThis.IsValid())
			{
				WeakThis->TrackErrorJson(Message, Options, Properties);
			}
		});
		return;
	}
	if (Client.IsValid())
	{
		Client->TrackError(Message, Options, Properties);
	}
}

void UManalensSubsystem::SetBeforeSend(TFunction<TSharedPtr<FJsonObject>(TSharedPtr<FJsonObject>)> Callback)
{
	if (Client.IsValid())
	{
		Client->BeforeSend = MoveTemp(Callback);
	}
}

void UManalensSubsystem::Reset()
{
	if (Client.IsValid())
	{
		Client->Reset();
	}
}

FString UManalensSubsystem::GetCrossDomainUrl(const FString& Url) const
{
	return Client.IsValid() ? Client->GetCrossDomainUrl(Url) : Url;
}

FString UManalensSubsystem::GetAnonymousId() const
{
	return Client.IsValid() ? Client->GetAnonymousId() : FString();
}

FString UManalensSubsystem::GetSessionId() const
{
	return Client.IsValid() ? Client->GetSessionId() : FString();
}

bool UManalensSubsystem::IsActive() const
{
	return Client.IsValid() && Client->IsInitialized();
}

bool UManalensSubsystem::IsTracking() const
{
	return Client.IsValid() && Client->IsIdentityActive();
}

FString UManalensSubsystem::GetLastSendResult() const
{
	return Client.IsValid() ? Client->GetLastSendResult() : FString();
}

TArray<FString> UManalensSubsystem::GetRecentEvents() const
{
	return Client.IsValid() ? Client->GetRecentEvents() : TArray<FString>();
}

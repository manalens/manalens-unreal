// Copyright (c) 2026 Manalens. MIT License.
//
// Automation tests of FManalensClient: a fake clock, fake IDs, and a fake
// transport, so they need no network. Run them headless:
//   UnrealEditor-Cmd <project> -ExecCmds="Automation RunTests Manalens; Quit" -unattended -nullrhi -nopause

#include "CoreMinimal.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Async/Async.h"
#include "ManalensClient.h"
#include "ManalensSettings.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, ManalensTests)

#if WITH_DEV_AUTOMATION_TESTS

namespace ManalensTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	double UnixOf(int32 Year, int32 Month, int32 Day, int32 Hour, int32 Minute, int32 Second)
	{
		return static_cast<double>((FDateTime(Year, Month, Day, Hour, Minute, Second) - FDateTime(1970, 1, 1)).GetTicks()) / ETimespan::TicksPerSecond;
	}

	/** A key in the Publishable key format with a valid checksum. Not a real key. */
	FString SyntheticKey()
	{
		const FString PrefixAndBody = FString(TEXT("mana_pk_")) + FString::ChrN(43, TEXT('T'));
		return PrefixAndBody + FManalensClient::KeyChecksum(PrefixAndBody);
	}

	TSharedPtr<FJsonObject> ParseObject(const FString& Text)
	{
		TSharedPtr<FJsonObject> Object;
		TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
		FJsonSerializer::Deserialize(Reader, Object);
		return Object;
	}

	struct FRequest
	{
		FString Url;
		TArray<TPair<FString, FString>> Headers;
		FString Body;

		TArray<TSharedPtr<FJsonObject>> Events() const
		{
			TArray<TSharedPtr<FJsonObject>> Out;
			const TSharedPtr<FJsonObject> Parsed = ParseObject(Body);
			const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
			if (Parsed.IsValid() && Parsed->TryGetArrayField(TEXT("events"), Array))
			{
				for (const TSharedPtr<FJsonValue>& Value : *Array)
				{
					Out.Add(Value->AsObject());
				}
			}
			return Out;
		}

		TArray<FString> MessageIds() const
		{
			TArray<FString> Out;
			for (const TSharedPtr<FJsonObject>& Event : Events())
			{
				Out.Add(Event->GetStringField(TEXT("message_id")));
			}
			return Out;
		}
	};

	/** A fake clock, sequential IDs, and a transport that answers with Status (or not at all when bHold). */
	/**
	 * The device details of the request fixtures: the full fixed set of
	 * sdks/SPEC.md "Device details" (Rules), the same in the Godot and Unity
	 * SDKs, and the fixed Unreal engine version.
	 */
	FManalensDeviceDetails FixtureDevice()
	{
		FManalensDeviceDetails Out;
		Out.ScreenWidth = 1920;
		Out.ScreenHeight = 1080;
		Out.Dpi = 96;
		Out.RefreshRate = 144.0;
		Out.OsPlatform = TEXT("windows");
		Out.OsVersion = TEXT("10.0.22631.1.256.64bit"); // FPlatformMisc::GetOSVersion() on Windows 11: sent as "10.0.22631"
		Out.Cpu = TEXT("AMD Ryzen 7 5800X 8-Core Processor   "); // GetCPUBrand() pads with spaces: trimmed
		Out.CpuArch = TEXT("x64");
		Out.CpuCores = 16;
		Out.MemoryBytes = 32768ull * 1024 * 1024;
		Out.Gpu = TEXT("NVIDIA GeForce RTX 3060");
		Out.GpuDriver = TEXT("560.94");
		Out.VramBytes = 12288ull * 1024 * 1024;
		Out.GraphicsApi = TEXT("d3d12");
		Out.EngineVersion = TEXT("5.4.4");
		return Out;
	}

	struct FHarness
	{
		double Time = UnixOf(2027, 1, 15, 8, 0, 0);
		int32 NextId = 1;
		bool bSequentialIds = true;
		int32 Status = 202;
		FString RetryAfter;
		FString ResponseBody;
		bool bHold = false;
		TArray<FRequest> Requests;
		TArray<TPair<int32, int32>> SendFailed;
		/** What ReadEnvironment returns. Empty: no variable is set. */
		TMap<FString, FString> Environment;
		/** What ReadDeviceDetails returns: the fixed values of the request fixtures (sdks/SPEC.md, Device details). */
		FManalensDeviceDetails Device = FixtureDevice();
		FString Dir;

		FHarness()
		{
			Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("Manalens"), FGuid::NewGuid().ToString());
		}

		~FHarness()
		{
			IFileManager::Get().DeleteDirectory(*Dir, false, true);
		}

		FManalensConfig Config() const
		{
			FManalensConfig Out;
			Out.PublishableKey = SyntheticKey();
			Out.Endpoint = TEXT("https://collector.test/");
			Out.AppVersion = TEXT("1.4.0");
			Out.Build = TEXT("571");
			Out.Storefront = TEXT("steam");
			Out.Platform = TEXT("windows");
			Out.Locale = TEXT("en-US");
			Out.UtcOffsetMinutes = 9999; // not sent
			Out.StorageDir = Dir;
			return Out;
		}

		TSharedRef<FManalensClient> Make()
		{
			TSharedRef<FManalensClient> Client = MakeShared<FManalensClient>();
			Client->Now = [this]() { return Time; };
			Client->NewId = [this]() { return bSequentialIds ? FString::Printf(TEXT("00000000-0000-4000-8000-%012d"), NextId++) : FManalensClient::NewUuidV4(); };
			Client->Random = []() { return 0.5; };
			Client->MonotonicNow = [this]() { return Time; };
			// No SteamDeck variable: the fixtures are written without it.
			Client->ReadEnvironment = [this](const FString& Name) { const FString* Value = Environment.Find(Name); return Value ? *Value : FString(); };
			// Fixed device details, so the fixtures do not depend on the test machine.
			Client->ReadDeviceDetails = [this]() { return Device; };
			Client->OnSendFailed = [this](int32 InStatus, int32 Dropped) { SendFailed.Emplace(InStatus, Dropped); };
			Client->Transport = [this](const FString& Url, const TArray<TPair<FString, FString>>& Headers, const FString& Body, FManalensSendDone Done)
			{
				Requests.Add({ Url, Headers, Body });
				if (!bHold)
				{
					FManalensHttpResult Result;
					Result.Status = Status;
					Result.RetryAfter = RetryAfter;
					Result.Body = ResponseBody;
					Done(Result);
				}
			};
			return Client;
		}

		TSharedRef<FManalensClient> Start(const FManalensConfig& InConfig)
		{
			TSharedRef<FManalensClient> Client = Make();
			Client->Init(InConfig);
			return Client;
		}

		TSharedRef<FManalensClient> Start() { return Start(Config()); }
	};

	TArray<TSharedPtr<FJsonObject>> Queued(const FManalensClient& Client)
	{
		TArray<TSharedPtr<FJsonObject>> Out;
		for (const FString& Json : Client.GetQueuedEvents())
		{
			Out.Add(ParseObject(Json));
		}
		return Out;
	}

	FString NameOf(const TSharedPtr<FJsonObject>& Event)
	{
		FString Name;
		if (!Event->TryGetStringField(TEXT("event"), Name))
		{
			Name = Event->GetStringField(TEXT("type"));
		}
		return Name;
	}

	TArray<FString> Names(const TArray<TSharedPtr<FJsonObject>>& Events)
	{
		TArray<FString> Out;
		for (const TSharedPtr<FJsonObject>& Event : Events)
		{
			Out.Add(NameOf(Event));
		}
		return Out;
	}

	TSharedPtr<FJsonObject> Object(std::initializer_list<TPair<FString, TSharedPtr<FJsonValue>>> Fields)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Fields)
		{
			Out->SetField(Field.Key, Field.Value);
		}
		return Out;
	}

	TSharedPtr<FJsonValue> Num(double Value) { return MakeShared<FJsonValueNumber>(Value); }
	TSharedPtr<FJsonValue> Str(const FString& Value) { return MakeShared<FJsonValueString>(Value); }
	TSharedPtr<FJsonValue> Bool(bool Value) { return MakeShared<FJsonValueBoolean>(Value); }

	/** Deep equality that ignores key order. Writes the first difference to Diff. */
	bool JsonEquals(const TSharedPtr<FJsonValue>& A, const TSharedPtr<FJsonValue>& B, const FString& Path, FString& Diff)
	{
		if (!A.IsValid() || !B.IsValid() || A->Type != B->Type)
		{
			Diff = FString::Printf(TEXT("%s: type differs"), *Path);
			return false;
		}
		switch (A->Type)
		{
		case EJson::Object:
		{
			const TSharedPtr<FJsonObject> OA = A->AsObject();
			const TSharedPtr<FJsonObject> OB = B->AsObject();
			TArray<FString> KA;
			TArray<FString> KB;
			for (const auto& Pair : OA->Values)
			{
				KA.Add(FString(*Pair.Key));
			}
			for (const auto& Pair : OB->Values)
			{
				KB.Add(FString(*Pair.Key));
			}
			KA.Sort();
			KB.Sort();
			if (KA != KB)
			{
				Diff = FString::Printf(TEXT("%s: keys [%s] and [%s]"), *Path, *FString::Join(KA, TEXT(",")), *FString::Join(KB, TEXT(",")));
				return false;
			}
			for (const FString& Key : KA)
			{
				if (!JsonEquals(OA->TryGetField(Key), OB->TryGetField(Key), Path + TEXT(".") + Key, Diff))
				{
					return false;
				}
			}
			return true;
		}
		case EJson::Array:
		{
			const TArray<TSharedPtr<FJsonValue>>& AA = A->AsArray();
			const TArray<TSharedPtr<FJsonValue>>& AB = B->AsArray();
			if (AA.Num() != AB.Num())
			{
				Diff = FString::Printf(TEXT("%s: %d and %d items"), *Path, AA.Num(), AB.Num());
				return false;
			}
			for (int32 Index = 0; Index < AA.Num(); ++Index)
			{
				if (!JsonEquals(AA[Index], AB[Index], FString::Printf(TEXT("%s[%d]"), *Path, Index), Diff))
				{
					return false;
				}
			}
			return true;
		}
		case EJson::Number:
			if (A->AsNumber() != B->AsNumber())
			{
				Diff = FString::Printf(TEXT("%s: %s and %s"), *Path, *A->AsString(), *B->AsString());
				return false;
			}
			return true;
		case EJson::String:
			if (A->AsString() != B->AsString())
			{
				Diff = FString::Printf(TEXT("%s: \"%s\" and \"%s\""), *Path, *A->AsString(), *B->AsString());
				return false;
			}
			return true;
		case EJson::Boolean:
			if (A->AsBool() != B->AsBool())
			{
				Diff = FString::Printf(TEXT("%s: booleans differ"), *Path);
				return false;
			}
			return true;
		default:
			return true;
		}
	}

	/** sdks/unity/Tests~/fixtures and sdks/unreal/Tests/fixtures: from the environment, else next to the plugin in the repository. */
	FString FixturesDir(const TCHAR* EnvName, const TCHAR* RelativeToPlugin)
	{
		const FString FromEnv = FPlatformMisc::GetEnvironmentVariable(EnvName);
		if (!FromEnv.IsEmpty())
		{
			return FromEnv;
		}
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("Manalens"));
		return Plugin.IsValid() ? FPaths::ConvertRelativePathToFull(FPaths::Combine(Plugin->GetBaseDir(), RelativeToPlugin)) : FString();
	}
}

using namespace ManalensTests;

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensUuidTest, "Manalens.Ids.UuidV4", Flags)
bool FManalensUuidTest::RunTest(const FString& Parameters)
{
	TSet<FString> Seen;
	for (int32 Index = 0; Index < 2000; ++Index)
	{
		const FString Id = FManalensClient::NewUuidV4();
		if (!FManalensClient::IsUuidV4(Id) || Id.Len() != 36 || Id[14] != TEXT('4') || Id != Id.ToLower())
		{
			AddError(FString::Printf(TEXT("not a lower-case UUID v4: %s"), *Id));
			return false;
		}
		Seen.Add(Id);
	}
	TestEqual(TEXT("2000 IDs are unique"), Seen.Num(), 2000);
	TestTrue(TEXT("a v4 UUID"), FManalensClient::IsUuidV4(TEXT("00000000-0000-4000-8000-000000000001")));
	TestFalse(TEXT("version 1"), FManalensClient::IsUuidV4(TEXT("00000000-0000-1000-8000-000000000001")));
	TestFalse(TEXT("variant c"), FManalensClient::IsUuidV4(TEXT("00000000-0000-4000-c000-000000000001")));
	TestFalse(TEXT("upper case"), FManalensClient::IsUuidV4(TEXT("ABCDEF00-0000-4000-8000-000000000001")));
	TestFalse(TEXT("no hyphens"), FManalensClient::IsUuidV4(TEXT("00000000000040008000000000000001")));
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensPayloadTest, "Manalens.Payload.MatchesUnityFixtures", Flags)
bool FManalensPayloadTest::RunTest(const FString& Parameters)
{
	// The scenario of the Unity SDK fixtures (sdks/unity/Tests~/fixtures): a first
	// launch with events, an identify, two errors, and a crash; then a second
	// launch with a new build and a normal quit.
	FHarness H;
	const double T0 = H.Time;
	{
		TSharedRef<FManalensClient> Client = H.Start();
		TestTrue(TEXT("started"), Client->IsIdentityActive());
		Client->Track(TEXT("level_start"), Object({ { TEXT("level"), Num(3) }, { TEXT("mode"), Str(TEXT("story")) } }));
		Client->Track(TEXT("resource"), Object({
			{ TEXT("flow"), Str(TEXT("source")) }, { TEXT("currency"), Str(TEXT("gold")) }, { TEXT("amount"), Num(25) }, { TEXT("ratio"), Num(0.75) },
			{ TEXT("float"), Num(0.1) }, { TEXT("big"), Num(9000000000.0) }, { TEXT("price"), Num(4.99) }, { TEXT("boss"), Bool(false) },
			{ TEXT("note"), MakeShared<FJsonValueNull>() }, { TEXT("text"), Str(TEXT("quote \" slash \\ line\nend")) } }));
		Client->Traits(Object({ { TEXT("difficulty"), Str(TEXT("hard")) }, { TEXT("level"), Num(3) } }));
		Client->Identify(TEXT("player_42"), Object({ { TEXT("plan"), Str(TEXT("supporter")) }, { TEXT("level"), Num(12) }, { TEXT("vip"), Bool(true) } }));
		FManalensErrorOptions Options;
		Options.Severity = EManalensSeverity::Critical;
		Options.ErrorType = TEXT("SaveFailed");
		Options.bHandled = false;
		Client->TrackError(TEXT("Save failed for slot 3"), Options, Object({ { TEXT("slot"), Num(3) } }));
		H.Time = T0 + 5;
		Client->TrackLogError(TEXT("LogTemp"), TEXT("Accessed None trying to read property Player"), false);
		TestEqual(TEXT("nothing is sent before the first Update()"), H.Requests.Num(), 0);
		H.Time = T0 + 15;
		Client->Update();
		TestEqual(TEXT("one request on the flush interval"), H.Requests.Num(), 1);
		// No FinishShutdown(): the process "crashes" here.
	}
	{
		H.Time = T0 + 135;
		FManalensConfig Config = H.Config();
		Config.AppVersion = TEXT("1.4.1-beta.2+572");
		Config.Build = TEXT("572");
		Config.Storefront = TEXT("itch");
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->Track(TEXT("level_complete"), Object({ { TEXT("level"), Num(3) }, { TEXT("score"), Num(1200) } }));
		H.Time = T0 + 177;
		Client->BeginShutdown();
		Client->FinishShutdown();
	}
	if (!TestEqual(TEXT("two requests"), H.Requests.Num(), 2))
	{
		return false;
	}
	for (const FRequest& Request : H.Requests)
	{
		TestEqual(TEXT("URL"), Request.Url, FString(TEXT("https://collector.test/v0/events")));
		TestTrue(TEXT("publishable key header"), Request.Headers.Contains(TPair<FString, FString>(TEXT("x-publishable-key"), SyntheticKey())));
		TestTrue(TEXT("at most 50 events"), Request.Events().Num() >= 1 && Request.Events().Num() <= 50);
		for (const TSharedPtr<FJsonObject>& Event : Request.Events())
		{
			TestEqual(TEXT("engine"), Event->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->GetStringField(TEXT("engine")), FString(TEXT("unreal")));
			TestTrue(TEXT("anonymous_id is a UUID v4"), FManalensClient::IsUuidV4(Event->GetStringField(TEXT("anonymous_id"))));
			TestTrue(TEXT("every event has a session"), Event->HasField(TEXT("session_id")));
		}
	}
	const TArray<TSharedPtr<FJsonObject>> First = H.Requests[0].Events();
	const TArray<TSharedPtr<FJsonObject>> Second = H.Requests[1].Events();
	TestEqual(TEXT("first request"), FString::Join(Names(First), TEXT(",")), FString(TEXT("session_start,game_open,level_start,resource,traits,identify,error,error")));
	TestEqual(TEXT("second request"), FString::Join(Names(Second), TEXT(",")), FString(TEXT("game_crash,session_end,session_start,game_open,game_updated,level_complete,session_end")));
	TestEqual(TEXT("the manual error has the same fingerprint as in the Godot and Unity SDKs"), First[6]->GetObjectField(TEXT("properties"))->GetStringField(TEXT("fingerprint")), FString(TEXT("38d0e3d0139dea87")));
	TestTrue(TEXT("integers have no fraction"), H.Requests[0].Body.Contains(TEXT("\"amount\":25,")) && H.Requests[0].Body.Contains(TEXT("\"big\":9000000000,")));
	TestTrue(TEXT("short decimals"), H.Requests[0].Body.Contains(TEXT("\"float\":0.1,")) && H.Requests[0].Body.Contains(TEXT("\"price\":4.99,")));

	// Write the bodies for the repository tests (tests/unreal-sdk.test.mjs).
	const FString OutDir = FPlatformMisc::GetEnvironmentVariable(TEXT("MANALENS_WRITE_FIXTURES"));
	if (!OutDir.IsEmpty())
	{
		for (int32 Index = 0; Index < H.Requests.Num(); ++Index)
		{
			FFileHelper::SaveStringToFile(H.Requests[Index].Body + TEXT("\n"), *FPaths::Combine(OutDir, FString::Printf(TEXT("request-%d.json"), Index + 1)), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}
		AddInfo(FString::Printf(TEXT("fixtures written to %s"), *OutDir));
	}

	// The same events as the Unity SDK, except engine, library_name, and the log error.
	const FString UnityDir = FixturesDir(TEXT("MANALENS_UNITY_FIXTURES"), TEXT("../../unity/Tests~/fixtures"));
	if (!IFileManager::Get().FileExists(*FPaths::Combine(UnityDir, TEXT("request-1.json"))))
	{
		AddWarning(FString::Printf(TEXT("Unity fixtures not found in %s; set MANALENS_UNITY_FIXTURES to compare"), *UnityDir));
		return true;
	}
	for (int32 Index = 0; Index < 2; ++Index)
	{
		FString Text;
		FFileHelper::LoadFileToString(Text, *FPaths::Combine(UnityDir, FString::Printf(TEXT("request-%d.json"), Index + 1)));
		const TSharedPtr<FJsonObject> Unity = ParseObject(Text);
		const TSharedPtr<FJsonObject> Ours = ParseObject(H.Requests[Index].Body);
		if (!TestTrue(TEXT("Unity fixture parses"), Unity.IsValid()) || !TestTrue(TEXT("body parses"), Ours.IsValid()))
		{
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>& UnityEvents = Unity->GetArrayField(TEXT("events"));
		const TArray<TSharedPtr<FJsonValue>>& OurEvents = Ours->GetArrayField(TEXT("events"));
		TestEqual(TEXT("event count"), OurEvents.Num(), UnityEvents.Num());
		for (int32 E = 0; E < FMath::Min(UnityEvents.Num(), OurEvents.Num()); ++E)
		{
			TSharedPtr<FJsonObject> U = UnityEvents[E]->AsObject();
			TSharedPtr<FJsonObject> O = OurEvents[E]->AsObject();
			U->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->SetStringField(TEXT("engine"), TEXT("unreal"));
			U->GetObjectField(TEXT("context"))->SetStringField(TEXT("library_name"), FManalensClient::LibraryName);
			// Each SDK has its own version.
			U->GetObjectField(TEXT("context"))->SetStringField(TEXT("library_version"), FManalensClient::LibraryVersion);
			U->SetStringField(TEXT("version"), FManalensClient::LibraryVersion);
			// Each engine has its own version (sdks/SPEC.md "Device details", Rules).
			U->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->SetStringField(TEXT("engine_version"), TEXT("5.4.4"));
			FString Source;
			if (U->GetObjectField(TEXT("properties"))->TryGetStringField(TEXT("source"), Source) && Source == TEXT("auto"))
			{
				// An engine log error: Unity and Unreal logs differ. Compare the envelope only.
				TestEqual(TEXT("log error source"), O->GetObjectField(TEXT("properties"))->GetStringField(TEXT("source")), FString(TEXT("auto")));
				TestEqual(TEXT("log error log_type"), O->GetObjectField(TEXT("properties"))->GetStringField(TEXT("log_type")), FString(TEXT("error")));
				TestEqual(TEXT("log error log_category"), O->GetObjectField(TEXT("properties"))->GetStringField(TEXT("log_category")), FString(TEXT("LogTemp")));
				U->RemoveField(TEXT("properties"));
				O->RemoveField(TEXT("properties"));
			}
			FString Diff;
			if (!JsonEquals(MakeShared<FJsonValueObject>(U), MakeShared<FJsonValueObject>(O), FString::Printf(TEXT("request-%d.events[%d]"), Index + 1, E), Diff))
			{
				AddError(FString::Printf(TEXT("differs from the Unity fixture: %s"), *Diff));
			}
		}
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensSessionTest, "Manalens.Session.Rollover", Flags)
bool FManalensSessionTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true; // Keep every event in the queue.
	FManalensConfig Config = H.Config();
	Config.FlushAt = 50;
	Config.MaxQueue = 5000;
	TSharedRef<FManalensClient> Client = H.Start(Config);
	const double T0 = H.Time;
	const FString First = Client->GetSessionId();
	TestTrue(TEXT("the session ID is a UUID v4"), FManalensClient::IsUuidV4(First));
	TestNotEqual(TEXT("the session ID is not the anonymous ID"), First, Client->GetAnonymousId());

	H.Time = T0 + 60;
	Client->Track(TEXT("a"));
	H.Time = T0 + 60 + 29 * 60;
	Client->Track(TEXT("b"));
	TestEqual(TEXT("29 minutes idle: same session"), Client->GetSessionId(), First);
	H.Time = T0 + 60 + 29 * 60 + 31 * 60;
	Client->Track(TEXT("c"));
	const FString Second = Client->GetSessionId();
	TestNotEqual(TEXT("31 minutes idle: a new session"), Second, First);

	TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
	TestEqual(TEXT("events"), FString::Join(Names(Events), TEXT(",")), FString(TEXT("session_start,game_open,a,b,session_end,session_start,c")));
	const TSharedPtr<FJsonObject> End = Events[4];
	TestEqual(TEXT("session_end is in the old session"), End->GetStringField(TEXT("session_id")), First);
	TestEqual(TEXT("session_end at the last activity"), End->GetStringField(TEXT("original_timestamp")), FManalensClient::FormatTimestamp(T0 + 60 + 29 * 60));
	TestEqual(TEXT("duration_s"), End->GetObjectField(TEXT("properties"))->GetNumberField(TEXT("duration_s")), 30.0 * 60.0);
	TestEqual(TEXT("c is in the new session"), Events[6]->GetStringField(TEXT("session_id")), Second);

	// A game that stays active gets a new session every 24 hours.
	const double Start = H.Time;
	for (int32 Step = 1; Step <= 26 * 6; ++Step)
	{
		H.Time = Start + Step * 600.0;
		Client->Track(TEXT("tick"));
	}
	int32 Starts = 0;
	for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
	{
		if (NameOf(Event) == TEXT("session_start"))
		{
			++Starts;
		}
	}
	TestEqual(TEXT("one more session after 24 hours of play"), Starts, 3);
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensQueueTest, "Manalens.Queue.PersistenceAndAge", Flags)
bool FManalensQueueTest::RunTest(const FString& Parameters)
{
	AddExpectedMessagePlain(TEXT("events dropped"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	FHarness H;
	const double T0 = H.Time;
	TArray<FString> Sent;
	{
		H.Status = 0; // offline
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Track(TEXT("level_start"));
		Client->Update(); // flush requested at start
		TestEqual(TEXT("one attempt"), H.Requests.Num(), 1);
		TestEqual(TEXT("offline: the batch stays queued"), Client->GetQueueSize(), 3);
		TestTrue(TEXT("offline: backoff"), Client->GetBackoffUntil() > H.Time);
		Sent = H.Requests[0].MessageIds();
		Client->FinishShutdown();
	}
	{
		H.Time = T0 + 3600;
		H.Status = 202;
		TSharedRef<FManalensClient> Client = H.Start();
		TestEqual(TEXT("the queue is loaded from disk, with session_end, session_start, and game_open of this launch"), Client->GetQueueSize(), 6);
		Client->Flush();
		TestEqual(TEXT("sent"), H.Requests.Num(), 2);
		const TArray<FString> Again = H.Requests[1].MessageIds();
		for (const FString& Id : Sent)
		{
			TestTrue(TEXT("a retry keeps the message_id"), Again.Contains(Id));
		}
		TestEqual(TEXT("the queue is empty"), Client->GetQueueSize(), 0);
		Client->FinishShutdown();
	}
	{
		// Events older than 7 days are dropped at load.
		H.Status = 0;
		H.Time = T0 + 7200;
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Track(TEXT("old"));
		Client->FinishShutdown();
	}
	{
		H.SendFailed.Reset();
		H.Time = T0 + 7200 + 7 * 24 * 3600;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		TestTrue(TEXT("old events are dropped"), H.SendFailed.Num() == 1 && H.SendFailed[0].Key == 0 && H.SendFailed[0].Value >= 3);
		for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
		{
			TestNotEqual(TEXT("no event older than 7 days"), NameOf(Event), FString(TEXT("old")));
		}
		Client->FinishShutdown();
	}
	{
		// At most MaxQueue events: the oldest are dropped first.
		FHarness Small;
		Small.bHold = true;
		FManalensConfig Config = Small.Config();
		Config.MaxQueue = 25;
		TSharedRef<FManalensClient> Client = Small.Start(Config);
		for (int32 Index = 0; Index < 40; ++Index)
		{
			Client->Track(FString::Printf(TEXT("e%d"), Index));
		}
		TestEqual(TEXT("queue capped"), Client->GetQueueSize(), 25);
		int32 Dropped = 0;
		for (const TPair<int32, int32>& Failure : Small.SendFailed)
		{
			Dropped += Failure.Value;
		}
		TestEqual(TEXT("dropped events are reported"), Dropped, 17);
		TestEqual(TEXT("the newest event is kept"), NameOf(Queued(*Client).Last()), FString(TEXT("e39")));
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensInstallKillTest, "Manalens.Queue.InstallSavedBeforeAnySend", Flags)
bool FManalensInstallKillTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true; // No send completes.
	const double T0 = H.Time;
	FString OnDisk;
	{
		// First launch, offline, killed before any send, tick, focus loss or quit.
		TSharedRef<FManalensClient> Client = H.Start();
		FFileHelper::LoadFileToString(OnDisk, *FPaths::Combine(H.Dir, FManalensClient::QueueFileName));
	}
	TestTrue(TEXT("game_open is on disk before any send"), OnDisk.Contains(TEXT("\"game_open\"")) && OnDisk.Contains(TEXT("\"is_first_open\":true")));
	H.Time = T0 + 3 * 24 * 3600;
	TSharedRef<FManalensClient> Client = H.Start();
	TArray<TSharedPtr<FJsonObject>> Opens;
	for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
	{
		if (NameOf(Event) == TEXT("game_open"))
		{
			Opens.Add(Event);
		}
	}
	if (TestEqual(TEXT("two game_open events after the relaunch"), Opens.Num(), 2))
	{
		TestTrue(TEXT("the first is the install"), Opens[0]->GetObjectField(TEXT("properties"))->GetBoolField(TEXT("is_first_open")));
		TestEqual(TEXT("the install keeps the time it happened"), Opens[0]->GetStringField(TEXT("original_timestamp")), FString(TEXT("2027-01-15T08:00:00.000Z")));
		TestFalse(TEXT("the second is not"), Opens[1]->GetObjectField(TEXT("properties"))->GetBoolField(TEXT("is_first_open")));
		TestEqual(TEXT("same anonymous ID"), Opens[0]->GetStringField(TEXT("anonymous_id")), Opens[1]->GetStringField(TEXT("anonymous_id")));
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensServerBuildTest, "Manalens.Session.ServerBuild", Flags)
bool FManalensServerBuildTest::RunTest(const FString& Parameters)
{
	// G-2533: a dedicated server is not a player. Two launches: the first ends
	// without a quit (a crash), the second quits.
	const TArray<FString> Automatic = { TEXT("game_open"), TEXT("session_start"), TEXT("session_end"), TEXT("game_crash") };
	for (const bool bTrack : { false, true })
	{
		FHarness H;
		H.bHold = true; // Keep everything in the queue.
		FManalensConfig Config = H.Config();
		Config.bServerBuild = true;
		Config.bTrackServerBuilds = bTrack;
		{
			TSharedRef<FManalensClient> First = H.Start(Config);
			First->Track(TEXT("match_end"));
			// A tick saves the open session and the queue; then the process dies.
			H.Time += Config.FlushIntervalSeconds + 1;
			First->Update();
		}
		H.Time += 60;
		TSharedRef<FManalensClient> Second = H.Start(Config);
		Second->Identify(TEXT("player-7"));
		Second->Track(TEXT("match_end"));
		Second->BeginShutdown();
		const TArray<FString> Q = Names(Queued(*Second));
		const FString Label = bTrack ? TEXT("with bTrackServerBuilds") : TEXT("without bTrackServerBuilds");
		for (const FString& Name : Automatic)
		{
			TestTrue(FString::Printf(TEXT("%s: %s %s"), *Label, *Name, bTrack ? TEXT("sent") : TEXT("not sent")), Q.Contains(Name) == bTrack);
		}
		TestEqual(FString::Printf(TEXT("%s: track and identify still work"), *Label), Q.FilterByPredicate([](const FString& N) { return N == TEXT("match_end") || N == TEXT("identify"); }).Num(), 3);
		if (!bTrack)
		{
			TestEqual(TEXT("only the manual events"), FString::Join(Q, TEXT(",")), FString(TEXT("match_end,identify,match_end")));
			for (const TSharedPtr<FJsonObject>& Event : Queued(*Second))
			{
				TestFalse(TEXT("an anonymous ID"), Event->GetStringField(TEXT("anonymous_id")).IsEmpty());
				TestFalse(TEXT("a session ID"), Event->GetStringField(TEXT("session_id")).IsEmpty());
			}
		}
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensGameUpdatedTest, "Manalens.Session.GameUpdated", Flags)
bool FManalensGameUpdatedTest::RunTest(const FString& Parameters)
{
	// P-2978: game_updated at launch, after game_open, when the app version or
	// the build differs from the last launch. One launch per call, an hour apart,
	// in the same storage folder. Returns the events of the new session and the
	// properties of its game_updated (null when none).
	TSharedPtr<FJsonObject> Updated;
	auto Launch = [&Updated](FHarness& H, const FManalensConfig& Config, TFunction<void(FManalensClient&)> AfterInit = nullptr)
	{
		H.Time += 3600;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		if (AfterInit)
		{
			AfterInit(*Client);
		}
		Updated.Reset();
		TArray<FString> Out;
		for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
		{
			if (Client->GetSessionId().IsEmpty() || Event->GetStringField(TEXT("session_id")) != Client->GetSessionId())
			{
				continue;
			}
			Out.Add(NameOf(Event));
			const TSharedPtr<FJsonObject>* Properties = nullptr;
			if (NameOf(Event) == FManalensClient::GameUpdatedEvent && Event->TryGetObjectField(TEXT("properties"), Properties))
			{
				Updated = *Properties;
			}
		}
		return FString::Join(Out, TEXT(","));
	};
	auto Keys = [](const TSharedPtr<FJsonObject>& Object)
	{
		TArray<FString> Out;
		if (Object.IsValid())
		{
			for (const auto& Pair : Object->Values)
			{
				Out.Add(FString(*Pair.Key));
			}
		}
		Out.Sort();
		return FString::Join(Out, TEXT(","));
	};
	const FString Opened = TEXT("session_start,game_open");
	const FString OpenedAndUpdated = TEXT("session_start,game_open,game_updated");
	{
		FHarness H;
		FManalensConfig Config = H.Config(); // 1.4.0, build 571
		TestEqual(TEXT("first open: no game_updated"), Launch(H, Config), Opened);
		TestEqual(TEXT("the same version and build: no game_updated"), Launch(H, Config), Opened);

		Config.AppVersion = TEXT("1.4.1");
		Config.Build = TEXT("572");
		TestEqual(TEXT("a new version and build: game_updated after game_open"), Launch(H, Config), OpenedAndUpdated);
		TestEqual(TEXT("both previous values"), Keys(Updated), FString(TEXT("previous_build,previous_version")));
		if (Updated.IsValid())
		{
			TestEqual(TEXT("previous_version"), Updated->GetStringField(TEXT("previous_version")), FString(TEXT("1.4.0")));
			TestEqual(TEXT("previous_build"), Updated->GetStringField(TEXT("previous_build")), FString(TEXT("571")));
		}
		TestEqual(TEXT("the next launch of the same build: no game_updated"), Launch(H, Config), Opened);

		Config.Build = TEXT("573");
		TestEqual(TEXT("only the build changed: game_updated"), Launch(H, Config), OpenedAndUpdated);
		TestEqual(TEXT("the version is sent as it was"), Updated.IsValid() ? Updated->GetStringField(TEXT("previous_version")) : FString(), FString(TEXT("1.4.1")));

		Config.AppVersion.Reset();
		TestEqual(TEXT("the version is removed: game_updated"), Launch(H, Config), OpenedAndUpdated);
		Config.AppVersion = TEXT("1.5.0-RC");
		TestEqual(TEXT("a version after none: game_updated"), Launch(H, Config), OpenedAndUpdated);
		TestEqual(TEXT("an empty previous version is left out"), Keys(Updated), FString(TEXT("previous_build")));

		Config.AppVersion = TEXT("1.5.0-rc");
		TestEqual(TEXT("case counts"), Launch(H, Config), OpenedAndUpdated);

		// Play in Editor: nothing sent, and the stored values stay.
		FManalensConfig Editor = Config;
		Editor.bPlayInEditor = true;
		Editor.AppVersion = TEXT("9.9.9");
		Editor.Build = TEXT("dev");
		TestEqual(TEXT("Play in Editor with another version: no game_updated"), Launch(H, Editor), Opened);
		TestEqual(TEXT("Play in Editor again: no game_updated"), Launch(H, Editor), Opened);
		TestEqual(TEXT("the build after Play in Editor: no game_updated"), Launch(H, Config), Opened);
		Config.AppVersion = TEXT("1.5.0");
		TestEqual(TEXT("a new build after Play in Editor"), Launch(H, Config), OpenedAndUpdated);
		TestEqual(TEXT("compared with the last launch that was not Play in Editor"), Updated.IsValid() ? Updated->GetStringField(TEXT("previous_version")) : FString(), FString(TEXT("1.5.0-rc")));
	}
	{
		// Play in Editor on the first open stores nothing: the first real launch is a first open.
		FHarness H;
		FManalensConfig Editor = H.Config();
		Editor.bPlayInEditor = true;
		Editor.AppVersion = TEXT("9.9.9");
		TestEqual(TEXT("Play in Editor first"), Launch(H, Editor), Opened);
		TestEqual(TEXT("then the game: no game_updated"), Launch(H, H.Config()), Opened);
		FString State;
		FFileHelper::LoadFileToString(State, *FPaths::Combine(H.Dir, FManalensClient::StateFileName));
		const TSharedPtr<FJsonObject> Saved = ParseObject(State);
		FString Version;
		FString Build;
		TestTrue(TEXT("the state file parses"), Saved.IsValid() && Saved->TryGetStringField(FManalensClient::LastAppVersionStateKey, Version) && Saved->TryGetStringField(FManalensClient::LastBuildStateKey, Build));
		TestEqual(TEXT("the state keeps the version of the game, not of Play in Editor"), Version, FString(TEXT("1.4.0")));
		TestEqual(TEXT("the state keeps the build"), Build, FString(TEXT("571")));
	}
	{
		// A dedicated server without Track Server Builds sends no game_updated, as no game_open.
		FHarness H;
		FManalensConfig Server = H.Config();
		Server.bServerBuild = true;
		Launch(H, Server);
		Server.Build = TEXT("572");
		TestEqual(TEXT("quiet server: no game_updated"), Launch(H, Server), FString());
		Server.bTrackServerBuilds = true;
		Server.Build = TEXT("573");
		TestEqual(TEXT("Track Server Builds: game_updated"), Launch(H, Server), OpenedAndUpdated);
	}
	{
		// Nothing before consent; the first launch after consent is a first open.
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.bConsentRequired = true;
		TestEqual(TEXT("no consent: nothing"), Launch(H, Config), FString());
		Config.Build = TEXT("572");
		TestEqual(TEXT("still no consent: nothing"), Launch(H, Config), FString());
		Config.Build = TEXT("573");
		TestEqual(TEXT("consent: a first open, no game_updated"), Launch(H, Config, [](FManalensClient& Client) { Client.SetConsent(true); }), Opened);
		Config.Build = TEXT("574");
		TestEqual(TEXT("the next build after consent: game_updated"), Launch(H, Config), OpenedAndUpdated);
		TestEqual(TEXT("previous_build"), Updated.IsValid() ? Updated->GetStringField(TEXT("previous_build")) : FString(), FString(TEXT("573")));
		Config.Build = TEXT("575");
		TestEqual(TEXT("withdrawn: nothing"), Launch(H, Config, [](FManalensClient& Client) { Client.SetConsent(false); }), FString());
		Config.Build = TEXT("576");
		TestEqual(TEXT("consent again: a first open, no game_updated"), Launch(H, Config, [](FManalensClient& Client) { Client.SetConsent(true); }), Opened);
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensShutdownTickTest, "Manalens.Session.NoNewSessionWhileShuttingDown", Flags)
bool FManalensShutdownTickTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true; // The shutdown send never completes, so the game keeps calling Update().
	TSharedRef<FManalensClient> Client = H.Start();
	Client->BeginShutdown();
	Client->SetFocused(true);
	H.Time += H.Config().FlushIntervalSeconds + 1;
	Client->Update();
	Client->Update();
	const TArray<FString> Q = Names(Queued(*Client));
	TestEqual(TEXT("the queue ends with session_end"), Q.Num() > 0 ? Q.Last() : FString(), FString(TEXT("session_end")));
	TestEqual(TEXT("one session_start"), Q.FilterByPredicate([](const FString& N) { return N == TEXT("session_start"); }).Num(), 1);
	return true;
}

// ---------------------------------------------------------------------------
// Quit (P-2873): session_end and the rest of the queue go out before the game exits,
// for at most the quit timeout. The transport answers later, from the pump, as HTTP does.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensExitFlushSendsTest, "Manalens.Exit.FlushSendsWithinLimit", Flags)
bool FManalensExitFlushSendsTest::RunTest(const FString& Parameters)
{
	FHarness H;
	FManalensConfig Config = H.Config();
	Config.FlushAt = 20;
	TArray<FManalensSendDone> Pending;
	TSharedRef<FManalensClient> Client = H.Make();
	Client->Transport = [&H, &Pending](const FString& Url, const TArray<TPair<FString, FString>>& Headers, const FString& Body, FManalensSendDone Done)
	{
		H.Requests.Add({ Url, Headers, Body });
		Pending.Add(MoveTemp(Done));
	};
	Client->Init(Config);
	for (int32 Index = 0; Index < 30; ++Index)
	{
		Client->Track(TEXT("level_start"));
	}
	Client->BeginShutdown();
	const double Start = H.Time;
	int32 Pumps = 0;
	const bool bEmpty = Client->FlushBeforeExit(2.0, [&H, &Pending, &Pumps]()
	{
		++Pumps;
		H.Time += 0.05;
		TArray<FManalensSendDone> Ready = MoveTemp(Pending);
		Pending.Reset();
		for (FManalensSendDone& Done : Ready)
		{
			FManalensHttpResult Result;
			Result.Status = 202;
			Done(Result);
		}
	});
	TestTrue(TEXT("the queue is sent"), bEmpty);
	TestEqual(TEXT("the queue is empty"), Client->GetQueueSize(), 0);
	TestEqual(TEXT("two batches (20 + 13)"), H.Requests.Num(), 2);
	TestTrue(TEXT("within the limit"), H.Time - Start <= 2.0);
	TestTrue(TEXT("it stops when the queue is empty"), Pumps <= 3);
	const TArray<TSharedPtr<FJsonObject>> Last = H.Requests.Last().Events();
	TestEqual(TEXT("session_end is in the last batch"), Last.Num() > 0 ? NameOf(Last.Last()) : FString(), FString(TEXT("session_end")));
	Client->FinishShutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensExitFlushTimeoutTest, "Manalens.Exit.FlushTimesOut", Flags)
bool FManalensExitFlushTimeoutTest::RunTest(const FString& Parameters)
{
	FHarness H;
	const double Start = H.Time;
	{
		H.bHold = true; // The collector never answers.
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Track(TEXT("level_start"));
		Client->BeginShutdown();
		int32 Pumps = 0;
		const bool bEmpty = Client->FlushBeforeExit(2.0, [&H, &Pumps]() { ++Pumps; H.Time += 0.25; });
		TestFalse(TEXT("not sent"), bEmpty);
		TestEqual(TEXT("it stops at the limit"), H.Time - Start, 2.0);
		TestEqual(TEXT("one request, no retry loop"), H.Requests.Num(), 1);
		TestEqual(TEXT("the pump ran until the limit"), Pumps, 8);
		Client->FinishShutdown();
	}
	{
		// A network error during the quit: stop at once and keep the events.
		H.bHold = false;
		H.Status = 0;
		H.Requests.Reset();
		TSharedRef<FManalensClient> Client = H.Start();
		Client->BeginShutdown();
		const double Before = H.Time;
		int32 Pumps = 0;
		TestFalse(TEXT("network error: not sent"), Client->FlushBeforeExit(2.0, [&H, &Pumps]() { ++Pumps; H.Time += 0.1; }));
		TestEqual(TEXT("network error: no wait"), Pumps, 0);
		TestEqual(TEXT("network error: no time passes"), H.Time, Before);
		Client->FinishShutdown();
	}
	{
		// The next launch sends what the quit could not: both session_end events are on disk.
		H.Status = 202;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		const TArray<FString> Q = Names(Queued(*Client));
		TestEqual(TEXT("both session_end events are kept"), Q.FilterByPredicate([](const FString& N) { return N == TEXT("session_end"); }).Num(), 2);
		TestTrue(TEXT("with the event of the first launch"), Q.Contains(TEXT("level_start")));
		Client->FinishShutdown();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensExitFlushConsentTest, "Manalens.Exit.NoConsentSendsNothing", Flags)
bool FManalensExitFlushConsentTest::RunTest(const FString& Parameters)
{
	FHarness H;
	FManalensConfig Config = H.Config();
	Config.bConsentRequired = true;
	{
		// No consent yet.
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->Track(TEXT("ignored"));
		Client->BeginShutdown();
		int32 Pumps = 0;
		Client->FlushBeforeExit(2.0, [&H, &Pumps]() { ++Pumps; H.Time += 0.1; });
		TestEqual(TEXT("no consent: no request"), H.Requests.Num(), 0);
		TestEqual(TEXT("no consent: no wait"), Pumps, 0);
		Client->FinishShutdown();
	}
	{
		// Consent given, then withdrawn before the quit.
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->SetConsent(true);
		Client->Track(TEXT("level_start"));
		Client->SetConsent(false);
		H.Requests.Reset();
		Client->BeginShutdown();
		int32 Pumps = 0;
		Client->FlushBeforeExit(2.0, [&H, &Pumps]() { ++Pumps; H.Time += 0.1; });
		TestEqual(TEXT("withdrawn: no request"), H.Requests.Num(), 0);
		TestEqual(TEXT("withdrawn: no wait"), Pumps, 0);
		TestEqual(TEXT("withdrawn: nothing queued"), Client->GetQueueSize(), 0);
		Client->FinishShutdown();
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensConsentTest, "Manalens.Consent.WithdrawWipesState", Flags)
bool FManalensConsentTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true;
	FManalensConfig Config = H.Config();
	Config.bConsentRequired = true;
	const FString StatePath = FPaths::Combine(H.Dir, FManalensClient::StateFileName);
	const FString QueuePath = FPaths::Combine(H.Dir, FManalensClient::QueueFileName);
	const FString OptOutPath = FPaths::Combine(H.Dir, FManalensClient::OptOutFileName);
	FString OldId;
	{
		TSharedRef<FManalensClient> Client = H.Start(Config);
		TestFalse(TEXT("no identity before consent"), Client->IsIdentityActive());
		Client->Track(TEXT("ignored"));
		Client->Identify(TEXT("player_42"));
		TestEqual(TEXT("no events before consent"), Client->GetQueueSize(), 0);
		TestTrue(TEXT("no ID before consent"), Client->GetAnonymousId().IsEmpty());
		TestEqual(TEXT("GetCrossDomainUrl is unchanged before consent"), Client->GetCrossDomainUrl(TEXT("https://example.com")), FString(TEXT("https://example.com")));

		Client->SetConsent(true);
		TestTrue(TEXT("consent starts the identity"), Client->IsIdentityActive());
		TestEqual(TEXT("game_open and the deferred identify"), FString::Join(Names(Queued(*Client)), TEXT(",")), FString(TEXT("session_start,game_open,identify")));
		OldId = Client->GetAnonymousId();
		Client->Track(TEXT("level_start"));
		Client->Update();
		H.Time += 20;
		Client->Update(); // saves the queue
		TestTrue(TEXT("the queue is on disk"), IFileManager::Get().FileExists(*QueuePath));

		Client->SetConsent(false);
		TestFalse(TEXT("withdrawn: identity off"), Client->IsIdentityActive());
		TestEqual(TEXT("withdrawn: the queue is empty"), Client->GetQueueSize(), 0);
		TestTrue(TEXT("withdrawn: no anonymous ID"), Client->GetAnonymousId().IsEmpty());
		TestTrue(TEXT("withdrawn: no session"), Client->GetSessionId().IsEmpty());
		TestTrue(TEXT("withdrawn: no user ID"), Client->GetUserId().IsEmpty());
		TestEqual(TEXT("withdrawn: GetCrossDomainUrl is unchanged"), Client->GetCrossDomainUrl(TEXT("https://example.com/?a=1#top")), FString(TEXT("https://example.com/?a=1#top")));
		TestFalse(TEXT("withdrawn: the queue file is deleted"), IFileManager::Get().FileExists(*QueuePath));
		TestTrue(TEXT("withdrawn: the opt-out marker exists"), IFileManager::Get().FileExists(*OptOutPath));
		FString State;
		FFileHelper::LoadFileToString(State, *StatePath);
		TestFalse(TEXT("withdrawn: the state file has no ID"), State.Contains(OldId) || State.Contains(TEXT("anonymous_id")) || State.Contains(TEXT("player_42")));
		Client->Track(TEXT("ignored"));
		TestEqual(TEXT("withdrawn: no events"), Client->GetQueueSize(), 0);
		Client->FinishShutdown();
	}
	{
		// The opt-out wins on the next launch, even when consent is not required.
		Config.bConsentRequired = false;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		TestFalse(TEXT("the opt-out is kept"), Client->IsIdentityActive());
		Client->SetConsent(true);
		TestTrue(TEXT("a new opt-in starts again"), Client->IsIdentityActive());
		TestNotEqual(TEXT("with a new anonymous ID"), Client->GetAnonymousId(), OldId);
		TestFalse(TEXT("the opt-out marker is removed"), IFileManager::Get().FileExists(*OptOutPath));
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensRetryTest, "Manalens.Retry.StatusCodes", Flags)
bool FManalensRetryTest::RunTest(const FString& Parameters)
{
	AddExpectedMessagePlain(TEXT("the collector refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	const TPair<int32, EManalensSendOutcome> Cases[] = {
		{ 0, EManalensSendOutcome::Retry }, { 200, EManalensSendOutcome::Sent }, { 202, EManalensSendOutcome::Sent },
		{ 400, EManalensSendOutcome::Drop }, { 401, EManalensSendOutcome::Drop }, { 403, EManalensSendOutcome::Drop }, { 404, EManalensSendOutcome::Drop },
		{ 408, EManalensSendOutcome::Retry }, { 413, EManalensSendOutcome::Split }, { 429, EManalensSendOutcome::Retry },
		{ 500, EManalensSendOutcome::Retry }, { 502, EManalensSendOutcome::Retry }, { 503, EManalensSendOutcome::Retry },
	};
	for (const TPair<int32, EManalensSendOutcome>& Case : Cases)
	{
		TestEqual(FString::Printf(TEXT("HTTP %d"), Case.Key), static_cast<int32>(FManalensClient::ClassifyStatus(Case.Key)), static_cast<int32>(Case.Value));
	}
	TestEqual(TEXT("Retry-After seconds"), FManalensClient::ParseRetryAfter(TEXT("120"), 0.0), 120.0);
	TestEqual(TEXT("no Retry-After"), FManalensClient::ParseRetryAfter(TEXT(""), 0.0), 0.0);
	TestEqual(TEXT("bad Retry-After"), FManalensClient::ParseRetryAfter(TEXT("soon"), 0.0), 0.0);
	TestEqual(TEXT("Retry-After date"), FManalensClient::ParseRetryAfter(TEXT("Fri, 15 Jan 2027 08:01:00 GMT"), UnixOf(2027, 1, 15, 8, 0, 0)), 60.0);
	// P-2787: the refused events of an accepted batch.
	FString RejectedCodes;
	TestEqual(TEXT("rejected count"), FManalensClient::ParseRejected(TEXT("{\"accepted\":1,\"rejected\":2,\"errors\":[{\"index\":1,\"code\":\"INVALID_EVENT\"},{\"index\":2,\"code\":\"SESSION_ID_REQUIRED\"}]}"), RejectedCodes), 2);
	TestEqual(TEXT("rejected codes"), RejectedCodes, FString(TEXT("INVALID_EVENT, SESSION_ID_REQUIRED")));
	TestEqual(TEXT("rejected count in a cut body"), FManalensClient::ParseRejected(TEXT("{\"accepted\":1,\"rejected\": 60,\"errors\":[{\"index\":1,\"co"), RejectedCodes), 60);
	TestTrue(TEXT("no codes from a cut body"), RejectedCodes.IsEmpty());
	TestEqual(TEXT("older collector body"), FManalensClient::ParseRejected(TEXT("{\"accepted\":1}"), RejectedCodes), 0);
	TestEqual(TEXT("not JSON"), FManalensClient::ParseRejected(TEXT("<html>"), RejectedCodes), 0);

	FHarness H;
	H.Status = 503;
	TSharedRef<FManalensClient> Client = H.Start();
	Client->Update();
	const TArray<FString> FirstIds = H.Requests[0].MessageIds();
	TestEqual(TEXT("503: kept"), Client->GetQueueSize(), 2);
	TestTrue(TEXT("503: backoff of 1 to 2 seconds"), Client->GetBackoffUntil() >= H.Time + 1.0 && Client->GetBackoffUntil() <= H.Time + 2.0);
	Client->Flush();
	TestEqual(TEXT("no send during the backoff"), H.Requests.Num(), 1);

	H.Time += 3;
	H.Status = 429;
	H.RetryAfter = TEXT("600");
	Client->Flush();
	TestEqual(TEXT("429: sent again"), H.Requests.Num(), 2);
	TestTrue(TEXT("429: same message IDs"), H.Requests[1].MessageIds() == FirstIds);
	// P-2799: each send carries the device clock of that send, so the collector can correct the event times.
	TestEqual(TEXT("sent_at of the first send"), ParseObject(H.Requests[0].Body)->GetStringField(TEXT("sent_at")), FManalensClient::FormatTimestamp(H.Time - 3));
	TestEqual(TEXT("sent_at of the retry"), ParseObject(H.Requests[1].Body)->GetStringField(TEXT("sent_at")), FManalensClient::FormatTimestamp(H.Time));
	TestTrue(TEXT("429: Retry-After is honoured"), Client->GetBackoffUntil() >= H.Time + 600.0);

	H.Time += 601;
	H.Status = 408;
	H.RetryAfter.Reset();
	Client->Flush();
	TestEqual(TEXT("408: kept"), Client->GetQueueSize(), 2);

	H.Time += 60;
	H.Status = 400;
	H.ResponseBody = TEXT("{\"error\":{\"code\":\"INVALID_EVENT\",\"message\":\"bad\",\"refused\":[{\"index\":0,\"code\":\"SESSION_ID_REQUIRED\"}]}}");
	Client->Flush();
	TestEqual(TEXT("400: dropped"), Client->GetQueueSize(), 0);
	TestTrue(TEXT("400: reported"), H.SendFailed.Num() == 1 && H.SendFailed[0].Key == 400 && H.SendFailed[0].Value == 2);
	TestEqual(TEXT("400: backoff cleared"), Client->GetBackoffUntil(), 0.0);

	Client->Track(TEXT("after"));
	H.Status = 413;
	Client->Flush();
	TestEqual(TEXT("413 for 1 event: dropped"), Client->GetQueueSize(), 0);
	TestTrue(TEXT("413 for 1 event: reported"), H.SendFailed.Num() == 2 && H.SendFailed[1].Key == 413 && H.SendFailed[1].Value == 1);

	Client->Track(TEXT("ok"));
	H.Status = 202;
	Client->Flush();
	TestEqual(TEXT("202: sent"), Client->GetQueueSize(), 0);
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensSplitTest, "Manalens.Retry.SplitOn413", Flags)
bool FManalensSplitTest::RunTest(const FString& Parameters)
{
	// P-2853: a 413 keeps the events and sends again at once with half the batch.
	AddExpectedMessagePlain(TEXT("413: batch of 20 events too large, sending 10"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("413: batch of 2 events too large, sending 1"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("the collector refused 1 events (HTTP 413)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.FlushAt = 20;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->Update();
		TestEqual(TEXT("start events sent"), Client->GetQueueSize(), 0);
		for (int32 Index = 0; Index < 20; ++Index)
		{
			Client->Track(FString::Printf(TEXT("e%d"), Index));
		}
		const int32 First = H.Requests.Num();
		H.Status = 413;
		Client->Update();
		TestEqual(TEXT("first request: 20 events"), H.Requests.Num() > First ? H.Requests[First].Events().Num() : -1, 20);
		TestEqual(TEXT("413: all events kept"), Client->GetQueueSize(), 20);
		TestEqual(TEXT("413: no backoff"), Client->GetBackoffUntil(), 0.0);
		H.Status = 202;
		Client->Update(); // No clock change: no wait after the 413.
		Client->Update();
		TestEqual(TEXT("two more requests"), H.Requests.Num(), First + 3);
		if (H.Requests.Num() == First + 3)
		{
			TestEqual(TEXT("second request: 10 events"), H.Requests[First + 1].Events().Num(), 10);
			TestEqual(TEXT("third request: 10 events"), H.Requests[First + 2].Events().Num(), 10);
			TArray<FString> Resent = H.Requests[First + 1].MessageIds();
			Resent.Append(H.Requests[First + 2].MessageIds());
			TestTrue(TEXT("same events, same order, same message IDs"), Resent == H.Requests[First].MessageIds());
		}
		TestEqual(TEXT("no event lost"), Client->GetQueueSize(), 0);
		TestEqual(TEXT("no send failed"), H.SendFailed.Num(), 0);
		// After a success the next batch uses the full size again.
		for (int32 Index = 0; Index < 20; ++Index)
		{
			Client->Track(FString::Printf(TEXT("f%d"), Index));
		}
		Client->Update();
		TestEqual(TEXT("full size again"), H.Requests.Last().Events().Num(), 20);
	}
	{
		// A batch of 1 after halving: the event is dropped with SendFailed(413, 1).
		FHarness H;
		H.Status = 413;
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Update();
		TestEqual(TEXT("2 events: kept"), Client->GetQueueSize(), 2);
		TestEqual(TEXT("2 events: no send failed"), H.SendFailed.Num(), 0);
		Client->Update();
		TestEqual(TEXT("1 event: dropped"), Client->GetQueueSize(), 1);
		TestTrue(TEXT("1 event: SendFailed(413, 1)"), H.SendFailed.Num() == 1 && H.SendFailed[0].Key == 413 && H.SendFailed[0].Value == 1);
		TestTrue(TEXT("the first event was dropped"), H.Requests.Num() == 2 && H.Requests[1].MessageIds().Num() == 1 && H.Requests[1].MessageIds()[0] == H.Requests[0].MessageIds()[0]);
		H.Status = 202;
		Client->Update();
		TestEqual(TEXT("the other event is sent"), Client->GetQueueSize(), 0);
		TestTrue(TEXT("sent with no backoff"), H.Requests.Num() == 3 && H.Requests[2].MessageIds().Num() == 1 && H.Requests[2].MessageIds()[0] == H.Requests[0].MessageIds()[1]);
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensOfflineTest, "Manalens.Retry.OfflineSkipsTheSend", Flags)
bool FManalensOfflineTest::RunTest(const FString& Parameters)
{
	// P-2853: no network is not a failed send. No request, the events stay, no backoff.
	{
		FHarness H;
		bool bOffline = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->IsOffline = [&bOffline]() { return bOffline; };
		Client->Init(H.Config());
		int32 Flushed = 0;
		Client->OnFlushed = [&Flushed](int32, bool) { ++Flushed; };
		Client->Update();
		Client->Flush();
		for (int32 Index = 0; Index < 60; ++Index)
		{
			H.Time += 10; // 10 minutes of ticks.
			Client->Update();
		}
		TestEqual(TEXT("offline: no request"), H.Requests.Num(), 0);
		TestEqual(TEXT("offline: the events stay"), Client->GetQueueSize(), 2);
		TestEqual(TEXT("offline: no backoff"), Client->GetBackoffUntil(), 0.0);
		TestEqual(TEXT("offline: no OnFlushed"), Flushed, 0);
		TestEqual(TEXT("offline: no send failed"), H.SendFailed.Num(), 0);
		TestFalse(TEXT("offline: not sending, so a quit does not wait"), Client->IsSending());
		// Online: the next tick sends at once.
		bOffline = false;
		H.Status = 503;
		H.Time += 10;
		Client->Update();
		TestEqual(TEXT("online: sent at the next tick"), H.Requests.Num(), 1);
		// The failure counter did not grow while offline: the first failure waits 2 s times the jitter.
		TestTrue(TEXT("first failure: backoff of 1 to 2 seconds"), Client->GetBackoffUntil() >= H.Time + 1.0 && Client->GetBackoffUntil() <= H.Time + 2.0);
	}
	{
		// Network errors while the engine still reports a network drive the backoff to 300 s.
		FHarness H;
		H.Status = 0;
		bool bOffline = false;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->Random = []() { return 0.999; };
		Client->IsOffline = [&bOffline]() { return bOffline; };
		Client->Init(H.Config());
		for (int32 Attempt = 0; Attempt < 10; ++Attempt)
		{
			H.Time = FMath::Max(H.Time, Client->GetBackoffUntil()) + 0.01;
			Client->Flush();
		}
		TestEqual(TEXT("10 failed sends"), H.Requests.Num(), 10);
		TestTrue(TEXT("a network error backs off (300 s)"), Client->GetBackoffUntil() > H.Time + 250.0);
		// The engine reports no network: the ticks start no request.
		bOffline = true;
		H.Time += 10;
		Client->Update();
		TestEqual(TEXT("offline: no request"), H.Requests.Num(), 10);
		// The network is back long before the 300 s wait ends: the next tick sends.
		bOffline = false;
		H.Status = 202;
		H.Time += 10;
		Client->Update();
		TestEqual(TEXT("back online: sent at once"), H.Requests.Num(), 11);
		TestEqual(TEXT("back online: the queue is empty"), Client->GetQueueSize(), 0);
		TestEqual(TEXT("back online: no backoff"), Client->GetBackoffUntil(), 0.0);
	}
	{
		// The default client has no check: it sends as before.
		FHarness H;
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Update();
		TestEqual(TEXT("no check: sent"), H.Requests.Num(), 1);
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensKeyTest, "Manalens.Keys.SecretKeyRefused", Flags)
bool FManalensKeyTest::RunTest(const FString& Parameters)
{
	AddExpectedErrorPlain(TEXT("Publishable key refused"), EAutomationExpectedErrorFlags::Contains, 4);
	const FString Valid = SyntheticKey();
	TestTrue(TEXT("a well-formed Publishable key"), FManalensClient::PublishableKeyRefusal(Valid).IsEmpty());
	const FString SecretBody = FString(TEXT("mana_sk_")) + FString::ChrN(43, TEXT('T'));
	const FString Secret = SecretBody + FManalensClient::KeyChecksum(SecretBody);
	TestTrue(TEXT("a Secret key"), FManalensClient::PublishableKeyRefusal(Secret).Contains(TEXT("Secret key")));
	TestTrue(TEXT("an API key"), FManalensClient::PublishableKeyRefusal(TEXT("mana_api_test")).Contains(TEXT("API key")));
	TestFalse(TEXT("a placeholder"), FManalensClient::PublishableKeyRefusal(TEXT("mana_pk_test")).IsEmpty());
	TestFalse(TEXT("a bad checksum"), FManalensClient::PublishableKeyRefusal(Valid.LeftChop(1) + TEXT("0")).IsEmpty());
	TestFalse(TEXT("empty"), FManalensClient::PublishableKeyRefusal(TEXT("")).IsEmpty());

	for (const FString& Key : { Secret, FString(TEXT("mana_api_test")), FString(TEXT("mana_pk_test")), FString(TEXT("pk_live_123")) })
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.PublishableKey = Key;
		TSharedRef<FManalensClient> Client = H.Make();
		TestFalse(FString::Printf(TEXT("Init refuses %s"), *Key.Left(9)), Client->Init(Config));
		TestFalse(TEXT("the SDK stays off"), Client->IsIdentityActive());
		Client->Track(TEXT("level_start"));
		Client->Flush();
		TestEqual(TEXT("nothing is sent"), H.Requests.Num(), 0);
		TestFalse(TEXT("no state file"), IFileManager::Get().FileExists(*FPaths::Combine(H.Dir, FManalensClient::StateFileName)));
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensEndpointTest, "Manalens.Config.EndpointCutAtComment", Flags)
bool FManalensEndpointTest::RunTest(const FString& Parameters)
{
	// An unquoted Endpoint=https://... in DefaultGame.ini reaches the plugin as "https:".
	AddExpectedErrorPlain(TEXT("Put the URL in quotes"), EAutomationExpectedErrorFlags::Contains, 2);
	AddExpectedErrorPlain(TEXT("the endpoint must start with https://"), EAutomationExpectedErrorFlags::Contains, 1);
	for (const TCHAR* Endpoint : { TEXT("https:"), TEXT("http:"), TEXT("events.manalens.dev") })
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.Endpoint = Endpoint;
		TSharedRef<FManalensClient> Client = H.Make();
		TestFalse(FString::Printf(TEXT("Init refuses %s"), Endpoint), Client->Init(Config));
		Client->Track(TEXT("level_start"));
		Client->Flush();
		TestEqual(TEXT("nothing is sent"), H.Requests.Num(), 0);
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensErrorTest, "Manalens.Errors.RateLimits", Flags)
bool FManalensErrorTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("fingerprint as Godot and Unity"), FManalensClient::Fingerprint(TEXT("SaveFailed"), TEXT("Save failed for slot 3"), TEXT(""), TEXT("")), FString(TEXT("38d0e3d0139dea87")));
	TestEqual(TEXT("numbers and quoted values do not split a group"),
		FManalensClient::Fingerprint(TEXT(""), TEXT("Item 'sword' x 12 at 0x1F"), TEXT(""), TEXT("")),
		FManalensClient::Fingerprint(TEXT(""), TEXT("Item \"axe\" x 7 at 0xAB"), TEXT(""), TEXT("")));
	TestNotEqual(TEXT("the place in the code groups"),
		FManalensClient::Fingerprint(TEXT("E"), TEXT("m"), TEXT("A.cpp"), TEXT("F")),
		FManalensClient::Fingerprint(TEXT("E"), TEXT("m"), TEXT("B.cpp"), TEXT("F")));

	FHarness H;
	H.bHold = true;
	FManalensConfig Config = H.Config();
	Config.FlushAt = 50;
	Config.MaxQueue = 5000;
	Config.MaxAutoErrorsPerSession = 3;
	TSharedRef<FManalensClient> Client = H.Start(Config);
	auto CountErrors = [&Client]()
	{
		int32 Count = 0;
		for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
		{
			Count += NameOf(Event) == TEXT("error") ? 1 : 0;
		}
		return Count;
	};
	Client->TrackError(TEXT("Save failed"));
	H.Time += 0.5;
	Client->TrackError(TEXT("Save failed"));
	TestEqual(TEXT("the same fingerprint at most once a second"), CountErrors(), 1);
	H.Time += 0.6;
	Client->TrackError(TEXT("Save failed"));
	TestEqual(TEXT("after a second it is sent again"), CountErrors(), 2);

	H.Time += 20;
	for (int32 Index = 0; Index < 25; ++Index)
	{
		FManalensErrorOptions Options;
		Options.Fingerprint = FString::Printf(TEXT("f%d"), Index);
		Client->TrackError(TEXT("burst"), Options);
	}
	TestEqual(TEXT("at most 20 errors in 10 seconds"), CountErrors(), 22);

	H.Time += 20;
	for (int32 Index = 0; Index < 5; ++Index)
	{
		H.Time += 1.5;
		Client->TrackLogError(TEXT("LogTemp"), FString::Printf(TEXT("engine error %c"), TEXT('a') + Index), false);
	}
	TestEqual(TEXT("at most MaxAutoErrorsPerSession log errors"), CountErrors(), 25);
	H.Time += 1.5;
	Client->TrackError(TEXT("manual after the cap"));
	TestEqual(TEXT("manual errors skip the session cap"), CountErrors(), 26);

	Client->BeforeSend = [](TSharedPtr<FJsonObject> Event) -> TSharedPtr<FJsonObject>
	{
		const TSharedPtr<FJsonObject> Props = Event->GetObjectField(TEXT("properties"));
		FString Message;
		if (Props->TryGetStringField(TEXT("message"), Message) && Message.Contains(TEXT("secret")))
		{
			return nullptr;
		}
		Props->SetStringField(TEXT("checked"), TEXT("yes"));
		return Event;
	};
	H.Time += 1.5;
	Client->TrackError(TEXT("a secret value"));
	TestEqual(TEXT("BeforeSend can drop an error"), CountErrors(), 26);
	H.Time += 1.5;
	Client->TrackError(TEXT("kept"));
	TestEqual(TEXT("BeforeSend can change an error"), Queued(*Client).Last()->GetObjectField(TEXT("properties"))->GetStringField(TEXT("checked")), FString(TEXT("yes")));
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensBeforeSendTest, "Manalens.Errors.BeforeSendOnEveryEvent", Flags)
bool FManalensBeforeSendTest::RunTest(const FString& Parameters)
{
	// G-2527: BeforeSend gets every event, can sample and scrub, and cannot break the envelope.
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Client = H.Make();
	TArray<FString> Seen;
	int32 Jumps = 0;
	FString Mode;
	FManalensClient* Raw = &Client.Get();
	Client->BeforeSend = [&Seen, &Jumps, &Mode, Raw](TSharedPtr<FJsonObject> Event) -> TSharedPtr<FJsonObject>
	{
		FString Type;
		FString Name;
		Event->TryGetStringField(TEXT("type"), Type);
		Event->TryGetStringField(TEXT("event"), Name);
		Seen.Add(Type + TEXT(":") + Name);
		if (Mode == TEXT("break_id"))
		{
			Event->SetStringField(TEXT("message_id"), TEXT("changed"));
			Event->GetObjectField(TEXT("properties"))->SetNumberField(TEXT("level"), 99);
			return Event;
		}
		if (Mode == TEXT("no_anonymous_id"))
		{
			Event->RemoveField(TEXT("anonymous_id"));
			return Event;
		}
		if (Mode == TEXT("break_app"))
		{
			Event->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->RemoveField(TEXT("platform"));
			return Event;
		}
		if (Mode == TEXT("nested"))
		{
			Raw->Track(TEXT("from_the_hook"));
			return Event;
		}
		if (Name == TEXT("player_jump") && Jumps++ % 10 != 0)
		{
			return nullptr; // keep 1 in 10
		}
		Event->GetObjectField(TEXT("properties"))->RemoveField(TEXT("email"));
		const TSharedPtr<FJsonObject>* Traits = nullptr;
		if (Event->TryGetObjectField(TEXT("traits"), Traits))
		{
			(*Traits)->RemoveField(TEXT("email"));
		}
		return Event;
	};
	Client->Init(H.Config());
	TestTrue(TEXT("session_start goes through the hook"), Seen.Contains(TEXT("track:session_start")));
	TestTrue(TEXT("game_open goes through the hook"), Seen.Contains(TEXT("track:game_open")));
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Client->Track(TEXT("player_jump"));
	}
	TestEqual(TEXT("sampling keeps 2 of 20"), Names(Queued(*Client)).FilterByPredicate([](const FString& Name) { return Name == TEXT("player_jump"); }).Num(), 2);
	TSharedPtr<FJsonObject> Signup = MakeShared<FJsonObject>();
	Signup->SetStringField(TEXT("email"), TEXT("ana@example.com"));
	Signup->SetNumberField(TEXT("level"), 1);
	Client->Track(TEXT("signup"), Signup);
	TSharedPtr<FJsonObject> Last = Queued(*Client).Last();
	TestFalse(TEXT("the email is scrubbed"), Last->GetObjectField(TEXT("properties"))->HasField(TEXT("email")));
	TestTrue(TEXT("other properties stay"), Last->GetObjectField(TEXT("properties"))->HasField(TEXT("level")));
	TSharedPtr<FJsonObject> Traits = MakeShared<FJsonObject>();
	Traits->SetStringField(TEXT("email"), TEXT("ana@example.com"));
	Traits->SetStringField(TEXT("plan"), TEXT("supporter"));
	Client->Identify(TEXT("player_42"), Traits);
	Last = Queued(*Client).Last();
	TestEqual(TEXT("identify goes through the hook"), NameOf(Last), FString(TEXT("identify")));
	TestFalse(TEXT("the trait email is scrubbed"), Last->GetObjectField(TEXT("traits"))->HasField(TEXT("email")));
	for (const TCHAR* Broken : { TEXT("break_id"), TEXT("no_anonymous_id"), TEXT("break_app") })
	{
		Mode = Broken;
		H.Time += 2;
		TSharedPtr<FJsonObject> Level = MakeShared<FJsonObject>();
		Level->SetNumberField(TEXT("level"), 3);
		Client->Track(TEXT("level_start"), Level);
		Last = Queued(*Client).Last();
		TestEqual(FString(Broken) + TEXT(": the original event is sent"), Last->GetObjectField(TEXT("properties"))->GetNumberField(TEXT("level")), 3.0);
		TestNotEqual(FString(Broken) + TEXT(": the message ID is kept"), Last->GetStringField(TEXT("message_id")), FString(TEXT("changed")));
		TestTrue(FString(Broken) + TEXT(": the anonymous ID is kept"), Last->HasField(TEXT("anonymous_id")));
		TestTrue(FString(Broken) + TEXT(": context.app is kept"), Last->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->HasField(TEXT("platform")));
	}
	Mode = TEXT("nested");
	Client->Track(TEXT("level_start"));
	TestFalse(TEXT("an event recorded inside the hook is dropped"), Names(Queued(*Client)).Contains(TEXT("from_the_hook")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensIdentityTest, "Manalens.Identity.GetCrossDomainUrlAndReset", Flags)
bool FManalensIdentityTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true;
	H.bSequentialIds = false;
	TSharedRef<FManalensClient> Client = H.Start();
	const FString OwnId = Client->GetAnonymousId();
	const auto Url = [&Client](const TCHAR* In) { return Client->GetCrossDomainUrl(In); };
	const int32 Before = Client->GetQueueSize();
	const FString Id = Url(TEXT("https://example.com/")).RightChop(FString(TEXT("https://example.com/?mn_aid=")).Len());
	TestTrue(TEXT("the link code is a version 8 UUID"), Id.Len() == 36 && Id[14] == TEXT('8') && Id != OwnId);
	TestEqual(TEXT("one event for a code"), Client->GetQueueSize(), Before + 1);
	TestTrue(TEXT("the alias event has the code and the anonymous ID"), Client->GetRecentEvents().Last().Contains(TEXT("\"event\":\"alias\"")) && Client->GetRecentEvents().Last().Contains(Id) && Client->GetRecentEvents().Last().Contains(OwnId));
	TestEqual(TEXT("adds mn_aid to a plain URL"), Url(TEXT("https://example.com/wiki")), FString::Printf(TEXT("https://example.com/wiki?mn_aid=%s"), *Id));
	TestEqual(TEXT("keeps the query"), Url(TEXT("https://example.com/wiki?a=1&b=two")), FString::Printf(TEXT("https://example.com/wiki?a=1&b=two&mn_aid=%s"), *Id));
	TestEqual(TEXT("keeps the fragment"), Url(TEXT("https://example.com/wiki#top")), FString::Printf(TEXT("https://example.com/wiki?mn_aid=%s#top"), *Id));
	TestEqual(TEXT("keeps the query and the fragment"), Url(TEXT("https://example.com/?a=1#top")), FString::Printf(TEXT("https://example.com/?a=1&mn_aid=%s#top"), *Id));
	TestEqual(TEXT("replaces a mn_aid that is already there"), Url(TEXT("https://example.com/?mn_aid=old&a=1&mn_aid=older#top")), FString::Printf(TEXT("https://example.com/?a=1&mn_aid=%s#top"), *Id));
	TestEqual(TEXT("keeps a parameter whose name only starts with mn_aid"), Url(TEXT("https://example.com/?mn_aid_x=1")), FString::Printf(TEXT("https://example.com/?mn_aid_x=1&mn_aid=%s"), *Id));
	TestEqual(TEXT("an empty query gets only mn_aid"), Url(TEXT("https://example.com/?")), FString::Printf(TEXT("https://example.com/?mn_aid=%s"), *Id));
	TestEqual(TEXT("the value is only the link code"), Url(TEXT("https://example.com/")), FString::Printf(TEXT("https://example.com/?mn_aid=%s"), *Id));
	TestEqual(TEXT("links in the same 60 seconds share one event"), Client->GetQueueSize(), Before + 1);
	H.Time += 60;
	const FString Last = Url(TEXT("https://example.com/wiki"));
	TestFalse(TEXT("a link after 60 seconds has a new code"), Last.Contains(Id));
	TestEqual(TEXT("a new code has its own event"), Client->GetQueueSize(), Before + 2);

	Client->Identify(TEXT("player_42"), Object({ { TEXT("plan"), Str(TEXT("supporter")) } }));
	TestEqual(TEXT("user ID"), Client->GetUserId(), FString(TEXT("player_42")));
	const FString Session = Client->GetSessionId();
	Client->Reset();
	TestTrue(TEXT("Reset clears the user ID"), Client->GetUserId().IsEmpty());
	TestNotEqual(TEXT("Reset makes a new anonymous ID"), Client->GetAnonymousId(), OwnId);
	TestNotEqual(TEXT("Reset starts a new session"), Client->GetSessionId(), Session);
	const FString AfterReset = Url(TEXT("https://example.com/wiki"));
	TestTrue(TEXT("after Reset the URL has a new code"), AfterReset.Contains(TEXT("?mn_aid=")) && AfterReset != Last);
	TestTrue(TEXT("the new code belongs to the new anonymous ID"), Client->GetRecentEvents().Last().Contains(Client->GetAnonymousId()));
	Client->BeforeSend = [](TSharedPtr<FJsonObject>) { return TSharedPtr<FJsonObject>(); };
	H.Time += 60;
	TestEqual(TEXT("a dropped alias event leaves the URL unchanged"), Url(TEXT("https://example.com/wiki")), FString(TEXT("https://example.com/wiki")));
	const TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
	TestEqual(TEXT("events"), FString::Join(Names(Events), TEXT(",")), FString(TEXT("session_start,game_open,alias,alias,identify,session_end,session_start,alias")));
	TestEqual(TEXT("identify carries the traits"), Events[4]->GetObjectField(TEXT("traits"))->GetStringField(TEXT("plan")), FString(TEXT("supporter")));
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensPropertiesTest, "Manalens.Properties.Limits", Flags)
bool FManalensPropertiesTest::RunTest(const FString& Parameters)
{
	AddExpectedMessagePlain(TEXT("not a scalar"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("over the limit"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Client = H.Start();

	TSharedPtr<FJsonObject> Many = MakeShared<FJsonObject>();
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Many->SetNumberField(FString::Printf(TEXT("k%02d"), Index), Index);
	}
	Client->Track(TEXT("many"), Many);
	TestEqual(TEXT("at most 50 keys"), Queued(*Client).Last()->GetObjectField(TEXT("properties"))->Values.Num(), 50);

	TSharedPtr<FJsonObject> Big = MakeShared<FJsonObject>();
	for (int32 Index = 0; Index < 12; ++Index)
	{
		Big->SetStringField(FString::Printf(TEXT("text%d"), Index), FString::ChrN(1000, TEXT('x')));
	}
	Client->Track(TEXT("big"), Big);
	const TSharedPtr<FJsonObject> BigProps = Queued(*Client).Last()->GetObjectField(TEXT("properties"));
	TestEqual(TEXT("at most 8 KB"), BigProps->Values.Num(), 8);

	TSharedPtr<FJsonObject> Mixed = MakeShared<FJsonObject>();
	Mixed->SetObjectField(TEXT("nested"), MakeShared<FJsonObject>());
	Mixed->SetStringField(TEXT("long"), FString::ChrN(2000, TEXT('y')));
	Mixed->SetStringField(TEXT(""), TEXT("empty key"));
	Client->Track(TEXT("mixed"), Mixed);
	const TSharedPtr<FJsonObject> MixedProps = Queued(*Client).Last()->GetObjectField(TEXT("properties"));
	TestFalse(TEXT("nested objects are dropped"), MixedProps->HasField(TEXT("nested")));
	TestEqual(TEXT("strings are cut to 1024 characters"), MixedProps->GetStringField(TEXT("long")).Len(), 1024);
	TestEqual(TEXT("empty keys are dropped"), MixedProps->Values.Num(), 1);

	AddExpectedMessagePlain(TEXT("event name must be 1 to 128"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Client->Track(FString::ChrN(129, TEXT('e')));
	TestEqual(TEXT("a long event name is refused"), NameOf(Queued(*Client).Last()), FString(TEXT("mixed")));
	return true;
}

// ---------------------------------------------------------------------------

namespace ManalensTests
{
	TSharedPtr<FJsonObject> LastError(const FManalensClient& Client)
	{
		TSharedPtr<FJsonObject> Found;
		for (const TSharedPtr<FJsonObject>& Event : Queued(Client))
		{
			if (NameOf(Event) == TEXT("error"))
			{
				Found = Event;
			}
		}
		return Found;
	}

	FString PropOf(const TSharedPtr<FJsonObject>& Event, const TCHAR* Key)
	{
		FString Value;
		if (Event.IsValid())
		{
			Event->GetObjectField(TEXT("properties"))->TryGetStringField(Key, Value);
		}
		return Value;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensConsentHistoryTest, "Manalens.Consent.WithdrawClearsErrorHistory", Flags)
bool FManalensConsentHistoryTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Client = H.Start();
	Client->Track(TEXT("secret_level"));
	Client->TrackError(TEXT("Save failed"));
	Client->TrackError(TEXT("Save failed")); // dropped by the 1-second limit: errors_dropped 1
	Client->SetConsent(false);
	Client->SetConsent(true);
	Client->TrackError(TEXT("Save failed"));
	const TSharedPtr<FJsonObject> Error = LastError(*Client);
	if (!TestTrue(TEXT("the same fingerprint is not held back by the old limits"), Error.IsValid()))
	{
		return false;
	}
	const FString Breadcrumbs = PropOf(Error, TEXT("breadcrumbs"));
	TestFalse(TEXT("no event name from before the withdrawal"), Breadcrumbs.Contains(TEXT("secret_level")));
	TestEqual(TEXT("only the events of the new identity"), Breadcrumbs, FString(TEXT("session_start,game_open")));
	Client->BeginShutdown();
	const TSharedPtr<FJsonObject> End = Queued(*Client).Last();
	TestEqual(TEXT("session_end"), NameOf(End), FString(TEXT("session_end")));
	TestFalse(TEXT("no errors_dropped from before the withdrawal"), End->GetObjectField(TEXT("properties"))->HasField(TEXT("errors_dropped")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensResetHistoryTest, "Manalens.Identity.ResetClearsErrorHistory", Flags)
bool FManalensResetHistoryTest::RunTest(const FString& Parameters)
{
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Client = H.Start();
	Client->Identify(TEXT("player_42"));
	Client->Track(TEXT("secret_level"));
	Client->TrackError(TEXT("Save failed"));
	Client->TrackError(TEXT("Save failed")); // dropped: errors_dropped 1
	Client->Reset();
	TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
	const TSharedPtr<FJsonObject> End = Events[Events.Num() - 2];
	TestEqual(TEXT("session_end of the old session"), NameOf(End), FString(TEXT("session_end")));
	TestEqual(TEXT("the old session reports its dropped errors"), End->GetObjectField(TEXT("properties"))->GetNumberField(TEXT("errors_dropped")), 1.0);
	Client->TrackError(TEXT("Save failed"));
	const TSharedPtr<FJsonObject> Error = LastError(*Client);
	TestNotEqual(TEXT("a new error after Reset"), Error->GetStringField(TEXT("message_id")), Events.Last()->GetStringField(TEXT("message_id")));
	TestEqual(TEXT("in the new session"), Error->GetStringField(TEXT("session_id")), Client->GetSessionId());
	const FString Breadcrumbs = PropOf(Error, TEXT("breadcrumbs"));
	TestFalse(TEXT("no event name from before Reset"), Breadcrumbs.Contains(TEXT("secret_level")) || Breadcrumbs.Contains(TEXT("session_end")));
	TestEqual(TEXT("only the new session"), Breadcrumbs, FString(TEXT("session_start")));
	TestFalse(TEXT("no user ID on the new error"), Error->HasField(TEXT("user_id")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensLogCleaningTest, "Manalens.Errors.LogMessageCleaning", Flags)
bool FManalensLogCleaningTest::RunTest(const FString& Parameters)
{
	const TArray<FString> Home = { TEXT("/Users/anna/"), TEXT("/Users/anna/Documents/") };
	auto Clean = [&Home](const TCHAR* Text) { return FManalensClient::CleanLogMessage(Text, Home); };

	// Home folders
	TestEqual(TEXT("home dir"), Clean(TEXT("Failed to open /Users/anna/Saved/x.sav")), FString(TEXT("Failed to open ~/Saved/x.sav")));
	TestEqual(TEXT("home dir with back slashes"), Clean(TEXT("at \\Users\\anna\\Saved")), FString(TEXT("at ~\\Saved")));
	TestEqual(TEXT("/Users/<name>"), Clean(TEXT("read /Users/dave/Library/a.ini")), FString(TEXT("read ~/Library/a.ini")));
	TestEqual(TEXT("/home/<name>"), Clean(TEXT("read /home/bob/game/log.txt")), FString(TEXT("read ~/game/log.txt")));
	TestEqual(TEXT("C:\\Users\\<name>"), Clean(TEXT("read C:\\Users\\Carol\\AppData\\x.ini")), FString(TEXT("read ~\\AppData\\x.ini")));
	TestEqual(TEXT("D:/Users/<name>"), Clean(TEXT("read d:/users/Carol/x.ini")), FString(TEXT("read ~/x.ini")));
	const FString Real = FManalensClient::CleanLogMessage(FPlatformProcess::UserHomeDir() + FString(TEXT("Saved/a.sav")));
	TestFalse(TEXT("the real home dir is removed"), Real.Contains(FString(FPlatformProcess::UserHomeDir()).LeftChop(1)));
	TestTrue(TEXT("the real home dir becomes ~"), Real.StartsWith(TEXT("~")));

	// URLs
	TestEqual(TEXT("URL userinfo, query, and fragment"), Clean(TEXT("GET https://user:pass@api.example.com/v1/items?id=3&sig=abc#frag failed")), FString(TEXT("GET https://api.example.com/v1/items failed")));
	TestEqual(TEXT("URL without a path"), Clean(TEXT("connect wss://u@play.example.com?ticket=1")), FString(TEXT("connect wss://play.example.com")));
	TestEqual(TEXT("plain URL unchanged"), Clean(TEXT("GET https://api.example.com/v1/items")), FString(TEXT("GET https://api.example.com/v1/items")));

	// Emails
	TestEqual(TEXT("email"), Clean(TEXT("No account for jane.doe+x@mail.example.com.")), FString(TEXT("No account for [email].")));
	TestEqual(TEXT("not an email"), Clean(TEXT("Actor@Level failed")), FString(TEXT("Actor@Level failed")));

	// Key values
	TestEqual(TEXT("key=, token=, secret=, password="), Clean(TEXT("api_key=abc123 token=xyz&secret=s3 PASSWORD=hunter2")), FString(TEXT("api_key=[redacted] token=[redacted]&secret=[redacted] PASSWORD=[redacted]")));
	TestEqual(TEXT("authorization:"), Clean(TEXT("Authorization: Bearer abc.def")), FString(TEXT("Authorization: [redacted]")));
	TestEqual(TEXT("bearer"), Clean(TEXT("sent bearer xyz.123 to the server")), FString(TEXT("sent bearer [redacted] to the server")));
	TestEqual(TEXT("quoted values"), Clean(TEXT("password=\"hunter2 two\" and key='a b'")), FString(TEXT("password=\"[redacted]\" and key='[redacted]'")));
	TestEqual(TEXT("JSON token and api_key"), Clean(TEXT("{\"token\": \"abc def\", \"api_key\":\"k1\", \"user\": 3}")), FString(TEXT("{\"token\": \"[redacted]\", \"api_key\":\"[redacted]\", \"user\": 3}")));
	TestEqual(TEXT("JSON password and secret"), Clean(TEXT("{\"password\": \"p w\", \"secret\": 42}")), FString(TEXT("{\"password\": \"[redacted]\", \"secret\": [redacted]}")));
	TestEqual(TEXT("header forms"), Clean(TEXT("token: abc123 password : hunter2")), FString(TEXT("token: [redacted] password : [redacted]")));
	TestEqual(TEXT("JSON Authorization"), Clean(TEXT("\"Authorization\": \"Bearer abc\"")), FString(TEXT("\"Authorization\": \"[redacted]\"")));
	TestEqual(TEXT("token: Bearer"), Clean(TEXT("header token: Bearer abc")), FString(TEXT("header token: [redacted] [redacted]")));
	TestEqual(TEXT("JWT"), Clean(TEXT("jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.c2ln. failed")), FString(TEXT("jwt [redacted]. failed")));
	TestEqual(TEXT("base64 with +"), Clean(TEXT("blob aGVsbG8gd29ybGQgaGVsbG8+d29ybGQ end")), FString(TEXT("blob [redacted] end")));
	TestEqual(TEXT("base64 with ="), Clean(TEXT("blob aGVsbG8gd29ybGQgaGVsbG8vd29ybGQ= end")), FString(TEXT("blob [redacted] end")));
	TestEqual(TEXT("a path stays"), Clean(TEXT("load /Game/Maps/boss_room_final/arena.umap failed")), FString(TEXT("load /Game/Maps/boss_room_final/arena.umap failed")));

	// Long tokens
	TestEqual(TEXT("24 characters"), Clean(TEXT("session ABCDEFGHIJKLMNOPQRSTUV_- expired")), FString(TEXT("session [redacted] expired")));
	TestEqual(TEXT("23 characters stay"), Clean(TEXT("session ABCDEFGHIJKLMNOPQRSTUVW expired")), FString(TEXT("session ABCDEFGHIJKLMNOPQRSTUVW expired")));
	TestEqual(TEXT("a UUID"), Clean(TEXT("id 6f1c2a3b-4d5e-4f60-8a7b-9c0d1e2f3a4b")), FString(TEXT("id [redacted]")));

	TestEqual(TEXT("a normal message is unchanged"), Clean(TEXT("Accessed None trying to read property Player")), FString(TEXT("Accessed None trying to read property Player")));

	// The queued event: the cleaned message, and one group for two user names.
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Client = H.Start();
	Client->TrackLogError(TEXT("LogTemp"), TEXT("Cannot load /Users/anna/Saved/a.sav for anna@example.com"), false);
	const TSharedPtr<FJsonObject> First = LastError(*Client);
	TestEqual(TEXT("the message is cleaned"), PropOf(First, TEXT("message")), FString(TEXT("Cannot load ~/Saved/a.sav for [email]")));
	H.Time += 2;
	Client->TrackLogError(TEXT("LogTemp"), TEXT("Cannot load /home/bob/Saved/a.sav for bob@example.org"), false);
	const TSharedPtr<FJsonObject> Second = LastError(*Client);
	TestNotEqual(TEXT("a second event"), Second->GetStringField(TEXT("message_id")), First->GetStringField(TEXT("message_id")));
	TestEqual(TEXT("the same fingerprint on two machines"), PropOf(Second, TEXT("fingerprint")), PropOf(First, TEXT("fingerprint")));

	// A manual error is the caller's text: unchanged.
	H.Time += 2;
	Client->TrackError(TEXT("Mail support@example.com about /Users/anna/x"));
	TestEqual(TEXT("TrackError text is unchanged"), PropOf(LastError(*Client), TEXT("message")), FString(TEXT("Mail support@example.com about /Users/anna/x")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensSkippedCategoriesTest, "Manalens.Errors.SkippedLogCategories", Flags)
bool FManalensSkippedCategoriesTest::RunTest(const FString& Parameters)
{
	const TCHAR* Skipped[] = { TEXT("LogOnline"), TEXT("LogOnlineIdentity"), TEXT("LogOnlineSession"), TEXT("LogEOS"), TEXT("LogEOSSDK"), TEXT("LogSteamShared"), TEXT("LogSlate"), TEXT("LogHttp"), TEXT("LogManalens") };
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Client = H.Start();
	for (const TCHAR* Category : Skipped)
	{
		TestTrue(FString::Printf(TEXT("%s is skipped"), Category), FManalensClient::IsSkippedLogCategory(Category));
		H.Time += 2;
		Client->TrackLogError(Category, FString::Printf(TEXT("login failed for %s"), Category), false);
	}
	TestFalse(TEXT("no error event from a skipped category"), LastError(*Client).IsValid());
	for (const TCHAR* Category : { TEXT("LogTemp"), TEXT("LogScript"), TEXT("LogBlueprintUserMessages"), TEXT("LogHttpServer2") })
	{
		TestFalse(FString::Printf(TEXT("%s is captured"), Category), FManalensClient::IsSkippedLogCategory(Category));
	}
	Client->TrackLogError(TEXT("LogTemp"), TEXT("kept"), false);
	TestEqual(TEXT("LogTemp is captured"), PropOf(LastError(*Client), TEXT("message")), FString(TEXT("kept")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensEditorCategoriesTest, "Manalens.Errors.EditorLogCategories", Flags)
bool FManalensEditorCategoriesTest::RunTest(const FString& Parameters)
{
	// Seen in a real Play In Editor session (P-2792): these were sent as game errors.
	for (const TCHAR* Category : { TEXT("LogBlueprint"), TEXT("LogEditor"), TEXT("LogEditorViewport"), TEXT("LogUnrealEd"), TEXT("LogAssetTools"),
		TEXT("LogContentBrowser"), TEXT("LogDerivedDataCache"), TEXT("LogSourceControl"), TEXT("LogShaderCompilers"), TEXT("LogPython"),
		TEXT("LogLiveCoding"), TEXT("LogCook"), TEXT("LogAutomationController") })
	{
		TestTrue(FString::Printf(TEXT("%s is an editor category"), Category), FManalensClient::IsEditorLogCategory(Category));
	}
	// The game's own messages, also those of Blueprints, stay captured.
	for (const TCHAR* Category : { TEXT("LogTemp"), TEXT("LogScript"), TEXT("LogBlueprintUserMessages"), TEXT("LogStreaming"), TEXT("LogNet"), TEXT("LogAudio") })
	{
		TestFalse(FString::Printf(TEXT("%s is not an editor category"), Category), FManalensClient::IsEditorLogCategory(Category));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Console values (P-2776): the Platform setting names a console build, a wrong
// value falls back to the build platform, and console storefronts are sent.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensConsoleValuesTest, "Manalens.Context.ConsoleValues", Flags)
bool FManalensConsoleValuesTest::RunTest(const FString& Parameters)
{
	auto AppOf = [](const TSharedPtr<FJsonObject>& Event) { return Event->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app")); };
	for (const TCHAR* Platform : { TEXT("ps5"), TEXT("xbox_series"), TEXT("xbox_one"), TEXT("switch"), TEXT("switch2") })
	{
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Platform = Platform;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		const TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
		TestTrue(TEXT("events are queued"), Events.Num() > 0);
		for (const TSharedPtr<FJsonObject>& Event : Events)
		{
			TestEqual(TEXT("platform"), AppOf(Event)->GetStringField(TEXT("platform")), FString(Platform));
		}
	}
	for (const TCHAR* Storefront : { TEXT("psn"), TEXT("xbox"), TEXT("nintendo") })
	{
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = Storefront;
		Config.Platform = TEXT("ps4");
		TSharedRef<FManalensClient> Client = H.Start(Config);
		const TSharedPtr<FJsonObject> App = AppOf(Queued(*Client)[0]);
		TestEqual(TEXT("console storefront"), App->GetStringField(TEXT("storefront")), FString(Storefront));
		TestEqual(TEXT("a wrong platform falls back to the build platform"), App->GetStringField(TEXT("platform")), FManalensClient::BuildPlatform());
	}
	TestEqual(TEXT("Psn"), UManalensSettings::StorefrontValue(EManalensStorefront::Psn), FString(TEXT("psn")));
	TestEqual(TEXT("Xbox"), UManalensSettings::StorefrontValue(EManalensStorefront::Xbox), FString(TEXT("xbox")));
	TestEqual(TEXT("Nintendo"), UManalensSettings::StorefrontValue(EManalensStorefront::Nintendo), FString(TEXT("nintendo")));
	for (const FString& Value : FManalensClient::Storefronts())
	{
		TestTrue(TEXT("each storefront is a platform-neutral lower-case value"), Value == Value.ToLower());
	}
	TestTrue(TEXT("the build platform is a known value"), FManalensClient::Platforms().Contains(FManalensClient::BuildPlatform()));
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensSteamDeckTest, "Manalens.Context.SteamDeckDevice", Flags)
bool FManalensSteamDeckTest::RunTest(const FString& Parameters)
{
	auto AppOf = [](const TSharedPtr<FJsonObject>& Event) { return Event->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app")); };
	{
		FHarness H;
		H.bHold = true;
		H.Environment.Add(TEXT("SteamDeck"), TEXT("1"));
		FManalensConfig Config = H.Config();
		Config.Platform = TEXT("linux");
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->Track(TEXT("level_start"));
		const TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
		TestTrue(TEXT("events are queued"), Events.Num() > 1);
		for (const TSharedPtr<FJsonObject>& Event : Events)
		{
			TestEqual(TEXT("SteamDeck=1: device"), AppOf(Event)->GetStringField(TEXT("device")), FString(TEXT("steam_deck")));
			TestEqual(TEXT("the platform does not change"), AppOf(Event)->GetStringField(TEXT("platform")), FString(TEXT("linux")));
		}
	}
	for (const TCHAR* Value : { TEXT(""), TEXT("0"), TEXT("true") })
	{
		FHarness H;
		H.bHold = true;
		if (*Value)
		{
			H.Environment.Add(TEXT("SteamDeck"), Value);
		}
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Track(TEXT("level_start"));
		const TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
		TestTrue(TEXT("events are queued"), Events.Num() > 1);
		for (const TSharedPtr<FJsonObject>& Event : Events)
		{
			TestFalse(FString::Printf(TEXT("SteamDeck=\"%s\": no device key"), Value), AppOf(Event)->HasField(TEXT("device")));
			TestEqual(TEXT("platform"), AppOf(Event)->GetStringField(TEXT("platform")), FString(TEXT("windows")));
		}
	}
	{
		// Read once at Init(): a later change of the variable does not matter.
		FHarness H;
		H.bHold = true;
		H.Environment.Add(TEXT("SteamDeck"), TEXT("1"));
		TSharedRef<FManalensClient> Client = H.Start();
		H.Environment.Reset();
		Client->Track(TEXT("level_start"));
		const TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
		TestEqual(TEXT("read once at Init()"), AppOf(Events.Last())->GetStringField(TEXT("device")), FString(TEXT("steam_deck")));
	}
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensDeviceDetailsTest, "Manalens.Context.DeviceDetails", Flags)
bool FManalensDeviceDetailsTest::RunTest(const FString& Parameters)
{
	auto ContextOf = [](const TSharedPtr<FJsonObject>& Event) { return Event->GetObjectField(TEXT("context")); };
	{
		// The fixture values, on every event, after the other context keys, in the spec order.
		FHarness H;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Track(TEXT("level_start"));
		const TArray<FString> Json = Client->GetQueuedEvents();
		TestTrue(TEXT("events are queued"), Json.Num() > 1);
		for (const FString& Event : Json)
		{
			TestTrue(TEXT("engine_version after engine"), Event.Contains(TEXT("\"engine\":\"unreal\",\"engine_version\":\"5.4.4\",")));
			TestTrue(TEXT("screen and system at the end of the context"), Event.Contains(TEXT("\"library_version\":\"") + FString(FManalensClient::LibraryVersion)
				+ TEXT("\",\"screen\":{\"width\":1920,\"height\":1080,\"dpi\":96,\"refresh_rate\":144},")
				+ TEXT("\"system\":{\"os_version\":\"10.0.22631\",\"cpu\":\"AMD Ryzen 7 5800X 8-Core Processor\",\"cpu_arch\":\"x64\",\"cpu_cores\":16,\"memory_mb\":32768,")
				+ TEXT("\"gpu\":\"NVIDIA GeForce RTX 3060\",\"gpu_driver\":\"560.94\",\"vram_mb\":12288,\"graphics_api\":\"d3d12\"}}")));
		}
	}
	{
		// Read once at Init(): a later change does not matter.
		FHarness H;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		H.Device.Gpu = TEXT("Other GPU");
		H.Device.ScreenWidth = 800;
		H.Device.EngineVersion = TEXT("5.5.0");
		Client->Track(TEXT("level_start"));
		const TSharedPtr<FJsonObject> Context = ContextOf(Queued(*Client).Last());
		TestEqual(TEXT("read once: gpu"), Context->GetObjectField(TEXT("system"))->GetStringField(TEXT("gpu")), FString(TEXT("NVIDIA GeForce RTX 3060")));
		TestEqual(TEXT("read once: width"), Context->GetObjectField(TEXT("screen"))->GetIntegerField(TEXT("width")), 1920);
		TestEqual(TEXT("read once: engine_version"), Context->GetObjectField(TEXT("app"))->GetStringField(TEXT("engine_version")), FString(TEXT("5.4.4")));
	}
	{
		// Nothing known (a dedicated server with no engine values): no screen, no system, no engine_version.
		FHarness H;
		H.bHold = true;
		H.Device = FManalensDeviceDetails();
		H.Device.Gpu = TEXT("   ");
		H.Device.Cpu = TEXT("\t\n");
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Track(TEXT("level_start"));
		for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
		{
			TestFalse(TEXT("no screen"), ContextOf(Event)->HasField(TEXT("screen")));
			TestFalse(TEXT("no empty system object"), ContextOf(Event)->HasField(TEXT("system")));
			TestFalse(TEXT("no engine_version"), ContextOf(Event)->GetObjectField(TEXT("app"))->HasField(TEXT("engine_version")));
		}
	}
	{
		// Unknown and out-of-range values are left out; text is cleaned, trimmed, and cut.
		FHarness H;
		H.bHold = true;
		H.Device.ScreenWidth = 1920;
		H.Device.ScreenHeight = 0; // no height: no width and height, the rest of screen stays
		H.Device.Dpi = FManalensClient::DpiMax + 1;
		H.Device.RefreshRate = 0.0;
		H.Device.OsVersion = TEXT("no version");
		H.Device.Cpu = TEXT("  Intel(R)\tCore(TM) i7  ") + FString::ChrN(200, TEXT('C'));
		H.Device.CpuArch = TEXT("riscv");
		H.Device.CpuCores = FManalensClient::CpuCoresMax + 1;
		H.Device.MemoryBytes = 1024 * 1024 - 1; // under 1 MB
		H.Device.Gpu = TEXT("  ") + FString::ChrN(200, TEXT('G')) + TEXT("  ");
		H.Device.GpuDriver = TEXT("UnknownUserDriverVersion");
		H.Device.VramBytes = 0;
		H.Device.GraphicsApi = TEXT("D3D12");
		H.Device.DeviceModel = TEXT("  Pixel\x01 8  ");
		H.Device.EngineVersion = TEXT("5.4.4/custom");
		TSharedRef<FManalensClient> Client = H.Start();
		const TSharedPtr<FJsonObject> Context = ContextOf(Queued(*Client).Last());
		TestFalse(TEXT("no screen: no size, dpi over 10000, no refresh rate"), Context->HasField(TEXT("screen")));
		const TSharedPtr<FJsonObject> System = Context->GetObjectField(TEXT("system"));
		TestFalse(TEXT("no os_version without a digit"), System->HasField(TEXT("os_version")));
		TestEqual(TEXT("cpu: a tab is a space, trimmed, cut to 128"), System->GetStringField(TEXT("cpu")), (TEXT("Intel(R) Core(TM) i7  ") + FString::ChrN(200, TEXT('C'))).Left(FManalensClient::CpuMaxLength));
		TestFalse(TEXT("no cpu_arch outside the list"), System->HasField(TEXT("cpu_arch")));
		TestFalse(TEXT("no cpu_cores over 1024"), System->HasField(TEXT("cpu_cores")));
		TestFalse(TEXT("no memory_mb under 1 MB"), System->HasField(TEXT("memory_mb")));
		TestEqual(TEXT("gpu cut to 128"), System->GetStringField(TEXT("gpu")), FString::ChrN(FManalensClient::GpuMaxLength, TEXT('G')));
		TestFalse(TEXT("no engine placeholder as gpu_driver"), System->HasField(TEXT("gpu_driver")));
		TestFalse(TEXT("no vram_mb of 0"), System->HasField(TEXT("vram_mb")));
		TestFalse(TEXT("no graphics_api outside the list (lower case only)"), System->HasField(TEXT("graphics_api")));
		TestEqual(TEXT("device_model cleaned"), System->GetStringField(TEXT("device_model")), FString(TEXT("Pixel  8")));
		TestFalse(TEXT("no engine_version with a /"), Context->GetObjectField(TEXT("app"))->HasField(TEXT("engine_version")));
		TestFalse(TEXT("no memory_gb any more"), System->HasField(TEXT("memory_gb")));
	}
	{
		// The limits and the exact values: no bands.
		FHarness H;
		H.bHold = true;
		H.Device.ScreenWidth = FManalensClient::ScreenMaxPixels + 1;
		H.Device.Dpi = 458;
		H.Device.RefreshRate = 59.9400599;
		H.Device.OsPlatform = TEXT("macos");
		H.Device.OsVersion = TEXT("14.5.0");
		H.Device.CpuArch = TEXT("arm64");
		H.Device.CpuCores = 13;
		H.Device.MemoryBytes = 23ull * 1024 * 1024 * 1024 + 600ull * 1024 * 1024 + 1000; // 24152 MB and a little
		H.Device.VramBytes = 2047ull * 1024 * 1024 + 1;
		H.Device.GraphicsApi = TEXT("metal");
		TSharedRef<FManalensClient> Client = H.Start();
		const TSharedPtr<FJsonObject> Context = ContextOf(Queued(*Client).Last());
		const TSharedPtr<FJsonObject> Screen = Context->GetObjectField(TEXT("screen"));
		TestFalse(TEXT("no size over 100000 px"), Screen->HasField(TEXT("width")) || Screen->HasField(TEXT("height")));
		TestEqual(TEXT("dpi"), Screen->GetIntegerField(TEXT("dpi")), 458);
		TestEqual(TEXT("refresh_rate with two decimals"), Screen->GetNumberField(TEXT("refresh_rate")), 59.94);
		const TSharedPtr<FJsonObject> System = Context->GetObjectField(TEXT("system"));
		TestEqual(TEXT("os_version is the whole version"), System->GetStringField(TEXT("os_version")), FString(TEXT("14.5.0")));
		TestEqual(TEXT("cpu_arch"), System->GetStringField(TEXT("cpu_arch")), FString(TEXT("arm64")));
		TestEqual(TEXT("13 cores: exact"), System->GetIntegerField(TEXT("cpu_cores")), 13);
		TestEqual(TEXT("memory_mb rounds down"), System->GetIntegerField(TEXT("memory_mb")), 24152);
		TestEqual(TEXT("vram_mb rounds down"), System->GetIntegerField(TEXT("vram_mb")), 2047);
		TestEqual(TEXT("graphics_api"), System->GetStringField(TEXT("graphics_api")), FString(TEXT("metal")));
	}
	{
		// BeforeSend can read screen, system, and app but cannot change them.
		FHarness H;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		int32 Seen = 0;
		Client->BeforeSend = [&Seen](TSharedPtr<FJsonObject> Event)
		{
			const TSharedPtr<FJsonObject> Context = Event->GetObjectField(TEXT("context"));
			if (Context->GetObjectField(TEXT("system"))->GetStringField(TEXT("gpu")) == TEXT("NVIDIA GeForce RTX 3060"))
			{
				++Seen;
			}
			Context->GetObjectField(TEXT("system"))->SetStringField(TEXT("gpu"), TEXT("changed"));
			Context->GetObjectField(TEXT("system"))->SetField(TEXT("memory_mb"), MakeShared<FJsonValueNumber>(1));
			Context->RemoveField(TEXT("screen"));
			return Event;
		};
		Client->Track(TEXT("level_start"));
		const TSharedPtr<FJsonObject> Context = ContextOf(Queued(*Client).Last());
		TestEqual(TEXT("BeforeSend reads system"), Seen, 1);
		TestEqual(TEXT("gpu is the original"), Context->GetObjectField(TEXT("system"))->GetStringField(TEXT("gpu")), FString(TEXT("NVIDIA GeForce RTX 3060")));
		TestEqual(TEXT("memory_mb is the original"), Context->GetObjectField(TEXT("system"))->GetIntegerField(TEXT("memory_mb")), 32768);
		TestTrue(TEXT("screen is the original"), Context->HasField(TEXT("screen")));
		TestEqual(TEXT("engine_version is the original"), Context->GetObjectField(TEXT("app"))->GetStringField(TEXT("engine_version")), FString(TEXT("5.4.4")));
	}
	// The OS version rules (sdks/SPEC.md "OS version rules").
	struct FOsCase { const TCHAR* Platform; const TCHAR* Version; const TCHAR* Expected; };
	const FOsCase OsCases[] = {
		{TEXT("windows"), TEXT("10.0.19045"), TEXT("10.0.19045")},
		{TEXT("windows"), TEXT("10.0.22631"), TEXT("10.0.22631")},
		{TEXT("windows"), TEXT("10.0.22631.1.256.64bit"), TEXT("10.0.22631")},
		{TEXT("windows"), TEXT("10.0"), TEXT("10.0")},
		{TEXT("windows"), TEXT("6.1.7601"), TEXT("6.1.7601")},
		{TEXT("windows"), TEXT(" 10.0.22631 "), TEXT("10.0.22631")},
		{TEXT("windows"), TEXT("1234567.0.1"), TEXT("")},
		{TEXT("windows"), TEXT("10.0.1234567"), TEXT("")},
		{TEXT("macos"), TEXT("10.15.7"), TEXT("10.15.7")},
		{TEXT("macos"), TEXT("14.5.0"), TEXT("14.5.0")},
		{TEXT("macos"), TEXT("14.5 (Build 23F79)"), TEXT("14.5")},
		{TEXT("linux"), TEXT("6.5.0-41-generic"), TEXT("6.5.0")},
		{TEXT("linux"), TEXT("6.1.52-valve16-1-neptune-61"), TEXT("6.1.52")},
		{TEXT("linux"), TEXT("6"), TEXT("6")},
		{TEXT("linux"), TEXT("1.2.3.4.5"), TEXT("")},
		{TEXT("linux"), TEXT("ubuntu22.04"), TEXT("")},
		{TEXT("android"), TEXT("14"), TEXT("14")},
		{TEXT("ios"), TEXT("17.5.1"), TEXT("17.5.1")},
		{TEXT("windows"), TEXT("10."), TEXT("10")},
		{TEXT("windows"), TEXT("arch"), TEXT("")},
		{TEXT("windows"), TEXT(""), TEXT("")},
	};
	for (const FOsCase& Case : OsCases)
	{
		TestEqual(FString::Printf(TEXT("os_version of %s %s"), Case.Platform, Case.Version), FManalensClient::OsVersionOf(Case.Platform, Case.Version), FString(Case.Expected));
	}
	// The graphics_api mapping of GDynamicRHI->GetName().
	struct FApiCase { const TCHAR* Name; bool bEs; const TCHAR* Expected; };
	const FApiCase ApiCases[] = {
		{TEXT("D3D11"), false, TEXT("d3d11")},
		{TEXT("D3D12"), false, TEXT("d3d12")},
		{TEXT("Vulkan"), false, TEXT("vulkan")},
		{TEXT("Vulkan"), true, TEXT("vulkan")},
		{TEXT("Metal"), false, TEXT("metal")},
		{TEXT("OpenGL"), false, TEXT("opengl")},
		{TEXT("OpenGL"), true, TEXT("opengles")},
		{TEXT("Null"), false, TEXT("")},
		{TEXT(""), false, TEXT("")},
		{TEXT("AGX"), false, TEXT("other")},
	};
	for (const FApiCase& Case : ApiCases)
	{
		TestEqual(FString::Printf(TEXT("graphics_api of %s"), Case.Name), FManalensClient::GraphicsApiOf(Case.Name, Case.bEs), FString(Case.Expected));
	}
	TestEqual(TEXT("device model without the make"), FManalensClient::DeviceModelOf(TEXT("Google|Pixel 8")), FString(TEXT("Pixel 8")));
	TestEqual(TEXT("iOS device model"), FManalensClient::DeviceModelOf(TEXT("Apple|iPhone15,2")), FString(TEXT("iPhone15,2")));
	TestEqual(TEXT("device model without a make"), FManalensClient::DeviceModelOf(TEXT(" Pixel 8 ")), FString(TEXT("Pixel 8")));
	{
		// The engine reader runs here (headless, -nullrhi): no screen, no GPU, and the values it gives fit.
		const FManalensDeviceDetails Engine = FManalensClient::ReadEngineDeviceDetails();
		AddInfo(FString::Printf(TEXT("engine: %dx%d, dpi %d, %.2f Hz, os %s %s (sent as %s), cpu %s (%s), %d cores, %llu bytes, gpu %s %s, vram %llu, api %s, engine %s"),
			Engine.ScreenWidth, Engine.ScreenHeight, Engine.Dpi, Engine.RefreshRate, *Engine.OsPlatform, *Engine.OsVersion, *FManalensClient::OsVersionOf(Engine.OsPlatform, Engine.OsVersion),
			*Engine.Cpu, *Engine.CpuArch, Engine.CpuCores, Engine.MemoryBytes, *Engine.Gpu, *Engine.GpuDriver, Engine.VramBytes, *Engine.GraphicsApi, *Engine.EngineVersion));
		TestTrue(TEXT("the engine gives the core count"), Engine.CpuCores >= 1);
		TestTrue(TEXT("the engine gives the memory"), Engine.MemoryBytes > 0);
		TestFalse(TEXT("the engine gives the CPU architecture"), Engine.CpuArch.IsEmpty());
		TestTrue(TEXT("the engine version is major.minor.patch"), Engine.EngineVersion.StartsWith(TEXT("5.")));
		TestFalse(TEXT("the engine OS version gives a match"), FManalensClient::OsVersionOf(Engine.OsPlatform, Engine.OsVersion).IsEmpty());
		if (!FApp::CanEverRender())
		{
			TestTrue(TEXT("no GPU and no graphics_api without rendering"), Engine.Gpu.IsEmpty() && Engine.GraphicsApi.IsEmpty());
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensInstallReferrerTest, "Manalens.Android.InstallReferrer", Flags)
bool FManalensInstallReferrerTest::RunTest(const FString& Parameters)
{
	// A fake Play: counts the requests and keeps the last Done, so the test answers when it wants.
	struct FFakePlay
	{
		int32 Calls = 0;
		TFunction<void(const FManalensInstallReferrer&)> Done;
	};
	auto Launch = [](FHarness& H, const FManalensConfig& Config, FFakePlay& Play)
	{
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->RequestInstallReferrer = [&Play](TFunction<void(const FManalensInstallReferrer&)> Done)
		{
			++Play.Calls;
			Play.Done = MoveTemp(Done);
		};
		return Client;
	};
	auto Answer = [](int32 Code, const FString& Referrer = FString(), int64 Click = 0, int64 Begin = 0)
	{
		FManalensInstallReferrer Out;
		Out.ResponseCode = Code;
		Out.Referrer = Referrer;
		Out.ReferrerClickSeconds = Click;
		Out.InstallBeginSeconds = Begin;
		return Out;
	};
	auto Referrers = [](const FManalensClient& Client)
	{
		TArray<TSharedPtr<FJsonObject>> Out;
		for (const TSharedPtr<FJsonObject>& Event : Queued(Client))
		{
			if (NameOf(Event) == FManalensClient::InstallReferrerEvent)
			{
				Out.Add(Event);
			}
		}
		return Out;
	};
	{
		// OK: one track event with the referrer and the times that are not 0, then never again.
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("play");
		{
			FFakePlay Play;
			TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
			TestEqual(TEXT("not asked before Update()"), Play.Calls, 0);
			Client->Update();
			Client->Update();
			TestEqual(TEXT("asked once per launch"), Play.Calls, 1);
			TestEqual(TEXT("no event before the answer"), Referrers(*Client).Num(), 0);
			Play.Done(Answer(FManalensInstallReferrer::Ok, TEXT("utm_source=google-play&utm_medium=organic"), 1700000000, 0));
			const TArray<TSharedPtr<FJsonObject>> Events = Referrers(*Client);
			if (TestEqual(TEXT("one install_referrer event"), Events.Num(), 1))
			{
				TestEqual(TEXT("a track event"), Events[0]->GetStringField(TEXT("type")), FString(TEXT("track")));
				const TSharedPtr<FJsonObject> Properties = Events[0]->GetObjectField(TEXT("properties"));
				TestEqual(TEXT("referrer"), Properties->GetStringField(TEXT("referrer")), FString(TEXT("utm_source=google-play&utm_medium=organic")));
				TestEqual(TEXT("referrer_click_s"), Properties->GetNumberField(TEXT("referrer_click_s")), 1700000000.0);
				TestFalse(TEXT("no install_begin_s of 0"), Properties->HasField(TEXT("install_begin_s")));
				TestEqual(TEXT("only these properties"), Properties->Values.Num(), 2);
			}
			Play.Done(Answer(FManalensInstallReferrer::Ok, TEXT("utm_source=again"), 1, 1));
			TestEqual(TEXT("a second answer is ignored"), Referrers(*Client).Num(), 1);
		}
		{
			FFakePlay Play;
			TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
			Client->Update();
			TestEqual(TEXT("sent: not asked at the next launch"), Play.Calls, 0);
		}
	}
	{
		// Only on a build from Google Play: storefront play, or not set.
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("steam");
		FFakePlay Play;
		TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
		Client->Update();
		TestEqual(TEXT("storefront steam: not asked"), Play.Calls, 0);
		FHarness H2;
		H2.bHold = true;
		FManalensConfig Unset = H2.Config();
		Unset.Storefront.Reset();
		FFakePlay Play2;
		TSharedRef<FManalensClient> Client2 = Launch(H2, Unset, Play2);
		Client2->Update();
		TestEqual(TEXT("storefront not set: asked"), Play2.Calls, 1);
	}
	{
		// No platform hook (not Android): nothing happens.
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("play");
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->Update();
		TestEqual(TEXT("no hook: no event"), Referrers(*Client).Num(), 0);
	}
	{
		// Consent: not asked before it; asked after SetConsent(true).
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("play");
		Config.bConsentRequired = true;
		FFakePlay Play;
		TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
		Client->Update();
		TestEqual(TEXT("no consent: not asked"), Play.Calls, 0);
		Client->SetConsent(true);
		Client->Update();
		TestEqual(TEXT("after consent: asked"), Play.Calls, 1);
		// Consent withdrawn before the answer: no event, and not remembered.
		Client->SetConsent(false);
		Play.Done(Answer(FManalensInstallReferrer::Ok, TEXT("utm_source=google-play")));
		Client->SetConsent(true);
		TestEqual(TEXT("withdrawn: no event"), Referrers(*Client).Num(), 0);
		FFakePlay Next;
		TSharedRef<FManalensClient> Relaunch = Launch(H, Config, Next);
		Relaunch->Update();
		TestEqual(TEXT("withdrawn: asked again at the next launch"), Next.Calls, 1);
	}
	{
		// SERVICE_UNAVAILABLE, SERVICE_DISCONNECTED, or no answer: asked again at the next launch.
		for (const int32 Code : { FManalensInstallReferrer::ServiceUnavailable, FManalensInstallReferrer::ServiceDisconnected, FManalensInstallReferrer::NoAnswer, 4 })
		{
			FHarness H;
			H.bHold = true;
			FManalensConfig Config = H.Config();
			Config.Storefront = TEXT("play");
			FFakePlay Play;
			TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
			Client->Update();
			Play.Done(Answer(Code));
			Client->Update();
			TestEqual(FString::Printf(TEXT("code %d: not asked again in this launch"), Code), Play.Calls, 1);
			TestEqual(FString::Printf(TEXT("code %d: no event"), Code), Referrers(*Client).Num(), 0);
			FFakePlay Next;
			TSharedRef<FManalensClient> Relaunch = Launch(H, Config, Next);
			Relaunch->Update();
			TestEqual(FString::Printf(TEXT("code %d: asked again at the next launch"), Code), Next.Calls, 1);
		}
		// Play never answers: asked again at the next launch.
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("play");
		{
			FFakePlay Play;
			TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
			Client->Update();
		}
		FFakePlay Next;
		TSharedRef<FManalensClient> Relaunch = Launch(H, Config, Next);
		Relaunch->Update();
		TestEqual(TEXT("no answer: asked again at the next launch"), Next.Calls, 1);
	}
	{
		// FEATURE_NOT_SUPPORTED and DEVELOPER_ERROR: remembered, never asked again.
		for (const int32 Code : { FManalensInstallReferrer::FeatureNotSupported, FManalensInstallReferrer::DeveloperError })
		{
			FHarness H;
			H.bHold = true;
			FManalensConfig Config = H.Config();
			Config.Storefront = TEXT("play");
			FFakePlay Play;
			TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
			Client->Update();
			Play.Done(Answer(Code));
			TestEqual(FString::Printf(TEXT("code %d: no event"), Code), Referrers(*Client).Num(), 0);
			FFakePlay Next;
			TSharedRef<FManalensClient> Relaunch = Launch(H, Config, Next);
			Relaunch->Update();
			TestEqual(FString::Printf(TEXT("code %d: never asked again"), Code), Next.Calls, 0);
		}
	}
	{
		// A long referrer is cut to 1024 characters; an empty one sends the event without it.
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("play");
		FFakePlay Play;
		TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
		Client->Update();
		Play.Done(Answer(FManalensInstallReferrer::Ok, FString::ChrN(2000, TEXT('a')), 0, 1700000100));
		const TArray<TSharedPtr<FJsonObject>> Events = Referrers(*Client);
		if (TestEqual(TEXT("long referrer: one event"), Events.Num(), 1))
		{
			const TSharedPtr<FJsonObject> Properties = Events[0]->GetObjectField(TEXT("properties"));
			TestEqual(TEXT("cut to 1024"), Properties->GetStringField(TEXT("referrer")).Len(), FManalensClient::MaxString);
			TestFalse(TEXT("no referrer_click_s of 0"), Properties->HasField(TEXT("referrer_click_s")));
			TestEqual(TEXT("install_begin_s"), Properties->GetNumberField(TEXT("install_begin_s")), 1700000100.0);
		}
		FHarness H2;
		H2.bHold = true;
		FFakePlay Play2;
		FManalensConfig Config2 = H2.Config();
		Config2.Storefront = TEXT("play");
		TSharedRef<FManalensClient> Client2 = Launch(H2, Config2, Play2);
		Client2->Update();
		Play2.Done(Answer(FManalensInstallReferrer::Ok, TEXT("")));
		const TArray<TSharedPtr<FJsonObject>> Empty = Referrers(*Client2);
		if (TestEqual(TEXT("empty referrer: one event"), Empty.Num(), 1))
		{
			TestFalse(TEXT("empty referrer: no referrer property"), Empty[0]->GetObjectField(TEXT("properties"))->HasField(TEXT("referrer")));
		}
		FFakePlay Next;
		TSharedRef<FManalensClient> Relaunch = Launch(H2, Config2, Next);
		Relaunch->Update();
		TestEqual(TEXT("empty referrer: not asked again"), Next.Calls, 0);
	}
	{
		// An answer after the client is gone does nothing.
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.Storefront = TEXT("play");
		FFakePlay Play;
		{
			TSharedRef<FManalensClient> Client = Launch(H, Config, Play);
			Client->Update();
		}
		Play.Done(Answer(FManalensInstallReferrer::Ok, TEXT("utm_source=late")));
		TestEqual(TEXT("late answer: asked once"), Play.Calls, 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensStoreAppIdTest, "Manalens.Context.StoreAppId", Flags)
bool FManalensStoreAppIdTest::RunTest(const FString& Parameters)
{
	AddExpectedMessagePlain(TEXT("store app ID must be 1 to 10 digits"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 7);
	AddExpectedMessagePlain(TEXT("not 1 to 10 digits; not sent"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	// The distinct store_app_id values of the queued events ("" for none).
	auto SentIds = [](const FManalensClient& Client)
	{
		TArray<FString> Out;
		for (const TSharedPtr<FJsonObject>& Event : Queued(Client))
		{
			FString Value;
			Event->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->TryGetStringField(TEXT("store_app_id"), Value);
			Out.AddUnique(Value);
		}
		return Out;
	};
	auto Launch = [](FHarness& H, const FString& Option, TFunction<FString()> Store)
	{
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->ReadStoreAppId = MoveTemp(Store);
		FManalensConfig Config = H.Config();
		Config.StoreAppId = Option;
		Client->Init(Config);
		Client->Track(TEXT("level_start"));
		return Client;
	};
	const TArray<FString> None = { FString() };
	{
		// No option and no store API: no key.
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), nullptr);
		TestTrue(TEXT("game_open and level_start are queued"), Queued(*Client).Num() > 1);
		TestEqual(TEXT("no option, no store: no key"), SentIds(*Client), None);
	}
	for (const TPair<const TCHAR*, const TCHAR*>& Case : TArray<TPair<const TCHAR*, const TCHAR*>>{ { TEXT("1234560"), TEXT("1234560") }, { TEXT(" 480 "), TEXT("480") }, { TEXT("1234567890"), TEXT("1234567890") } })
	{
		// The option, on every event (also game_open).
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, Case.Key, nullptr);
		TestEqual(FString::Printf(TEXT("option \"%s\""), Case.Key), SentIds(*Client), TArray<FString>{ FString(Case.Value) });
		TestTrue(TEXT("game_open is queued, with the key"), Names(Queued(*Client)).Contains(TEXT("game_open")));
	}
	for (const TCHAR* Bad : { TEXT("12345678901"), TEXT("12a"), TEXT("-5"), TEXT("1.5"), TEXT("0x10"), TEXT("12 34"), TEXT("\u0661\u0662") })
	{
		// Not 1 to 10 digits: dropped.
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, Bad, nullptr);
		TestEqual(FString::Printf(TEXT("option \"%s\" is dropped"), Bad), SentIds(*Client), None);
	}
	{
		// The store API: no code from the game.
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), []() { return FString(TEXT("480")); });
		TestEqual(TEXT("the Steam App ID on every event"), SentIds(*Client), TArray<FString>{ FString(TEXT("480")) });
		TestEqual(TEXT("GetStoreAppId"), Client->GetStoreAppId(), FString(TEXT("480")));
	}
	{
		// The option wins, and the store is not read.
		FHarness H;
		int32 Reads = 0;
		TSharedRef<FManalensClient> Client = Launch(H, TEXT("1234560"), [&Reads]() { ++Reads; return FString(TEXT("480")); });
		TestEqual(TEXT("the option wins"), SentIds(*Client), TArray<FString>{ FString(TEXT("1234560")) });
		TestEqual(TEXT("the store is not read"), Reads, 0);
	}
	{
		// Steam starts after the plugin ("0" at first): read again every 10 s.
		FHarness H;
		int32 Reads = 0;
		FString Steam = TEXT("0");
		TSharedRef<FManalensClient> Client = Launch(H, FString(), [&Reads, &Steam]() { ++Reads; return Steam; });
		TestEqual(TEXT("one read at Init"), Reads, 1);
		Client->Update();
		TestEqual(TEXT("not again before 10 s"), Reads, 1);
		TestEqual(TEXT("no key before Steam starts"), SentIds(*Client), None);
		Steam = TEXT("480");
		H.Time += FManalensClient::StoreAppIdRetrySeconds;
		Client->Update();
		TestEqual(TEXT("read again after 10 s"), Reads, 2);
		TestEqual(TEXT("the late App ID"), Client->GetStoreAppId(), FString(TEXT("480")));
		H.Time += FManalensClient::StoreAppIdRetrySeconds;
		Client->Update();
		TestEqual(TEXT("no read once it has a value"), Reads, 2);
		Client->Track(TEXT("level_end"));
		const TArray<TSharedPtr<FJsonObject>> Events = Queued(*Client);
		TestEqual(TEXT("a later event has it"), Events.Last()->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->GetStringField(TEXT("store_app_id")), FString(TEXT("480")));
	}
	{
		// The reads stop after StoreAppIdReads.
		FHarness H;
		int32 Reads = 0;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), [&Reads]() { ++Reads; return FString(); });
		for (int32 Index = 0; Index < 20; ++Index)
		{
			H.Time += FManalensClient::StoreAppIdRetrySeconds;
			Client->Update();
		}
		TestEqual(TEXT("at most StoreAppIdReads reads"), Reads, FManalensClient::StoreAppIdReads);
		TestTrue(TEXT("no value"), Client->GetStoreAppId().IsEmpty());
	}
	{
		// A store value that is not digits is not sent, and not read again.
		FHarness H;
		int32 Reads = 0;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), [&Reads]() { ++Reads; return FString(TEXT("app-480")); });
		H.Time += FManalensClient::StoreAppIdRetrySeconds;
		Client->Update();
		TestEqual(TEXT("one read"), Reads, 1);
		TestEqual(TEXT("not sent"), SentIds(*Client), None);
	}
	TestTrue(TEXT("0 is digits"), FManalensClient::IsStoreAppId(TEXT("0")));
	TestTrue(TEXT("10 digits"), FManalensClient::IsStoreAppId(TEXT("4294967295")));
	TestFalse(TEXT("empty"), FManalensClient::IsStoreAppId(FString()));
	TestFalse(TEXT("11 digits"), FManalensClient::IsStoreAppId(TEXT("12345678901")));
	TestFalse(TEXT("a full-width digit"), FManalensClient::IsStoreAppId(TEXT("\uFF11")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensStorefrontSteamTest, "Manalens.Context.StorefrontFromSteam", Flags)
bool FManalensStorefrontSteamTest::RunTest(const FString& Parameters)
{
	// P-2978: with no Storefront set, the Steam App ID that the plugin reads from
	// the Steam Online Subsystem sets the storefront steam. A storefront that the
	// developer set wins.
	AddExpectedMessagePlain(TEXT("not 1 to 10 digits; not sent"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	auto Storefronts = [](const FManalensClient& Client)
	{
		TArray<FString> Out;
		for (const TSharedPtr<FJsonObject>& Event : Queued(Client))
		{
			FString Value;
			Event->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->TryGetStringField(TEXT("storefront"), Value);
			Out.Add(Value);
		}
		return Out;
	};
	auto Distinct = [](const TArray<FString>& Values)
	{
		TArray<FString> Out;
		for (const FString& Value : Values)
		{
			Out.AddUnique(Value);
		}
		return Out;
	};
	auto Launch = [](FHarness& H, const FString& Storefront, const FString& StoreAppId, TFunction<FString()> Store)
	{
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->ReadStoreAppId = MoveTemp(Store);
		FManalensConfig Config = H.Config();
		Config.Storefront = Storefront;
		Config.StoreAppId = StoreAppId;
		Client->Init(Config);
		Client->Track(TEXT("level_start"));
		return Client;
	};
	const TArray<FString> None = { FString() };
	const TArray<FString> Steam = { FString(TEXT("steam")) };
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), FString(), []() { return FString(TEXT("480")); });
		TestTrue(TEXT("game_open is queued"), Names(Queued(*Client)).Contains(TEXT("game_open")));
		TestEqual(TEXT("no Storefront, the Steam App ID: steam on every event"), Distinct(Storefronts(*Client)), Steam);
	}
	for (const TCHAR* Set : { TEXT("itch"), TEXT("epic"), TEXT("other") })
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, Set, FString(), []() { return FString(TEXT("480")); });
		TestEqual(FString::Printf(TEXT("Storefront %s wins"), Set), Distinct(Storefronts(*Client)), TArray<FString>{ FString(Set) });
		TestEqual(TEXT("the App ID is still sent"), Client->GetStoreAppId(), FString(TEXT("480")));
	}
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), FString(), nullptr);
		TestEqual(TEXT("no Steam: no storefront"), Distinct(Storefronts(*Client)), None);
	}
	{
		// The Store App ID option: Steam is still read for the storefront, and the option stays the App ID.
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), TEXT("1234560"), []() { return FString(TEXT("480")); });
		TestEqual(TEXT("the option and Steam: steam"), Distinct(Storefronts(*Client)), Steam);
		TestEqual(TEXT("the option is still the App ID"), Client->GetStoreAppId(), FString(TEXT("1234560")));
	}
	{
		// The Store App ID option without Steam: no storefront.
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), TEXT("1234560"), nullptr);
		TestEqual(TEXT("the option without Steam: no storefront"), Distinct(Storefronts(*Client)), None);
	}
	{
		// Storefront and Store App ID both set: Steam is not read.
		FHarness H;
		int32 Reads = 0;
		TSharedRef<FManalensClient> Client = Launch(H, TEXT("itch"), TEXT("1234560"), [&Reads]() { ++Reads; return FString(TEXT("480")); });
		TestEqual(TEXT("both set: Steam is not read"), Reads, 0);
		TestEqual(TEXT("both set: the storefront"), Distinct(Storefronts(*Client)), TArray<FString>{ FString(TEXT("itch")) });
	}
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = Launch(H, FString(), FString(), []() { return FString(TEXT("app-480")); });
		TestEqual(TEXT("an App ID that is not digits: no storefront"), Distinct(Storefronts(*Client)), None);
	}
	{
		// Steam starts after the plugin: the events after the read have steam.
		FHarness H;
		FString Value = TEXT("0");
		TSharedRef<FManalensClient> Client = Launch(H, FString(), FString(), [&Value]() { return Value; });
		const int32 Before = Client->GetQueueSize();
		TestEqual(TEXT("no storefront before Steam starts"), Distinct(Storefronts(*Client)), None);
		Value = TEXT("480");
		H.Time += FManalensClient::StoreAppIdRetrySeconds;
		Client->Update();
		Client->Track(TEXT("level_end"));
		const TArray<FString> All = Storefronts(*Client);
		TestEqual(TEXT("the event after the read has steam"), All.Last(), FString(TEXT("steam")));
		TestEqual(TEXT("the earlier events are unchanged"), Distinct(TArray<FString>(All.GetData(), Before)), None);
	}
	return true;
}

namespace
{
	TArray<FRequest> LinkRequests(const FHarness& H)
	{
		TArray<FRequest> Out;
		for (const FRequest& Request : H.Requests)
		{
			if (Request.Url.EndsWith(TEXT("/v0/link")))
			{
				Out.Add(Request);
			}
		}
		return Out;
	}

	TArray<uint8> SteamTicket()
	{
		return { 20, 0, 0, 0, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25 };
	}

	const TCHAR* SteamTicketHex = TEXT("140000000a0b0c0d0e0f10111213141516171819");

	/** A started client whose first batch (game_open, session_start) is sent, with the link answers recorded. */
	TSharedRef<FManalensClient> StartLinker(FHarness& H, TArray<FString>& Answers, const FManalensConfig& Config)
	{
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->OnSteamLinked = [&Answers](bool bLinked, int32 Status, const FString& Code) { Answers.Add(FString::Printf(TEXT("%s %d %s"), bLinked ? TEXT("linked") : TEXT("failed"), Status, *Code).TrimEnd()); };
		Client->Update();
		return Client;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensTraitsTest, "Manalens.Traits.AnonymousUserAndConsent", Flags)
bool FManalensTraitsTest::RunTest(const FString& Parameters)
{
	AddExpectedMessagePlain(TEXT("protected traits"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("needs at least one trait"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	{
		FHarness H;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Traits(Object({ { TEXT("level"), Num(3) }, { TEXT("difficulty"), Str(TEXT("hard")) }, { TEXT("note"), MakeShared<FJsonValueNull>() } }));
		Client->Traits(Object({ { TEXT("email"), Str(TEXT("ana@example.com")) }, { TEXT("itch_user_id"), Str(TEXT("9")) }, { TEXT("plan"), Str(TEXT("pro")) } }));
		Client->Traits(Object({ { TEXT("stripe_customer_id"), Str(TEXT("cus_1")) } }));
		Client->Traits(Object({}));
		Client->Identify(TEXT("player_7"));
		Client->Traits(Object({ { TEXT("level"), Num(4) } }));
		TArray<TSharedPtr<FJsonObject>> Traits;
		for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
		{
			if (Event->GetStringField(TEXT("type")) == TEXT("traits"))
			{
				Traits.Add(Event);
			}
		}
		if (!TestEqual(TEXT("three traits events"), Traits.Num(), 3))
		{
			return false;
		}
		TestFalse(TEXT("no event name"), Traits[0]->HasField(TEXT("event")));
		TestFalse(TEXT("no user ID before identify"), Traits[0]->HasField(TEXT("user_id")));
		TestEqual(TEXT("the anonymous ID"), Traits[0]->GetStringField(TEXT("anonymous_id")), Client->GetAnonymousId());
		TestEqual(TEXT("traits"), Traits[0]->GetObjectField(TEXT("traits"))->GetStringField(TEXT("difficulty")), FString(TEXT("hard")));
		TestTrue(TEXT("null kept"), Traits[0]->GetObjectField(TEXT("traits"))->HasTypedField<EJson::Null>(TEXT("note")));
		TestEqual(TEXT("protected traits dropped"), Traits[1]->GetObjectField(TEXT("traits"))->Values.Num(), 1);
		TestFalse(TEXT("no email in the queue"), FString::Join(Client->GetQueuedEvents(), TEXT("")).Contains(TEXT("ana@example.com")));
		TestEqual(TEXT("user ID after identify"), Traits[2]->GetStringField(TEXT("user_id")), FString(TEXT("player_7")));
	}
	{
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.bConsentRequired = true;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		Client->Traits(Object({ { TEXT("level"), Num(1) }, { TEXT("mode"), Str(TEXT("easy")) } }));
		Client->Traits(Object({ { TEXT("level"), Num(2) } }));
		TestEqual(TEXT("nothing before consent"), Client->GetQueueSize(), 0);
		Client->SetConsent(true);
		int32 Count = 0;
		for (const TSharedPtr<FJsonObject>& Event : Queued(*Client))
		{
			if (Event->GetStringField(TEXT("type")) == TEXT("traits"))
			{
				++Count;
				TestEqual(TEXT("merged level"), Event->GetObjectField(TEXT("traits"))->GetNumberField(TEXT("level")), 2.0);
				TestEqual(TEXT("merged mode"), Event->GetObjectField(TEXT("traits"))->GetStringField(TEXT("mode")), FString(TEXT("easy")));
			}
		}
		TestEqual(TEXT("one traits event after consent"), Count, 1);
		Client->SetConsent(false);
		Client->Traits(Object({ { TEXT("level"), Num(3) } }));
		Client->Reset();
		Client->SetConsent(true);
		TestFalse(TEXT("no traits from before Reset()"), FString::Join(Client->GetQueuedEvents(), TEXT("")).Contains(TEXT("\"traits\"")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensLinkTest, "Manalens.Link.SteamTicket", Flags)
bool FManalensLinkTest::RunTest(const FString& Parameters)
{
	AddExpectedMessagePlain(TEXT("LinkSteamTicket() failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("needs a ticket of 16 to 2048 bytes"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("needs 32 to 4096 hex characters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	// Success: the hex ticket and the anonymous ID to the API host, from Update().
	{
		FHarness H;
		TArray<FString> Answers;
		FManalensConfig Config = H.Config();
		Config.Endpoint = TEXT("https://events.manalens.dev/");
		TSharedRef<FManalensClient> Client = StartLinker(H, Answers, Config);
		TestEqual(TEXT("API URL"), Client->GetLinkUrl(), FString(TEXT("https://api.manalens.dev/v0/link")));
		H.Status = 200;
		Client->LinkSteamTicket(SteamTicket());
		TestEqual(TEXT("sent from Update()"), LinkRequests(H).Num(), 0);
		Client->Update();
		const TArray<FRequest> Links = LinkRequests(H);
		if (TestEqual(TEXT("one link request"), Links.Num(), 1))
		{
			TestEqual(TEXT("body"), Links[0].Body, FString::Printf(TEXT("{\"provider\":\"steam\",\"ticket\":\"%s\",\"anonymous_id\":\"%s\"}"), SteamTicketHex, *Client->GetAnonymousId()));
			TestTrue(TEXT("publishable key header"), Links[0].Headers.Contains(TPair<FString, FString>(TEXT("x-publishable-key"), SyntheticKey())));
		}
		TestEqual(TEXT("answer"), FString::Join(Answers, TEXT("|")), FString(TEXT("linked 200")));
		Client->Update();
		TestEqual(TEXT("sent once"), LinkRequests(H).Num(), 1);
		Client->LinkSteamTicket({ 1, 2, 3 });
		Client->LinkSteamTicketHex(TEXT("abc"));
		Client->LinkSteamTicketHex(SteamTicketHex);
		Client->Update();
		TestEqual(TEXT("the hex form, uppercase or lowercase"), LinkRequests(H).Num(), 2);
	}
	// ApiEndpoint wins; another host is used as it is.
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.ApiEndpoint = TEXT("https://example.com/mana/");
		TestEqual(TEXT("ApiEndpoint"), H.Start(Config)->GetLinkUrl(), FString(TEXT("https://example.com/mana/v0/link")));
		TestEqual(TEXT("other host"), H.Start()->GetLinkUrl(), FString(TEXT("https://collector.test/v0/link")));
	}
	// A refusal or a network error is not sent again.
	const TPair<int32, const TCHAR*> Refusals[] = { { 400, TEXT("STEAM_TICKET_INVALID") }, { 401, TEXT("UNAUTHORIZED") }, { 403, TEXT("FORBIDDEN") }, { 409, TEXT("STEAM_NOT_CONNECTED") }, { 502, TEXT("STEAM_UNAVAILABLE") }, { 503, TEXT("NOT_CONFIGURED") }, { 0, TEXT("NETWORK_ERROR") } };
	for (const TPair<int32, const TCHAR*>& Refusal : Refusals)
	{
		FHarness H;
		TArray<FString> Answers;
		TSharedRef<FManalensClient> Client = StartLinker(H, Answers, H.Config());
		H.Status = Refusal.Key;
		H.ResponseBody = FString::Printf(TEXT("{\"error\":{\"code\":\"%s\",\"message\":\"no\"}}"), Refusal.Value);
		Client->LinkSteamTicket(SteamTicket());
		for (int32 Tick = 0; Tick < 3; ++Tick)
		{
			H.Time += 120;
			Client->Update();
		}
		TestEqual(FString::Printf(TEXT("HTTP %d: one request"), Refusal.Key), LinkRequests(H).Num(), 1);
		TestEqual(FString::Printf(TEXT("HTTP %d: answer"), Refusal.Key), FString::Join(Answers, TEXT("|")), FString::Printf(TEXT("failed %d %s"), Refusal.Key, Refusal.Value));
	}
	// A 429 with Retry-After: one more try after the wait, then no loop. Over 60 s: no wait.
	{
		FHarness H;
		TArray<FString> Answers;
		TSharedRef<FManalensClient> Client = StartLinker(H, Answers, H.Config());
		H.Status = 429;
		H.RetryAfter = TEXT("2");
		H.ResponseBody = TEXT("{\"error\":{\"code\":\"RATE_LIMITED\"}}");
		Client->LinkSteamTicket(SteamTicket());
		Client->Update();
		H.Time += 1;
		Client->Update();
		TestEqual(TEXT("429: waits"), LinkRequests(H).Num(), 1);
		H.Time += 1.5;
		Client->Update();
		TestEqual(TEXT("429: one more try"), LinkRequests(H).Num(), 2);
		H.Time += 120;
		Client->Update();
		TestEqual(TEXT("429: no loop"), LinkRequests(H).Num(), 2);
		TestEqual(TEXT("429: answer"), FString::Join(Answers, TEXT("|")), FString(TEXT("failed 429 RATE_LIMITED")));
		Answers.Reset();
		H.RetryAfter = TEXT("120");
		Client->LinkSteamTicket(SteamTicket());
		Client->Update();
		H.Time += 200;
		Client->Update();
		TestEqual(TEXT("Retry-After over 60 s: no wait"), LinkRequests(H).Num(), 3);
	}
	// Consent withdrawn or Reset() during the wait: no second request.
	for (int32 Change = 0; Change < 2; ++Change)
	{
		FHarness H;
		TArray<FString> Answers;
		TSharedRef<FManalensClient> Client = StartLinker(H, Answers, H.Config());
		H.Status = 429;
		H.RetryAfter = TEXT("2");
		Client->LinkSteamTicket(SteamTicket());
		Client->Update();
		if (Change == 0)
		{
			Client->SetConsent(false);
		}
		else
		{
			Client->Reset();
		}
		H.Time += 3;
		Client->Update();
		TestEqual(Change == 0 ? TEXT("SetConsent(false): no second request") : TEXT("Reset(): no second request"), LinkRequests(H).Num(), 1);
		TestEqual(TEXT("answer"), FString::Join(Answers, TEXT("|")), FString(Change == 0 ? TEXT("failed 0 CONSENT_REQUIRED") : TEXT("failed 0 IDENTITY_CHANGED")));
	}
	// Before consent: held until SetConsent(true).
	{
		FHarness H;
		TArray<FString> Answers;
		FManalensConfig Config = H.Config();
		Config.bConsentRequired = true;
		TSharedRef<FManalensClient> Client = StartLinker(H, Answers, Config);
		Client->LinkSteamTicket(SteamTicket());
		Client->Update();
		TestEqual(TEXT("nothing before consent"), LinkRequests(H).Num(), 0);
		Client->SetConsent(true);
		Client->Update();
		TestEqual(TEXT("sent after consent"), LinkRequests(H).Num(), 1);
	}
	return true;
}

// ---------------------------------------------------------------------------
// Crash stacks (P-2831): the engine's CrashContext.runtime-xml added to game_crash.

#if WITH_DEV_AUTOMATION_TESTS

namespace ManalensCrashTests
{
	/** From a macOS shipping build with the crash reporter (UE 5.8, a null write in CrashSpikeDeepFunction), shortened. */
	const TCHAR* MacContext = TEXT(
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<FGenericCrashContext>\n<RuntimeProperties>\n"
		"<CrashVersion>3</CrashVersion>\n<CrashGUID>UECC-Mac-0F9337F42941216AFA6ADD9A59CE0BA8_0000</CrashGUID>\n"
		"<IsEnsure>false</IsEnsure>\n<IsAssert>false</IsAssert>\n<CrashType>Crash</CrashType>\n<ErrorMessage>Caught signal</ErrorMessage>\n"
		"<CallStack>0x047baa34 CrashSpike-Mac-Shipping!CrashSpikeDeepFunction(int*) [UnknownFile]) \n"
		"0x047ba9cc CrashSpike-Mac-Shipping!TBaseFunctorDelegateInstance&lt;bool (float), FDefaultDelegateUserPolicy, FCrashSpikeModule::StartupModule()::&apos;lambda&apos;(float)&gt;::Execute(float) const [UnknownFile]) \n"
		"0x00736ac4 CrashSpike-Mac-Shipping!FTSTicker::Tick(float) [UnknownFile]) \n"
		"0x047ac8b0 CrashSpike-Mac-Shipping!FEngineLoop::Tick() [UnknownFile]) \n"
		"0x047adc0c CrashSpike-Mac-Shipping!GuardedMain(char16_t const*) [UnknownFile]) \n"
		"</CallStack>\n<PCallStack></PCallStack>\n<GameName>UE-CrashSpike</GameName>\n<BuildConfiguration>Shipping</BuildConfiguration>\n"
		"</RuntimeProperties>\n</FGenericCrashContext>\n");

	/** A Windows shipping build without symbols (the CrashContext format, written by the game before the crash reporter starts). */
	const TCHAR* WindowsContext = TEXT(
		"<FGenericCrashContext><RuntimeProperties><CrashType>Crash</CrashType>"
		"<ErrorMessage>Unhandled Exception: EXCEPTION_ACCESS_VIOLATION writing address 0x0000000000000000\n\nC:\\Users\\alex\\Games\\MyGame</ErrorMessage>"
		"<CallStack>0x00007ff6a1b2c3d4 MyGame-Win64-Shipping.exe!UnknownFunction []\n0x00007ff6a1b2c3e5 MyGame-Win64-Shipping.exe!UnknownFunction []\n0x00007ffb30001111 KERNEL32.DLL!UnknownFunction []\n</CallStack>"
		"<GameName>UE-MyGame</GameName></RuntimeProperties></FGenericCrashContext>");

	/** Writes a crash folder with a CrashContext.runtime-xml under Dir/Crashes. */
	FString WriteCrashFolder(const FString& Dir, const FString& Name, const FString& Xml)
	{
		const FString Path = FPaths::Combine(Dir, TEXT("Crashes"), Name, TEXT("CrashContext.runtime-xml"));
		FFileHelper::SaveStringToFile(Xml, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		return Path;
	}

	double RealNow()
	{
		return static_cast<double>((FDateTime::UtcNow() - FDateTime(1970, 1, 1)).GetTicks()) / ETimespan::TicksPerSecond;
	}

	/** The properties of the newest queued game_crash (the queue keeps the earlier ones). */
	TSharedPtr<FJsonObject> CrashProps(const FManalensClient& Client)
	{
		TSharedPtr<FJsonObject> Last;
		for (const TSharedPtr<FJsonObject>& Event : ManalensTests::Queued(Client))
		{
			if (ManalensTests::NameOf(Event) == TEXT("game_crash"))
			{
				Last = Event->GetObjectField(TEXT("properties"));
			}
		}
		return Last;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensCrashParseTest, "Manalens.Crash.ParseCrashContext", ManalensTests::Flags)
bool FManalensCrashParseTest::RunTest(const FString& Parameters)
{
	using namespace ManalensCrashTests;
	const TSharedPtr<FJsonObject> Mac = FManalensClient::ParseCrashContext(MacContext, TEXT("CrashSpike"), { TEXT("/Users/alex") });
	if (TestTrue(TEXT("macOS context parsed"), Mac.IsValid()))
	{
		TArray<FString> Frames;
		Mac->GetStringField(TEXT("stack")).ParseIntoArrayLines(Frames);
		TestEqual(TEXT("top frame"), Frames[0], FString(TEXT("CrashSpike-Mac-Shipping!CrashSpikeDeepFunction(int*)")));
		TestTrue(TEXT("entities decoded"), Frames[1].Contains(TEXT("TBaseFunctorDelegateInstance<bool (float)")) && Frames[1].Contains(TEXT("'lambda'")));
		TestEqual(TEXT("five frames"), Frames.Num(), 5);
		TestEqual(TEXT("macOS gives no signal number"), Mac->GetStringField(TEXT("error_type")), FString(TEXT("crash")));
		TestEqual(TEXT("message"), Mac->GetStringField(TEXT("message")), FString(TEXT("Caught signal")));
		TestEqual(TEXT("source"), Mac->GetStringField(TEXT("crash_source")), FString(TEXT("unreal_crash_folder")));
		TestTrue(TEXT("names count as symbols"), Mac->GetBoolField(TEXT("symbolicated")));
		TestEqual(TEXT("fingerprint"), Mac->GetStringField(TEXT("fingerprint")).Len(), 16);
		const FString Moved = FString(MacContext).Replace(TEXT("0x047baa34"), TEXT("0x0aaaaaaa"));
		TestEqual(TEXT("addresses do not change the fingerprint"), FManalensClient::ParseCrashContext(Moved, TEXT("CrashSpike"), {})->GetStringField(TEXT("fingerprint")), Mac->GetStringField(TEXT("fingerprint")));
	}
	const TSharedPtr<FJsonObject> Win = FManalensClient::ParseCrashContext(WindowsContext, TEXT("MyGame"), { TEXT("C:\\Users\\alex") });
	if (TestTrue(TEXT("Windows context parsed"), Win.IsValid()))
	{
		TestEqual(TEXT("exception"), Win->GetStringField(TEXT("error_type")), FString(TEXT("EXCEPTION_ACCESS_VIOLATION")));
		TestEqual(TEXT("first line only"), Win->GetStringField(TEXT("message")), FString(TEXT("Unhandled Exception: EXCEPTION_ACCESS_VIOLATION writing address 0x0000000000000000")));
		TestEqual(TEXT("frames"), Win->GetStringField(TEXT("stack")), FString(TEXT("MyGame-Win64-Shipping.exe!UnknownFunction\nMyGame-Win64-Shipping.exe!UnknownFunction\nKERNEL32.DLL!UnknownFunction")));
		TestFalse(TEXT("no symbols"), Win->GetBoolField(TEXT("symbolicated")));
	}
	const TSharedPtr<FJsonObject> Assert = FManalensClient::ParseCrashContext(TEXT("<CrashType>Assert</CrashType><ErrorMessage>Assertion failed: Save [File:Save.cpp] [Line: 12] session abcdefghijklmnopqrstuvwxyz0123456789 password=hunter2</ErrorMessage><CallStack>0x1 Game!Save() []\n</CallStack>"), FString(), {});
	if (TestTrue(TEXT("assert parsed"), Assert.IsValid()))
	{
		TestEqual(TEXT("assert type"), Assert->GetStringField(TEXT("error_type")), FString(TEXT("assert")));
		TestFalse(TEXT("long token masked in the message"), Assert->GetStringField(TEXT("message")).Contains(TEXT("abcdefghijklmnopqrstuvwxyz0123456789")));
		TestFalse(TEXT("password masked in the message"), Assert->GetStringField(TEXT("message")).Contains(TEXT("hunter2")));
	}
	TestFalse(TEXT("another game is skipped"), FManalensClient::ParseCrashContext(MacContext, TEXT("OtherGame"), {}).IsValid());
	TestFalse(TEXT("an ensure is skipped"), FManalensClient::ParseCrashContext(FString(MacContext).Replace(TEXT("<CrashType>Crash</CrashType>"), TEXT("<CrashType>Ensure</CrashType>")), TEXT("CrashSpike"), {}).IsValid());
	const TSharedPtr<FJsonObject> Linux = FManalensClient::ParseCrashContext(TEXT("<CrashType>Crash</CrashType><ErrorMessage>Caught signal 11 Segmentation fault</ErrorMessage><CallStack>0x1 libUnrealGame.so!FFoo::Bar() [/home/alex/src/Foo.cpp:12]\n</CallStack>"), FString(), { TEXT("/home/alex") });
	if (TestTrue(TEXT("Linux context parsed"), Linux.IsValid()))
	{
		TestEqual(TEXT("signal 11"), Linux->GetStringField(TEXT("error_type")), FString(TEXT("SIGSEGV")));
		TestEqual(TEXT("home folder removed, file kept"), Linux->GetStringField(TEXT("stack")), FString(TEXT("libUnrealGame.so!FFoo::Bar() [~/src/Foo.cpp:12]")));
	}
	FString Long;
	for (int32 Index = 0; Index < 300; ++Index)
	{
		Long += FString::Printf(TEXT("0x%08x Game!SomeVeryLongFunctionNameThatIsNotAToken_%d() [UnknownFile]) \n"), Index, Index);
	}
	const TSharedPtr<FJsonObject> Big = FManalensClient::ParseCrashContext(FString(TEXT("<CrashType>Crash</CrashType><ErrorMessage>Caught signal</ErrorMessage><CallStack>")) + Long + TEXT("</CallStack>"), FString(), {});
	TestTrue(TEXT("stack at most 1024 characters (the collector limit)"), Big->GetStringField(TEXT("stack")).Len() <= 1024);
	TestFalse(TEXT("long names are not masked"), Big->GetStringField(TEXT("stack")).Contains(TEXT("[redacted]")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensCrashReadTest, "Manalens.Crash.NextLaunchReadsTheCrashFolder", ManalensTests::Flags)
bool FManalensCrashReadTest::RunTest(const FString& Parameters)
{
	using namespace ManalensCrashTests;
	ManalensTests::FHarness H;
	H.bHold = true;
	// File times are real: run the fake clock near the real time.
	const double T0 = RealNow() - 100.0;
	H.Time = T0;
	FManalensConfig Config = H.Config();
	Config.CrashDirs = { FPaths::Combine(H.Dir, TEXT("Crashes")) };
	Config.CrashGameName = TEXT("CrashSpike");
	{
		TSharedRef<FManalensClient> Crashed = H.Start(Config); // No FinishShutdown: the process died.
	}
	WriteCrashFolder(H.Dir, TEXT("CrashReport-UE-CrashSpike-pid-1-A"), MacContext);
	H.Time = T0 + 50.0;
	TSharedPtr<FJsonObject> Props;
	{
		TSharedRef<FManalensClient> Next = H.Start(Config); // It crashes too, with no new crash folder.
		Props = CrashProps(*Next);
	}
	if (TestTrue(TEXT("game_crash"), Props.IsValid()))
	{
		TestTrue(TEXT("stack added"), Props->GetStringField(TEXT("stack")).StartsWith(TEXT("CrashSpike-Mac-Shipping!CrashSpikeDeepFunction(int*)")));
		TestEqual(TEXT("previous_build kept"), Props->GetStringField(TEXT("previous_build")), FString(TEXT("571")));
	}
	// The crash folder is newer than the second session start too: only the saved path and time stop a second send.
	H.Time = T0 + 60.0;
	{
		TSharedRef<FManalensClient> Third = H.Start(Config);
		const TSharedPtr<FJsonObject> Again = CrashProps(*Third);
		TestTrue(TEXT("second game_crash"), Again.IsValid() && Again->GetStringField(TEXT("previous_session_id")) != Props->GetStringField(TEXT("previous_session_id")));
		TestFalse(TEXT("the same crash folder is not sent twice"), Again.IsValid() && Again->HasField(TEXT("stack")));
	}
	// Off: no crash data.
	IFileManager::Get().DeleteDirectory(*FPaths::Combine(H.Dir, TEXT("Crashes")), false, true);
	WriteCrashFolder(H.Dir, TEXT("CrashReport-UE-CrashSpike-pid-2-B"), MacContext);
	Config.bCaptureCrashStacks = false;
	H.Time = T0 + 70.0;
	{
		TSharedRef<FManalensClient> Off = H.Start(Config);
		const TSharedPtr<FJsonObject> Plain = CrashProps(*Off);
		TestFalse(TEXT("Capture Crash Stacks off"), Plain.IsValid() && Plain->HasField(TEXT("stack")));
	}
	// Mobile: no crash data.
	Config.bCaptureCrashStacks = true;
	Config.Platform = TEXT("android");
	H.Time = T0 + 80.0;
	{
		TSharedRef<FManalensClient> Mobile = H.Start(Config);
		const TSharedPtr<FJsonObject> Plain = CrashProps(*Mobile);
		TestFalse(TEXT("not on mobile"), Plain.IsValid() && Plain->HasField(TEXT("stack")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensSteamLinkOptionTest, "Manalens.Link.SteamLinkOption", Flags)
bool FManalensSteamLinkOptionTest::RunTest(const FString& Parameters)
{
	// Off by default: no ticket is asked.
	{
		FHarness H;
		int32 Asked = 0;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->RequestSteamTicket = [&Asked](TFunction<void(const FString&)> Done) { ++Asked; Done(SteamTicketHex); };
		Client->Init(H.Config());
		Client->Update();
		H.Time += 60;
		Client->Update();
		TestEqual(TEXT("off: no ticket"), Asked, 0);
		TestEqual(TEXT("off: no link"), LinkRequests(H).Num(), 0);
	}
	// On: no ticket before the first accepted batch of the launch, none in the 20 s
	// after it (the collector stores the events), then one link per launch.
	{
		FHarness H;
		int32 Asked = 0;
		FManalensConfig Config = H.Config();
		Config.bSteamLink = true;
		H.Status = 503;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->RequestSteamTicket = [&Asked](TFunction<void(const FString&)> Done) { ++Asked; Done(SteamTicketHex); };
		Client->Init(Config);
		Client->Update();
		H.Time += 60;
		Client->Update();
		TestEqual(TEXT("no ticket before an accepted batch"), Asked, 0);
		TestFalse(TEXT("not ready after failed batches"), Client->IsSteamLinkReady());
		H.Status = 202;
		H.Time += 600;
		Client->Update();
		TestFalse(TEXT("not ready at the accepted batch"), Client->IsSteamLinkReady());
		TestEqual(TEXT("no ticket at the accepted batch"), Asked, 0);
		H.Time += FManalensClient::SteamLinkDelaySeconds - 1;
		Client->Update();
		TestEqual(TEXT("no ticket during the wait"), Asked, 0);
		H.Time += 1;
		Client->Update();
		TestTrue(TEXT("ready 20 s after the accepted batch"), Client->IsSteamLinkReady());
		TestEqual(TEXT("one ticket"), Asked, 1);
		const TArray<FRequest> Links = LinkRequests(H);
		if (TestEqual(TEXT("one link request"), Links.Num(), 1))
		{
			TestEqual(TEXT("body"), Links[0].Body, FString::Printf(TEXT("{\"provider\":\"steam\",\"ticket\":\"%s\",\"anonymous_id\":\"%s\"}"), SteamTicketHex, *Client->GetAnonymousId()));
		}
		H.Time += 600;
		Client->Update();
		TestEqual(TEXT("once per launch"), Asked, 1);
		TestEqual(TEXT("one link per launch"), LinkRequests(H).Num(), 1);
	}
	// Steam gives no ticket (not running yet): asked again every 10 s, at most 6 times.
	{
		FHarness H;
		int32 Asked = 0;
		FManalensConfig Config = H.Config();
		Config.bSteamLink = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->RequestSteamTicket = [&Asked](TFunction<void(const FString&)> Done) { ++Asked; Done(FString()); };
		Client->Init(Config);
		Client->Update();
		H.Time += FManalensClient::SteamLinkDelaySeconds;
		for (int32 Tick = 0; Tick < 12; ++Tick)
		{
			Client->Update();
			H.Time += FManalensClient::SteamLinkRetrySeconds;
		}
		TestEqual(TEXT("six tries"), Asked, FManalensClient::SteamLinkTries);
		TestEqual(TEXT("no link without a ticket"), LinkRequests(H).Num(), 0);
	}
	// Consent required: no ticket before consent.
	{
		FHarness H;
		int32 Asked = 0;
		FManalensConfig Config = H.Config();
		Config.bSteamLink = true;
		Config.bConsentRequired = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->RequestSteamTicket = [&Asked](TFunction<void(const FString&)> Done) { ++Asked; Done(SteamTicketHex); };
		Client->Init(Config);
		Client->Update();
		H.Time += 60;
		Client->Update();
		TestEqual(TEXT("no ticket before consent"), Asked, 0);
		Client->SetConsent(true);
		Client->Update();
		H.Time += FManalensClient::SteamLinkDelaySeconds;
		Client->Update();
		TestEqual(TEXT("one ticket after consent"), Asked, 1);
	}
	// The game links itself: the option asks no ticket in this launch.
	{
		FHarness H;
		int32 Asked = 0;
		FManalensConfig Config = H.Config();
		Config.bSteamLink = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->RequestSteamTicket = [&Asked](TFunction<void(const FString&)> Done) { ++Asked; Done(SteamTicketHex); };
		Client->Init(Config);
		Client->LinkSteamTicket(SteamTicket());
		Client->Update();
		TestEqual(TEXT("the game's link does not wait"), LinkRequests(H).Num(), 1);
		H.Time += 60;
		Client->Update();
		TestEqual(TEXT("no automatic ticket after the game's link"), Asked, 0);
		TestEqual(TEXT("one link"), LinkRequests(H).Num(), 1);
	}
	return true;
}

// Hang detection (P-2833) -------------------------------------------------------

#if WITH_DEV_AUTOMATION_TESTS

namespace ManalensHangTests
{
	using namespace ManalensTests;

	/** Init, then the warm-up frames. */
	TSharedRef<FManalensClient> Warm(FHarness& H, const FManalensConfig& Config)
	{
		TSharedRef<FManalensClient> Client = H.Start(Config);
		for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
		{
			Client->Update();
		}
		return Client;
	}

	/** The game thread is stuck: no Update(), the watchdog checks every 250 ms. */
	void Stall(FHarness& H, FManalensClient& Client, double Seconds)
	{
		for (double Waited = 0.0; Waited < Seconds; Waited += 0.25)
		{
			H.Time += 0.25;
			Client.CheckHang();
		}
	}

	bool Saved(const FHarness& H)
	{
		return IFileManager::Get().FileExists(*FPaths::Combine(H.Dir, FManalensClient::HangFileName));
	}

	TArray<TSharedPtr<FJsonObject>> Hangs(const FManalensClient& Client)
	{
		TArray<TSharedPtr<FJsonObject>> Out;
		for (const TSharedPtr<FJsonObject>& Event : Queued(Client))
		{
			FString Type;
			if (NameOf(Event) == TEXT("error") && Event->GetObjectField(TEXT("properties"))->TryGetStringField(TEXT("error_type"), Type) && Type == TEXT("game_hang"))
			{
				Out.Add(Event);
			}
		}
		return Out;
	}

	/** The newest game_crash in the queue (the queue file keeps the events of earlier launches). */
	TSharedPtr<FJsonObject> CrashOf(const FManalensClient& Client)
	{
		TSharedPtr<FJsonObject> Last;
		for (const TSharedPtr<FJsonObject>& Event : Queued(Client))
		{
			if (NameOf(Event) == TEXT("game_crash"))
			{
				Last = Event->GetObjectField(TEXT("properties"));
			}
		}
		return Last;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensHangRecoveredTest, "Manalens.Hang.WrittenWhileStuckAndSentOnce", ManalensTests::Flags)
bool FManalensHangRecoveredTest::RunTest(const FString& Parameters)
{
	using namespace ManalensHangTests;
	FHarness H;
	H.bHold = true;
	// The stack function is read at Init.
	TSharedRef<FManalensClient> Hung = H.Make();
	Hung->CaptureHangStackAddresses = []() { return TArray<uint64>{ 0x1234 }; };
	Hung->SymbolizeHangStack = [](const TArray<uint64>& Addresses) { return Addresses.Num() == 1 && Addresses[0] == 0x1234 ? FString(TEXT("Game!Busy() [Busy.cpp:12]")) : FString(); };
	Hung->Init(H.Config());
	for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
	{
		Hung->Update();
	}
	Hung->Track(TEXT("before_hang"));
	const double StuckAt = H.Time;
	Stall(H, *Hung, 6.0);
	TestTrue(TEXT("written while the game thread is stuck"), Saved(H));
	TestEqual(TEXT("not sent while stuck"), Hangs(*Hung).Num(), 0);
	Hung->Update();
	const TArray<TSharedPtr<FJsonObject>> Sent = Hangs(*Hung);
	if (TestEqual(TEXT("one game_hang"), Sent.Num(), 1))
	{
		const TSharedPtr<FJsonObject> Props = Sent[0]->GetObjectField(TEXT("properties"));
		TestEqual(TEXT("severity"), Props->GetStringField(TEXT("severity")), FString(TEXT("error")));
		TestEqual(TEXT("source"), Props->GetStringField(TEXT("source")), FString(TEXT("auto")));
		TestFalse(TEXT("handled false, as a killed hang and the web SDK"), Props->GetBoolField(TEXT("handled")));
		TestEqual(TEXT("hang_duration_s"), Props->GetNumberField(TEXT("hang_duration_s")), 6.0);
		TestEqual(TEXT("stack of the game thread"), Props->GetStringField(TEXT("stack")), FString(TEXT("Game!Busy() [Busy.cpp:12]")));
		TestEqual(TEXT("message: the real duration"), Props->GetStringField(TEXT("message")), FString(TEXT("The main thread was blocked for 6.0 s")));
		TestTrue(TEXT("breadcrumbs"), Props->GetStringField(TEXT("breadcrumbs")).Contains(TEXT("before_hang")));
		TestEqual(TEXT("time of the last frame"), Sent[0]->GetStringField(TEXT("original_timestamp")), FManalensClient::FormatTimestamp(StuckAt));
		TestEqual(TEXT("session"), Sent[0]->GetStringField(TEXT("session_id")), Hung->GetSessionId());
	}
	TestFalse(TEXT("the saved hang is removed"), Saved(H));
	Hung->Update();
	TestEqual(TEXT("once per stuck period"), Hangs(*Hung).Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensHangSecondsTest, "Manalens.Hang.DurationInSecondsWithOneDecimal", ManalensTests::Flags)
bool FManalensHangSecondsTest::RunTest(const FString& Parameters)
{
	using namespace ManalensHangTests;
	FHarness H;
	H.bHold = true;
	TSharedRef<FManalensClient> Hung = H.Make();
	Hung->Init(H.Config());
	for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
	{
		Hung->Update();
	}
	Stall(H, *Hung, 6.2); // 25 checks of 0.25 s: 6.25 s
	Hung->Update();
	const TArray<TSharedPtr<FJsonObject>> Sent = Hangs(*Hung);
	if (TestEqual(TEXT("one game_hang"), Sent.Num(), 1))
	{
		const TSharedPtr<FJsonObject> Props = Sent[0]->GetObjectField(TEXT("properties"));
		TestEqual(TEXT("message"), Props->GetStringField(TEXT("message")), FString(TEXT("The main thread was blocked for 6.3 s")));
	}
	bool bShort = false;
	for (const FString& Json : Hung->GetQueuedEvents())
	{
		bShort |= Json.Contains(TEXT("\"hang_duration_s\":6.3,")) || Json.Contains(TEXT("\"hang_duration_s\":6.3}"));
	}
	TestTrue(TEXT("hang_duration_s is written as 6.3, not 6.2999999999999998"), bShort);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensHangKilledTest, "Manalens.Hang.KilledWhileStuckLinksTheCrash", ManalensTests::Flags)
bool FManalensHangKilledTest::RunTest(const FString& Parameters)
{
	using namespace ManalensHangTests;
	FHarness H;
	H.bHold = true;
	FString Session;
	{
		TSharedRef<FManalensClient> Hung = Warm(H, H.Config());
		Session = Hung->GetSessionId();
		Hung->Track(TEXT("before_hang"));
		Stall(H, *Hung, 8.0);
		TestTrue(TEXT("written while stuck"), Saved(H));
		// The player kills the game: no Update(), no FinishShutdown().
	}
	H.Time += 60.0;
	FManalensConfig Next = H.Config();
	Next.Build = TEXT("572");
	TSharedRef<FManalensClient> Client = H.Start(Next);
	const TArray<TSharedPtr<FJsonObject>> Sent = Hangs(*Client);
	const TSharedPtr<FJsonObject> Crash = CrashOf(*Client);
	if (TestEqual(TEXT("one game_hang"), Sent.Num(), 1) && TestTrue(TEXT("game_crash"), Crash.IsValid()))
	{
		const TSharedPtr<FJsonObject> Props = Sent[0]->GetObjectField(TEXT("properties"));
		TestEqual(TEXT("hang_message_id"), Crash->GetStringField(TEXT("hang_message_id")), Sent[0]->GetStringField(TEXT("message_id")));
		TestEqual(TEXT("in the old session"), Sent[0]->GetStringField(TEXT("session_id")), Session);
		TestEqual(TEXT("previous_session_id"), Crash->GetStringField(TEXT("previous_session_id")), Session);
		TestFalse(TEXT("handled false"), Props->GetBoolField(TEXT("handled")));
		TestFalse(TEXT("no duration for a hang that never ended"), Props->HasField(TEXT("hang_duration_s")));
		TestEqual(TEXT("message: the threshold"), Props->GetStringField(TEXT("message")), FString(TEXT("The main thread was blocked for 5.0 s")));
		TestTrue(TEXT("breadcrumbs of the stuck run"), Props->GetStringField(TEXT("breadcrumbs")).Contains(TEXT("before_hang")));
		TestEqual(TEXT("the build of the run that hung"), Sent[0]->GetObjectField(TEXT("context"))->GetObjectField(TEXT("app"))->GetStringField(TEXT("build")), FString(TEXT("571")));
	}
	// The queue file also has the events of the stuck launch: the hang comes just before game_crash.
	const TArray<FString> Order = Names(Queued(*Client));
	const int32 CrashAt = Order.Find(TEXT("game_crash"));
	TestTrue(TEXT("the hang before game_crash"), CrashAt >= 1 && Order[CrashAt - 1] == TEXT("error"));
	TestFalse(TEXT("the saved hang is removed"), Saved(H));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensHangLinkTest, "Manalens.Hang.CrashLaterInTheSessionLinks", ManalensTests::Flags)
bool FManalensHangLinkTest::RunTest(const FString& Parameters)
{
	using namespace ManalensHangTests;
	FHarness H;
	H.bHold = true;
	FString HangId;
	{
		TSharedRef<FManalensClient> Client = Warm(H, H.Config());
		Stall(H, *Client, 6.0);
		Client->Update();
		const TArray<TSharedPtr<FJsonObject>> Sent = Hangs(*Client);
		if (TestEqual(TEXT("one game_hang"), Sent.Num(), 1))
		{
			HangId = Sent[0]->GetStringField(TEXT("message_id"));
		}
		H.Time += 20.0;
		Client->Update(); // A tick saves the session. Then the process dies.
	}
	H.Time += 60.0;
	{
		TSharedRef<FManalensClient> Next = H.Start();
		const TSharedPtr<FJsonObject> Crash = CrashOf(*Next);
		TestTrue(TEXT("game_crash links to the recovered hang"), Crash.IsValid() && Crash->GetStringField(TEXT("hang_message_id")) == HangId && !HangId.IsEmpty());
		H.Time += 20.0;
		Next->Update();
	}
	H.Time += 60.0;
	{
		TSharedRef<FManalensClient> Third = H.Start();
		const TSharedPtr<FJsonObject> Crash = CrashOf(*Third);
		TestTrue(TEXT("a crash without a hang has no hang_message_id"), Crash.IsValid() && !Crash->HasField(TEXT("hang_message_id")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensHangNotCountedTest, "Manalens.Hang.NotCountedWhenPausedOrOff", ManalensTests::Flags)
bool FManalensHangNotCountedTest::RunTest(const FString& Parameters)
{
	using namespace ManalensHangTests;
	{
		FHarness H;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Start();
		Client->Update();
		Stall(H, *Client, 8.0);
		TestFalse(TEXT("not in the first frames (a long load)"), Saved(H));
		for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
		{
			Client->Update();
		}
		Client->SetFocused(false);
		Client->Update();
		Stall(H, *Client, 8.0);
		TestFalse(TEXT("not while unfocused"), Saved(H));
		Client->SetFocused(true);
		Client->Update();
		Client->SetHangPaused(true);
		Stall(H, *Client, 8.0);
		TestFalse(TEXT("not during a map load"), Saved(H));
		// Separate flags: focus back during a map load does not end the map-load pause, and the reverse.
		Client->SetFocused(false);
		Client->SetFocused(true);
		Client->Update();
		Stall(H, *Client, 8.0);
		TestFalse(TEXT("focus back during a map load: still paused"), Saved(H));
		Client->SetFocused(false);
		Client->SetHangPaused(false);
		Stall(H, *Client, 8.0);
		TestFalse(TEXT("map load done while unfocused: still paused"), Saved(H));
		Client->SetFocused(true);
		Client->SetHangPaused(false);
		Client->Update();
		Client->CheckHang();
		H.Time += 3600.0;
		Client->CheckHang();
		TestFalse(TEXT("not when the whole process was suspended"), Saved(H));
		Client->Update();
		Stall(H, *Client, 6.0);
		TestTrue(TEXT("a hang when focused"), Saved(H));
		Client->SetConsent(false);
		TestFalse(TEXT("consent withdrawal removes the saved hang"), Saved(H));
	}
	{
		// A map load with no PostLoadMap (a failed load) does not turn detection off for the session.
		FHarness H;
		TSharedRef<FManalensClient> Client = Warm(H, H.Config());
		Client->SetHangPaused(true);
		H.Time += 30.0;
		Client->Update();
		Stall(H, *Client, 8.0);
		TestFalse(TEXT("a frame soon after PreLoadMap: still paused"), Saved(H));
		H.Time += FManalensHangWatchdog::MapLoadPauseTimeoutSeconds;
		Client->Update();
		Stall(H, *Client, 6.0);
		TestTrue(TEXT("after the map-load timeout: a hang again"), Saved(H));
	}
	{
		// Consent withdrawal and reset: stuck right after them, before any frame, no hang with old data.
		for (int32 Change = 0; Change < 2; ++Change)
		{
			FHarness H;
			H.bHold = true;
			TSharedRef<FManalensClient> Client = Warm(H, H.Config());
			const FString OldSession = Client->GetSessionId();
			Client->Track(TEXT("before_change"));
			Client->Update();
			if (Change == 0)
			{
				Client->SetConsent(false);
			}
			else
			{
				Client->Reset();
			}
			Stall(H, *Client, 8.0);
			TestFalse(Change == 0 ? TEXT("no hang saved after SetConsent(false)") : TEXT("no hang saved after Reset() before a frame"), Saved(H));
			if (Change == 1)
			{
				Client->Update();
				Stall(H, *Client, 6.0);
				FString Text;
				FFileHelper::LoadFileToString(Text, *FPaths::Combine(H.Dir, FManalensClient::HangFileName));
				TestTrue(TEXT("Reset(): a hang after the next frame"), !Text.IsEmpty());
				TestFalse(TEXT("Reset(): not the old session"), Text.Contains(OldSession));
				TestFalse(TEXT("Reset(): not the old breadcrumbs"), Text.Contains(TEXT("before_change")));
			}
		}
	}
	{
		// The threshold is clamped to 1 to 60 s.
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.HangThresholdSeconds = 0.3;
		TSharedRef<FManalensClient> Client = Warm(H, Config);
		Stall(H, *Client, 0.75);
		TestFalse(TEXT("0.3 s is 1 s: not yet"), Saved(H));
		Stall(H, *Client, 0.5);
		TestTrue(TEXT("0.3 s is 1 s: a hang"), Saved(H));
		TestEqual(TEXT("over 60 s is 60 s"), FManalensHangWatchdog(600.0, []() { return 0.0; }, []() { return 0.0; }, nullptr).GetThresholdSeconds(), 60.0);
		TestEqual(TEXT("under 1 s is 1 s"), FManalensHangWatchdog(0.2, []() { return 0.0; }, []() { return 0.0; }, nullptr).GetThresholdSeconds(), 1.0);
	}
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.HangThresholdSeconds = 0.0;
		TSharedRef<FManalensClient> Client = Warm(H, Config);
		Stall(H, *Client, 10.0);
		TestFalse(TEXT("0 turns it off"), Saved(H));
	}
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.HangThresholdSeconds = 2.0;
		TSharedRef<FManalensClient> Client = Warm(H, Config);
		Stall(H, *Client, 1.5);
		TestFalse(TEXT("under the threshold"), Saved(H));
		Stall(H, *Client, 1.0);
		TestTrue(TEXT("over the threshold"), Saved(H));
	}
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->IsHangDebuggerPaused = []() { return true; };
		Client->Init(H.Config());
		for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
		{
			Client->Update();
		}
		Stall(H, *Client, 10.0);
		TestFalse(TEXT("not at a breakpoint"), Saved(H));
	}
	{
		FHarness H;
		H.bHold = true;
		TSharedRef<FManalensClient> Client = H.Make();
		Client->BeforeSend = [](TSharedPtr<FJsonObject> Event) -> TSharedPtr<FJsonObject>
		{
			const TSharedPtr<FJsonObject>* Props = nullptr;
			FString Type;
			if (Event->TryGetObjectField(TEXT("properties"), Props) && (*Props)->TryGetStringField(TEXT("error_type"), Type) && Type == TEXT("game_hang"))
			{
				return nullptr;
			}
			return Event;
		};
		Client->Init(H.Config());
		for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
		{
			Client->Update();
		}
		Stall(H, *Client, 6.0);
		Client->Update();
		TestEqual(TEXT("BeforeSend drops it"), Hangs(*Client).Num(), 0);
		TestFalse(TEXT("dropped: the saved hang is removed"), Saved(H));
	}
	{
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.MaxAutoErrorsPerSession = 1;
		TSharedRef<FManalensClient> Client = Warm(H, Config);
		Stall(H, *Client, 6.0);
		Client->Update();
		Stall(H, *Client, 6.0);
		Client->Update();
		TestEqual(TEXT("the error limits apply"), Hangs(*Client).Num(), 1);
	}
	{
		FHarness H;
		FManalensConfig Config = H.Config();
		Config.bServerBuild = true;
		TSharedRef<FManalensClient> Client = Warm(H, Config);
		Stall(H, *Client, 10.0);
		TestFalse(TEXT("not on a quiet server build"), Saved(H));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensHangThreadTest, "Manalens.Hang.WatchdogThreadAndGameThreadStack", ManalensTests::Flags)
bool FManalensHangThreadTest::RunTest(const FString& Parameters)
{
	// A real watchdog thread and a real clock: the game thread (this test) is
	// busy; the watchdog sees it and reads the game thread stack.
	FThreadSafeBool bStuck(false);
	FString Stack;
	FCriticalSection StackMutex;
	// Tests only: a threshold under the 1 s minimum.
	TUniquePtr<FManalensHangWatchdog> WatchdogPtr = FManalensHangWatchdog::MakeForTests(0.2, []() { return FPlatformTime::Seconds(); }, []() { return FPlatformTime::Seconds(); },
		[&](const FManalensHangWatchdog::FHang& Hang)
		{
			FScopeLock Lock(&StackMutex);
			Stack = Hang.Stack;
			if (!Hang.Stack.IsEmpty())
			{
				bStuck = true;
			}
		});
	FManalensHangWatchdog& Watchdog = *WatchdogPtr;
	Watchdog.CaptureStackAddresses = []() { return FManalensClient::GameThreadStackAddresses(); };
	Watchdog.SymbolizeStack = [](const TArray<uint64>& Addresses) { return FManalensClient::SymbolizeStack(Addresses); };
	FManalensHangWatchdog::FHang Ended;
	for (int32 Frame = 0; Frame <= FManalensHangWatchdog::WarmupFrames; ++Frame)
	{
		Watchdog.Beat(true, TEXT("s"), Ended);
	}
	Watchdog.StartThread();
	const double Deadline = FPlatformTime::Seconds() + 10.0;
	while (!bStuck && FPlatformTime::Seconds() < Deadline)
	{
		// Busy on purpose: the game thread is stuck here.
	}
	const bool bBack = Watchdog.Beat(true, TEXT("s"), Ended);
	Watchdog.StopThread();
	TestTrue(TEXT("the watchdog thread saw the stuck game thread"), bBack);
	TestTrue(TEXT("the duration is over the threshold"), Ended.DurationSeconds >= 0.2);
	FScopeLock Lock(&StackMutex);
#if PLATFORM_MAC || PLATFORM_WINDOWS || PLATFORM_LINUX
	AddInfo(FString::Printf(TEXT("game thread stack: %s"), *Stack));
	TestFalse(TEXT("a game thread stack"), Stack.IsEmpty());
	TestTrue(TEXT("at most 1024 characters"), Stack.Len() <= 1024);
#endif
	return true;
}

// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensLastSendResultTest, "Manalens.Debug.LastSendResultAndRecentEvents", ManalensTests::Flags)
bool FManalensLastSendResultTest::RunTest(const FString& Parameters)
{
	// P-3042: the same texts and the same rules as LastSendResult and RecentEvents in the Unity SDK.
	using namespace ManalensTests;
	AddExpectedMessagePlain(TEXT("the collector refused 1 events (HTTP 400)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("the collector refused 1 of 2 events (HTTP 202)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("413: batch of 2 events too large, sending 1"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FHarness H;
	TSharedRef<FManalensClient> Client = H.Start();
	TestEqual(TEXT("empty before the first response"), Client->GetLastSendResult(), FString());
	TestEqual(TEXT("the start events"), FString::Join(Names(Queued(*Client)), TEXT(",")), FString(TEXT("session_start,game_open")));
	TestTrue(TEXT("the recent events are the queued JSON"), Client->GetRecentEvents() == Client->GetQueuedEvents());
	Client->Update();
	TestEqual(TEXT("202"), Client->GetLastSendResult(), FString(TEXT("HTTP 202: 2 events stored")));
	TestEqual(TEXT("kept after the send"), Client->GetRecentEvents().Num(), 2);

	Client->Track(TEXT("level_start"));
	H.Status = 400;
	H.ResponseBody = TEXT("{\"error\":{\"code\":\"INVALID_EVENT\",\"message\":\"bad\"}}");
	Client->Flush();
	TestEqual(TEXT("400"), Client->GetLastSendResult(), FString(TEXT("HTTP 400 INVALID_EVENT: bad: 1 events dropped")));

	Client->Track(TEXT("a"));
	Client->Track(TEXT("b"));
	H.Status = 202;
	H.ResponseBody = TEXT("{\"accepted\":1,\"rejected\":1,\"errors\":[{\"index\":1,\"code\":\"INVALID_EVENT\",\"message\":\"x\"}]}");
	Client->Flush();
	TestEqual(TEXT("202 with a refused event"), Client->GetLastSendResult(), FString(TEXT("HTTP 202: 1 events stored, 1 refused (INVALID_EVENT: x)")));

	H.ResponseBody.Reset();
	Client->Track(TEXT("c"));
	Client->Track(TEXT("d"));
	H.Status = 413;
	Client->Flush();
	TestEqual(TEXT("413"), Client->GetLastSendResult(), FString(TEXT("HTTP 413: batch of 2 events too large, sent again in batches of 1")));
	H.Status = 202;
	Client->Update();
	Client->Update();
	TestEqual(TEXT("after the split"), Client->GetLastSendResult(), FString(TEXT("HTTP 202: 1 events stored")));

	Client->Track(TEXT("server_down"));
	H.Status = 503;
	H.ResponseBody = TEXT("{\"error\":{\"code\":\"UNAVAILABLE\",\"message\":\"try later\"}}");
	Client->Flush();
	TestEqual(TEXT("503"), Client->GetLastSendResult(), FString(TEXT("HTTP 503 UNAVAILABLE: try later: kept in the queue, sent again later")));
	H.ResponseBody.Reset();
	H.Time += 600;
	H.Status = 0;
	Client->Flush();
	TestEqual(TEXT("network error"), Client->GetLastSendResult(), FString(TEXT("network error: kept in the queue, sent again later")));

	for (int32 Index = 0; Index < 30; ++Index)
	{
		Client->Track(FString::Printf(TEXT("e%d"), Index));
	}
	TestEqual(TEXT("at most RecentCount"), Client->GetRecentEvents().Num(), FManalensClient::RecentCount);
	TestEqual(TEXT("RecentCount is 20, as in the Unity SDK"), FManalensClient::RecentCount, 20);
	TestEqual(TEXT("oldest first"), ParseObject(Client->GetRecentEvents()[0])->GetStringField(TEXT("event")), FString(TEXT("e10")));
	TestEqual(TEXT("newest last"), ParseObject(Client->GetRecentEvents().Last())->GetStringField(TEXT("event")), FString(TEXT("e29")));

	const FString Before = Client->GetLastSendResult();
	Client->Reset();
	TestEqual(TEXT("Reset keeps the recent events"), Client->GetRecentEvents().Num(), FManalensClient::RecentCount);
	TestEqual(TEXT("Reset adds the events of the new session"), ParseObject(Client->GetRecentEvents().Last())->GetStringField(TEXT("event")), FString(TEXT("session_start")));
	TestEqual(TEXT("Reset keeps the last send result"), Client->GetLastSendResult(), Before);

	Client->SetConsent(false);
	TestEqual(TEXT("SetConsent(false) clears the recent events"), Client->GetRecentEvents().Num(), 0);
	TestEqual(TEXT("SetConsent(false) keeps the last send result"), Client->GetLastSendResult(), Before);
	Client->Track(TEXT("after_opt_out"));
	TestEqual(TEXT("no recent events after the opt-out"), Client->GetRecentEvents().Num(), 0);

	// The reason text, as AnalyticsClient.RefusalReason in the Unity SDK.
	TestEqual(TEXT("no body"), FManalensClient::RefusalReason(FString()), FString());
	TestEqual(TEXT("no codes"), FManalensClient::RefusalReason(TEXT("{\"accepted\":2}")), FString());
	TestEqual(TEXT("codes once, then the message"), FManalensClient::RefusalReason(TEXT("{\"error\":{\"code\":\"INVALID_EVENT\",\"message\":\"bad \\\"x\\\"\",\"refused\":[{\"index\":0,\"code\":\"SESSION_ID_REQUIRED\"},{\"index\":1,\"code\":\"INVALID_EVENT\"}]}}")),
		FString(TEXT("INVALID_EVENT, SESSION_ID_REQUIRED: bad \\\"x\\\"")));
	TestEqual(TEXT("a message only"), FManalensClient::RefusalReason(TEXT("{ \"message\" : \"slow down\" }")), FString(TEXT("slow down")));
	TestEqual(TEXT("at most 300 characters"), FManalensClient::RefusalReason(FString::Printf(TEXT("{\"message\":\"%s\"}"), *FString::ChrN(400, TEXT('m')))).Len(), 300);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensIsTrackingTest, "Manalens.Debug.IsTracking", ManalensTests::Flags)
bool FManalensIsTrackingTest::RunTest(const FString& Parameters)
{
	// P-3042: IsTracking() of the subsystem is IsIdentityActive() (IsActive in the Unity SDK).
	using namespace ManalensTests;
	AddExpectedMessagePlain(TEXT("the endpoint is required"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = H.Make();
		TestFalse(TEXT("not before Init"), Client->IsIdentityActive());
		FManalensConfig Config = H.Config();
		Config.Endpoint.Reset();
		TestFalse(TEXT("Init fails without an endpoint"), Client->Init(Config));
		TestFalse(TEXT("not after a failed Init"), Client->IsIdentityActive());
	}
	{
		FHarness H;
		H.bHold = true;
		FManalensConfig Config = H.Config();
		Config.bConsentRequired = true;
		TSharedRef<FManalensClient> Client = H.Start(Config);
		TestTrue(TEXT("started"), Client->IsInitialized());
		TestFalse(TEXT("not before consent"), Client->IsIdentityActive());
		Client->Track(TEXT("ignored"));
		TestEqual(TEXT("no recent events before consent"), Client->GetRecentEvents().Num(), 0);
		Client->SetConsent(true);
		TestTrue(TEXT("after consent"), Client->IsIdentityActive());
		TestEqual(TEXT("the recent events after consent"), FString::Join(Names(Queued(*Client)), TEXT(",")), FString(TEXT("session_start,game_open")));
		TestEqual(TEXT("the recent events are the queued events"), Client->GetRecentEvents().Num(), 2);
		Client->SetConsent(false);
		TestFalse(TEXT("not after SetConsent(false)"), Client->IsIdentityActive());
	}
	{
		FHarness H;
		TSharedRef<FManalensClient> Client = H.Start();
		TestTrue(TEXT("without consent mode: at once"), Client->IsIdentityActive());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

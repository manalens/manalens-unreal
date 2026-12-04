// Copyright (c) 2026 Manalens. MIT License.
//
// The C++ examples of docs/sdks/unreal.mdx and README.md. The test compiles
// them, and runs them on a subsystem that is not initialized, where
// every call must be a safe no-op.

#include "CoreMinimal.h"
#include "Engine/GameInstance.h"
#include "Dom/JsonObject.h"
#include "HAL/PlatformProcess.h"
#include "ManalensSubsystem.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ManalensDocSnippets
{
	void Run(UManalensSubsystem* Manalens, bool bOpenUrl)
	{
		// Track events
		Manalens->Track(TEXT("level_complete"), { { TEXT("mode"), TEXT("story") } }, { { TEXT("level"), 3 }, { TEXT("score"), 1200 } }, {});
		Manalens->Track(TEXT("level_complete"), {}, { { TEXT("level"), 3 }, { TEXT("score"), 1200 } }, {});

		// Identify players
		Manalens->Identify(TEXT("player_42"), { { TEXT("plan"), TEXT("supporter") } }, {}, {});
		Manalens->Reset(); // on sign out

		// Traits
		Manalens->Traits({ { TEXT("difficulty"), TEXT("hard") } }, { { TEXT("level"), 3 } }, {});

		// Verify Steam ownership: the bytes of a Web API ticket with the identity "manalens"
		TArray<uint8> TicketBytes;
		TicketBytes.Init(7, 20);
		Manalens->LinkSteamTicket(TicketBytes);

		// Open your website from the game
		if (bOpenUrl)
		{
			FPlatformProcess::LaunchURL(*Manalens->GetCrossDomainUrl(TEXT("https://example.com/wiki")), nullptr, nullptr);
		}

		// Error tracking
		FManalensErrorOptions Options;
		Options.ErrorType = TEXT("SaveFailed");
		Options.Severity = EManalensSeverity::Critical;
		Options.bHandled = false;
		Manalens->TrackError(TEXT("Save failed"), Options);

		// Before send: sampling
		Manalens->SetBeforeSend([](TSharedPtr<FJsonObject> Event) -> TSharedPtr<FJsonObject>
		{
			FString Name;
			if (Event->TryGetStringField(TEXT("event"), Name) && Name == TEXT("player_jump") && FMath::FRand() >= 0.1f)
			{
				return nullptr; // drop
			}
			return Event;
		});
		// Before send: PII scrub
		Manalens->SetBeforeSend([](TSharedPtr<FJsonObject> Event) -> TSharedPtr<FJsonObject>
		{
			Event->GetObjectField(TEXT("properties"))->RemoveField(TEXT("email"));
			const TSharedPtr<FJsonObject>* Traits = nullptr;
			if (Event->TryGetObjectField(TEXT("traits"), Traits))
			{
				(*Traits)->RemoveField(TEXT("email"));
			}
			return Event;
		});

		// Consent
		Manalens->SetConsent(true);
		Manalens->SetConsent(false);
		Manalens->Flush();

		// Check that events arrive
		UE_LOG(LogTemp, Log, TEXT("Manalens: tracking %d, last send: %s"), Manalens->IsTracking(), *Manalens->GetLastSendResult());
		for (const FString& Json : Manalens->GetRecentEvents())
		{
			UE_LOG(LogTemp, Log, TEXT("%s"), *Json);
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManalensDocSnippetsTest, "Manalens.Docs.SnippetsCompileAndAreSafeWhenOff", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FManalensDocSnippetsTest::RunTest(const FString& Parameters)
{
	// A subsystem that the engine did not initialize: the SDK is off.
	UGameInstance* GameInstance = NewObject<UGameInstance>(GetTransientPackage());
	UManalensSubsystem* Off = NewObject<UManalensSubsystem>(GameInstance);
	ManalensDocSnippets::Run(Off, false);
	TestFalse(TEXT("off when the engine did not initialize it"), Off->IsActive());
	TestEqual(TEXT("GetCrossDomainUrl returns the URL unchanged when off"), Off->GetCrossDomainUrl(TEXT("https://example.com")), FString(TEXT("https://example.com")));
	TestTrue(TEXT("no anonymous ID when off"), Off->GetAnonymousId().IsEmpty());
	TestFalse(TEXT("not tracking when off"), Off->IsTracking());
	TestTrue(TEXT("no last send result when off"), Off->GetLastSendResult().IsEmpty());
	TestEqual(TEXT("no recent events when off"), Off->GetRecentEvents().Num(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

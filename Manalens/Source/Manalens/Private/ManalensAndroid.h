// Copyright (c) 2026 Manalens. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "ManalensClient.h"

#if PLATFORM_ANDROID
namespace ManalensAndroid
{
	/**
	 * Android install referrer (P-3032): asks Google Play with the Java helper of
	 * Manalens_UPL.xml (InstallReferrerClient) and calls Done once, on the game
	 * thread, with the answer. A second call while one waits is ignored. When the
	 * Java helper is missing, Done gets FManalensInstallReferrer::NoAnswer.
	 */
	void RequestInstallReferrer(TFunction<void(const FManalensInstallReferrer&)> Done);

	/**
	 * The app's internal files folder (Context.getFilesDir()), which only this
	 * app can read. Empty when JNI is not ready.
	 */
	FString InternalFilesDir();
}
#endif

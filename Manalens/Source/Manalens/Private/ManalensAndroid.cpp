// Copyright (c) 2026 Manalens. MIT License.

#include "ManalensAndroid.h"

#if PLATFORM_ANDROID

#include "Android/AndroidApplication.h"
#include "Android/AndroidJNI.h"
#include "Async/Async.h"
#include "Misc/ScopeLock.h"

// The glue is small on purpose: the Java helper (Manalens_UPL.xml) talks to
// Play, and FManalensClient keeps the state (what to send, what to remember).

namespace
{
	FCriticalSection InstallReferrerLock;
	TFunction<void(const FManalensInstallReferrer&)> InstallReferrerDone;

	/** Any thread (the Java callback runs on the Android main thread): hands the answer to the game thread once. */
	void AnswerInstallReferrer(const FManalensInstallReferrer& Result)
	{
		TFunction<void(const FManalensInstallReferrer&)> Done;
		{
			FScopeLock Lock(&InstallReferrerLock);
			Done = MoveTemp(InstallReferrerDone);
			InstallReferrerDone = nullptr;
		}
		if (!Done)
		{
			return;
		}
		AsyncTask(ENamedThreads::GameThread, [Done = MoveTemp(Done), Result]()
		{
			Done(Result);
		});
	}
}

void ManalensAndroid::RequestInstallReferrer(TFunction<void(const FManalensInstallReferrer&)> Done)
{
	{
		FScopeLock Lock(&InstallReferrerLock);
		if (InstallReferrerDone)
		{
			return;
		}
		InstallReferrerDone = MoveTemp(Done);
	}
	JNIEnv* Env = FAndroidApplication::GetJavaEnv();
	// Optional: no fatal error when the UPL file was not applied.
	const jmethodID Method = Env ? FJavaWrapper::FindMethod(Env, FJavaWrapper::GameActivityClassID, "AndroidThunkJava_ManalensRequestInstallReferrer", "()V", true) : nullptr;
	if (!Method)
	{
		AnswerInstallReferrer(FManalensInstallReferrer());
		return;
	}
	FJavaWrapper::CallVoidMethod(Env, FJavaWrapper::GameActivityThis, Method);
}

/** Called by GameActivity.nativeManalensInstallReferrer (Manalens_UPL.xml), once per request. Referrer may be null. */
JNI_METHOD void Java_com_epicgames_unreal_GameActivity_nativeManalensInstallReferrer(JNIEnv* Env, jobject Thiz, jint ResponseCode, jstring Referrer, jlong ReferrerClickSeconds, jlong InstallBeginSeconds)
{
	FManalensInstallReferrer Result;
	Result.ResponseCode = static_cast<int32>(ResponseCode);
	if (Env && Referrer)
	{
		const char* Chars = Env->GetStringUTFChars(Referrer, nullptr);
		if (Chars)
		{
			Result.Referrer = UTF8_TO_TCHAR(Chars);
			Env->ReleaseStringUTFChars(Referrer, Chars);
		}
	}
	Result.ReferrerClickSeconds = static_cast<int64>(ReferrerClickSeconds);
	Result.InstallBeginSeconds = static_cast<int64>(InstallBeginSeconds);
	AnswerInstallReferrer(Result);
}


FString ManalensAndroid::InternalFilesDir()
{
	JNIEnv* Env = FAndroidApplication::GetJavaEnv();
	if (!Env || !FJavaWrapper::GameActivityThis)
	{
		return FString();
	}
	FString Out;
	jclass ContextClass = Env->FindClass("android/content/Context");
	jclass FileClass = Env->FindClass("java/io/File");
	if (ContextClass && FileClass)
	{
		const jmethodID GetFilesDir = Env->GetMethodID(ContextClass, "getFilesDir", "()Ljava/io/File;");
		const jmethodID GetAbsolutePath = Env->GetMethodID(FileClass, "getAbsolutePath", "()Ljava/lang/String;");
		jobject Dir = GetFilesDir ? Env->CallObjectMethod(FJavaWrapper::GameActivityThis, GetFilesDir) : nullptr;
		jstring Path = (Dir && GetAbsolutePath) ? (jstring)Env->CallObjectMethod(Dir, GetAbsolutePath) : nullptr;
		if (Path)
		{
			Out = FJavaHelper::FStringFromLocalRef(Env, Path);
		}
		if (Dir)
		{
			Env->DeleteLocalRef(Dir);
		}
	}
	if (Env->ExceptionCheck())
	{
		Env->ExceptionClear();
		Out.Reset();
	}
	if (ContextClass)
	{
		Env->DeleteLocalRef(ContextClass);
	}
	if (FileClass)
	{
		Env->DeleteLocalRef(FileClass);
	}
	return Out;
}

#endif // PLATFORM_ANDROID

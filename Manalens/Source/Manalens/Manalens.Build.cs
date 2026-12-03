using System.IO;
using UnrealBuildTool;

public class Manalens : ModuleRules
{
	public Manalens(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings",
			"Json",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"HTTP",
			// Device details (P-2893): FDisplayMetrics (ApplicationCore), GRHIAdapterName
			// (RHI), and FSlateApplication::IsInitialized() (Slate) before the display read.
			"ApplicationCore",
			"RHI",
			"Slate",
			"SlateCore",
			// Steam Link: the generic online interfaces only (no Steam module). The
			// Steam Online Subsystem is used at run time when the game enables it.
			"OnlineSubsystem",
		});

		if (Target.Platform == UnrealTargetPlatform.Android)
		{
			// Android install referrer (P-3032): the JNI glue (Launch) and the UPL file
			// that adds com.android.installreferrer:installreferrer:2.2 and a Java helper.
			PrivateDependencyModuleNames.Add("Launch");
			AdditionalPropertiesForReceipt.Add("AndroidPlugin", Path.Combine(ModuleDirectory, "Manalens_UPL.xml"));
		}
	}
}

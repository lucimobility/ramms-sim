// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class Ramms : ModuleRules
{
	public Ramms(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		// Compile each file on its own: RammsCore and ChaosVehicles both declare an FWheelState, so the LUCI link
		// component and the vehicle code cannot share a unity file.
		bUseUnity = false;

		PublicDependencyModuleNames.AddRange(new string[] {
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"EnhancedInput",
			"ChaosVehicles",
			"PhysicsCore",
			"UMG",
			"Slate"
		});

		PublicIncludePaths.AddRange(new string[] {
			"Ramms",
			"Ramms/SportsCar",
			"Ramms/OffroadCar",
			"Ramms/Variant_Offroad",
			"Ramms/Variant_TimeTrial",
			"Ramms/Variant_TimeTrial/UI"
		});

		// LUCI link (Luci/RammsLuciLinkComponent): sonars + drive controller from RammsCore,
		// RMSS server from RammsStreaming, JSON for the telemetry/control messages.
		PrivateDependencyModuleNames.AddRange(new string[] { "RammsCore", "RammsStreaming", "Json" });

		// Pixel Streaming: RAMMS swaps the default streamer's video producer to
		// the viewport MediaCapture path (see doc/PIXEL_STREAMING_PLAN.md).
		// The stock backbuffer producer pushes EVERY Slate window's backbuffer,
		// so any persistent toast (e.g. an AssetGuideline notification) makes
		// the capture pipeline rebuild per frame and the stream stays black.
		// PixelStreaming2 only ships on these platforms.
		if (Target.Platform == UnrealTargetPlatform.Win64
			|| Target.Platform == UnrealTargetPlatform.Linux
			|| Target.Platform == UnrealTargetPlatform.Mac)
		{
			PrivateDependencyModuleNames.AddRange(new string[] {
				"PixelStreaming2",
				"PixelStreaming2Core",
				"MediaIOCore"
			});
			// FVideoProducerMediaCapture lives in the plugin's Internal API surface.
			PrivateIncludePaths.Add(System.IO.Path.Combine(
				EngineDirectory, "Plugins", "Media", "PixelStreaming2", "Source", "PixelStreaming2", "Internal"));
			PrivateDefinitions.Add("RAMMS_WITH_PIXEL_STREAMING=1");
		}
		else
		{
			PrivateDefinitions.Add("RAMMS_WITH_PIXEL_STREAMING=0");
		}

		// Uncomment if you are using Slate UI
		// PrivateDependencyModuleNames.AddRange(new string[] { "Slate", "SlateCore" });

		// Uncomment if you are using online features
		// PrivateDependencyModuleNames.Add("OnlineSubsystem");

		// To include OnlineSubsystemSteam, add it to the plugins section in your uproject file with the Enabled attribute set to true
	}
}

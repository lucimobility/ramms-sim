// Copyright Epic Games, Inc. All Rights Reserved.

#include "Luci/RammsLuciLinkComponent.h"

#include "Dom/JsonObject.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/SpringArmComponent.h"
#include "HAL/PlatformTime.h"
#include "RammsDifferentialDriveController.h"
#include "RammsRobotCameraComponent.h"
#include "RammsSonarSensorComponent.h"
#include "RammsStreamProtocol.h"
#include "RammsStreamServer.h"
#include "RammsStreamingSubsystem.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

DEFINE_LOG_CATEGORY_STATIC(LogRammsLuciLink, Log, All);

URammsLuciLinkComponent::URammsLuciLinkComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
}

void URammsLuciLinkComponent::BeginPlay()
{
	Super::BeginPlay();

	AActor* Owner = GetOwner();
	Owner->GetComponents<URammsSonarSensorComponent>(Sonars);
	Drive = Owner->FindComponentByClass<URammsDifferentialDriveController>();
	PoseComponent = FindPoseComponent();

	TArray<USpringArmComponent*> Arms;
	Owner->GetComponents<USpringArmComponent>(Arms);
	for (USpringArmComponent* Arm : Arms)
	{
		if (Arm->GetFName() == CameraArmName)
		{
			CameraArm = Arm;
			break;
		}
	}
	RobotCamera = Owner->FindComponentByClass<URammsRobotCameraComponent>();
	if (RobotCamera && bRequireMouseButtonToOrbit && !RobotCamera->OrbitButton.IsValid())
	{
		RobotCamera->OrbitButton = EKeys::RightMouseButton;
	}
	if (CameraArm)
	{
		CameraArmBaseRotation = CameraArm->GetRelativeRotation();
		CameraArmBaseLength = CameraArm->TargetArmLength;
		CameraArm->bDoCollisionTest = bCameraCollision;
		if (bCameraCollision && !CameraArm->SocketOffset.IsNearlyZero())
		{
			CameraArm->TargetOffset += CameraArm->SocketOffset;
			CameraArm->SocketOffset = FVector::ZeroVector;
		}
		CameraArm->bEnableCameraRotationLag = CameraRotationLagSpeed > 0.0f;
		CameraArm->CameraRotationLagSpeed = CameraRotationLagSpeed;
	}

	if (UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
	{
		Streaming = GI->GetSubsystem<URammsStreamingSubsystem>();
	}
	if (!Streaming)
	{
		UE_LOG(LogRammsLuciLink, Error, TEXT("%s: RammsStreaming subsystem not available; LUCI link disabled"), *GetName());
		SetComponentTickEnabled(false);
		return;
	}
	if (MinOutboundQueueSize > 0)
	{
		Streaming->MaxOutboundQueueSize = FMath::Max(Streaming->MaxOutboundQueueSize, MinOutboundQueueSize);
	}
	if (bAutoStartServer && !Streaming->IsServerRunning())
	{
		Streaming->StartServer(ServerPort);
	}
	if (FRammsStreamServer* Server = Streaming->GetServer(); Server && MinOutboundQueueSize > 0)
	{
		// Started before us (e.g. by a stream source): new connections take the server default.
		Server->DefaultMaxOutboundQueueSize = FMath::Max(Server->DefaultMaxOutboundQueueSize, MinOutboundQueueSize);
	}
	MessageHandle = Streaming->OnNativeMessageReceived.AddUObject(this, &URammsLuciLinkComponent::HandleStreamMessage);

	TArray<FString> Names;
	for (const URammsSonarSensorComponent* Sonar : Sonars)
	{
		FString Name = Sonar->GetFName().GetPlainNameString();
		Name.RemoveFromStart(SonarNamePrefix);
		Names.Add(Name);
	}
	UE_LOG(LogRammsLuciLink, Log, TEXT("%s on %s: %d sonars [%s], drive=%s, pose=%s, telemetry ch %d, control ch %d, RMSS port %d"),
		*GetName(), *Owner->GetName(), Sonars.Num(), *FString::Join(Names, TEXT(", ")),
		Drive ? TEXT("yes") : TEXT("NONE"), PoseComponent ? *PoseComponent->GetName() : TEXT("NONE"),
		TelemetryChannel, ControlChannel, Streaming->GetServerPort());
}

void URammsLuciLinkComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (Streaming && MessageHandle.IsValid())
	{
		Streaming->OnNativeMessageReceived.Remove(MessageHandle);
	}
	MessageHandle.Reset();
	if (bCommandActive)
	{
		ApplyDrive(0.0f, 0.0f);
		bCommandActive = false;
	}
	Super::EndPlay(EndPlayReason);
}

USceneComponent* URammsLuciLinkComponent::FindPoseComponent() const
{
	TArray<USceneComponent*> Scene;
	GetOwner()->GetComponents<USceneComponent>(Scene);
	for (USceneComponent* C : Scene)
	{
		if (C->GetFName() == PoseComponentName)
		{
			return C;
		}
	}
	return GetOwner()->GetRootComponent();
}

void URammsLuciLinkComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	// Command watchdog: the bridge also zeroes on its side, but UE must not depend on it staying alive.
	if (bCommandActive && FPlatformTime::Seconds() - LastCommandSeconds > CommandTimeoutSeconds)
	{
		ApplyDrive(0.0f, 0.0f);
		bCommandActive = false;
		UE_LOG(LogRammsLuciLink, Warning, TEXT("%s: no drive command for %.2f s; drive input zeroed"), *GetName(), CommandTimeoutSeconds);
	}

	TimeSinceTelemetry += DeltaTime;
	if (TimeSinceTelemetry >= 1.0f / TelemetryRateHz)
	{
		TimeSinceTelemetry = 0.0f;
		SendTelemetry();
	}
}

FString URammsLuciLinkComponent::BuildTelemetryJson() const
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();

	TSharedRef<FJsonObject> Ultrasonic = MakeShared<FJsonObject>();
	for (const URammsSonarSensorComponent* Sonar : Sonars)
	{
		if (!Sonar)
		{
			continue;
		}
		FString Name = Sonar->GetFName().GetPlainNameString(); // spawned instances get a "_0" number suffix
		Name.RemoveFromStart(SonarNamePrefix);
		const FSonarSensorData& Data = Sonar->CurrentData;
		if (Data.bHit && Data.Distance >= 0.0f)
		{
			Ultrasonic->SetNumberField(Name, Data.Distance);
		}
		else
		{
			Ultrasonic->SetField(Name, MakeShared<FJsonValueNull>());
		}
	}
	Root->SetObjectField(TEXT("ultrasonic"), Ultrasonic);

	if (PoseComponent)
	{
		const FRotator			R = PoseComponent->GetComponentRotation();
		TSharedRef<FJsonObject> Pose = MakeShared<FJsonObject>();
		Pose->SetNumberField(TEXT("pitch"), R.Pitch);
		Pose->SetNumberField(TEXT("yaw"), R.Yaw);
		Pose->SetNumberField(TEXT("roll"), R.Roll);
		Root->SetObjectField(TEXT("pose"), Pose);
	}

	FString															 Out;
	TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
	FJsonSerializer::Serialize(Root, Writer);
	return Out;
}

void URammsLuciLinkComponent::SendTelemetry()
{
	FRammsStreamServer* Server = Streaming ? Streaming->GetServer() : nullptr;
	if (!Server || !Server->IsListening() || Streaming->GetConnectionCount() == 0)
	{
		return;
	}
	TSharedRef<FRammsStreamMessage> Msg = MakeShared<FRammsStreamMessage>();
	Msg->Header.MessageType = ERammsStreamMessageType::MetadataOnly;
	Msg->Header.ChannelID = static_cast<uint16>(TelemetryChannel);
	Msg->Header.SequenceNum = ++TelemetrySeq;
	Msg->Header.Timestamp = (FDateTime::UtcNow() - FDateTime(1970, 1, 1)).GetTicks() / ETimespan::TicksPerMicrosecond;
	Msg->SetMetadataString(BuildTelemetryJson());
	Server->BroadcastToSubscribers(Msg);
}

void URammsLuciLinkComponent::HandleStreamMessage(int32 ConnectionId, const FRammsStreamMessage& Message)
{
	if (Message.Header.MessageType != ERammsStreamMessageType::MetadataOnly || Message.Header.ChannelID != ControlChannel)
	{
		return;
	}
	TSharedPtr<FJsonObject>			Json;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Message.GetMetadataString());
	if (!FJsonSerializer::Deserialize(Reader, Json) || !Json.IsValid())
	{
		UE_LOG(LogRammsLuciLink, Warning, TEXT("%s: bad control JSON from connection %d"), *GetName(), ConnectionId);
		return;
	}
	FString Cmd;
	if (!Json->TryGetStringField(TEXT("cmd"), Cmd))
	{
		return;
	}
	if (Cmd == TEXT("camera"))
	{
		double Yaw = 0.0;
		double Pitch = 0.0;
		double Zoom = 1.0;
		bool   bReset = false;
		Json->TryGetNumberField(TEXT("yaw"), Yaw);
		Json->TryGetNumberField(TEXT("pitch"), Pitch);
		Json->TryGetNumberField(TEXT("zoom"), Zoom);
		Json->TryGetBoolField(TEXT("reset"), bReset);
		if (FMath::IsFinite(Yaw) && FMath::IsFinite(Pitch) && FMath::IsFinite(Zoom) && Zoom > 0.0)
		{
			ApplyCamera(static_cast<float>(Yaw), static_cast<float>(Pitch), static_cast<float>(Zoom), bReset);
		}
		return;
	}
	double Throttle = 0.0;
	double Steer = 0.0;
	if (Cmd != TEXT("drive") || !Json->TryGetNumberField(TEXT("throttle"), Throttle) || !Json->TryGetNumberField(TEXT("steer"), Steer))
	{
		return;
	}
	if (!FMath::IsFinite(Throttle) || !FMath::IsFinite(Steer))
	{
		return;
	}
	LastCommandSeconds = FPlatformTime::Seconds();
	bCommandActive = true;
	ApplyDrive(FMath::Clamp(static_cast<float>(Throttle), -1.0f, 1.0f), FMath::Clamp(static_cast<float>(Steer), -1.0f, 1.0f));
	if (bLogCommands)
	{
		UE_LOG(LogRammsLuciLink, Log, TEXT("%s: drive throttle=%.3f steer=%.3f"), *GetName(), Throttle, Steer);
	}
}

void URammsLuciLinkComponent::ApplyCamera(float DeltaYawDeg, float DeltaPitchDeg, float ZoomFactor, bool bReset)
{
	// Spring-arm pitch is negative looking down, so +DeltaPitchDeg (a higher view) lowers it.
	if (RobotCamera)
	{
		if (bReset)
		{
			RobotCamera->ResetOrbit();
		}
		RobotCamera->Orbit(DeltaYawDeg, -DeltaPitchDeg);
		if (ZoomFactor != 1.0f)
		{
			RobotCamera->Zoom(RobotCamera->GetDesiredArmLength() * (ZoomFactor - 1.0f));
		}
		return;
	}
	if (!CameraArm)
	{
		return;
	}
	if (bReset)
	{
		CameraArm->SetRelativeRotation(CameraArmBaseRotation);
		CameraArm->TargetArmLength = CameraArmBaseLength;
	}
	FRotator Rot = CameraArm->GetRelativeRotation();
	Rot.Yaw = FRotator::NormalizeAxis(Rot.Yaw + DeltaYawDeg);
	Rot.Pitch = FMath::Clamp(Rot.Pitch - DeltaPitchDeg, -85.0f, 15.0f);
	CameraArm->SetRelativeRotation(Rot);
	CameraArm->TargetArmLength = FMath::Clamp(CameraArm->TargetArmLength * ZoomFactor, 60.0f, 1500.0f);
}

void URammsLuciLinkComponent::ApplyDrive(float Throttle, float Steer)
{
	if (Drive)
	{
		Drive->SetExternalDriveInput(FVector2D(Steer, Throttle));
	}
}

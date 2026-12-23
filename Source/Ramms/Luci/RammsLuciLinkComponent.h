// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "RammsLuciLinkComponent.generated.h"

class URammsSonarSensorComponent;
class USpringArmComponent;
class URammsRobotCameraComponent;
class URammsDifferentialDriveController;
class URammsStreamingSubsystem;
struct FRammsStreamMessage;

/**
 * Links a LUCI chair pawn to the external arpa-sim-bridge (Python) over RMSS.
 *
 * Out (UE -> bridge): MetadataOnly JSON on TelemetryChannel at TelemetryRateHz:
 *   {"ultrasonic": {"front_left": 123.4 | null, ...},   // cm, null = no hit
 *    "pose": {"pitch": deg, "yaw": deg, "roll": deg}}    // UE rotator of PoseComponentName
 * Sonar names are the URammsSonarSensorComponent names with SonarNamePrefix removed,
 * so a sonar called "US_front_left" reports as LUCI's "front_left".
 *
 * In (bridge -> UE): MetadataOnly JSON on ControlChannel:
 *   {"cmd": "drive", "throttle": -1..1, "steer": -1..1}  // +steer = turn right
 * applied with URammsDifferentialDriveController::SetExternalDriveInput(X = steer, Y = throttle).
 * If no command arrives for CommandTimeoutSeconds, the drive input is zeroed.
 *   {"cmd": "camera", "yaw": deg, "pitch": deg, "zoom": factor, "reset": bool}
 * moves the view camera by a delta: +yaw orbits right, +pitch looks from higher up, zoom
 * multiplies the arm length (1 = unchanged), reset restores the authored view. Goes through the
 * pawn's URammsRobotCameraComponent when it has one (so mouse orbit/zoom and the pad combine),
 * otherwise straight to the CameraArmName spring arm.
 *
 * Uses existing RMSS message types only; the wire protocol is unchanged.
 * Camera frames are not sent here: use one URammsStreamSourceComponent per LUCI camera.
 */
UCLASS(ClassGroup = (Ramms), meta = (BlueprintSpawnableComponent))
class RAMMS_API URammsLuciLinkComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	URammsLuciLinkComponent();

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** Start the RMSS server at BeginPlay if nothing else has. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Server")
	bool bAutoStartServer = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Server", meta = (EditCondition = "bAutoStartServer"))
	int32 ServerPort = 30030;

	/** Raise the RMSS per-client outbound queue to at least this many messages (applies to clients
	 *  that connect after BeginPlay). The subsystem default is 3, but one camera set is 6 messages
	 *  (RGB + depth x 3) enqueued in one burst while the send thread flushes every 10 ms, so with 3
	 *  whole cameras were dropped whenever a flush landed late. 0 = leave the setting alone. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Server", meta = (ClampMin = "0"))
	int32 MinOutboundQueueSize = 32;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Channels")
	int32 TelemetryChannel = 200;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Channels")
	int32 ControlChannel = 201;

	/** Telemetry send rate. Keep well above LUCI's 20 Hz ultrasonic rate so the bridge always has fresh data. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Telemetry", meta = (ClampMin = "1.0", ClampMax = "200.0"))
	float TelemetryRateHz = 50.0f;

	/** Prefix stripped from sonar component names to get the LUCI sensor name. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Telemetry")
	FString SonarNamePrefix = TEXT("US_");

	/** Scene component whose world rotation is reported as the chair pose (falls back to the root). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Telemetry")
	FName PoseComponentName = TEXT("chassis");

	/** Zero the drive input if no command arrives for this long. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Drive", meta = (ClampMin = "0.05"))
	float CommandTimeoutSeconds = 0.25f;

	/** Follow-camera spring arm: gets the collision test and yaw lag, and takes "camera" commands
	 *  directly when the pawn has no URammsRobotCameraComponent. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Camera")
	FName CameraArmName = TEXT("FollowArm");

	/** Turn on the arm's collision test so walls pull the camera in instead of blocking the view.
	 *  Its socket offset moves into the target offset, so the trace starts above the floor rather
	 *  than at the chassis (just under the floor plane, which would pull the camera below it). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Camera")
	bool bCameraCollision = true;

	/** If the pawn's URammsRobotCameraComponent has no OrbitButton it orbits on every cursor move,
	 *  anywhere on the desktop; give it the right mouse button so only a drag in the viewport orbits. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Camera")
	bool bRequireMouseButtonToOrbit = true;

	/** Smooth the arm's yaw so a chair spinning in place does not whip the view. 0 = off. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Camera", meta = (ClampMin = "0.0"))
	float CameraRotationLagSpeed = 6.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LUCI Link|Debug")
	bool bLogCommands = false;

	/** True while bridge drive commands are arriving. */
	UFUNCTION(BlueprintPure, Category = "Ramms|LUCI Link")
	bool IsCommandActive() const { return bCommandActive; }

	/** Build the telemetry JSON that would be sent now (exposed for debugging). */
	UFUNCTION(BlueprintCallable, Category = "Ramms|LUCI Link")
	FString BuildTelemetryJson() const;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	void			 HandleStreamMessage(int32 ConnectionId, const FRammsStreamMessage& Message);
	void			 ApplyDrive(float Throttle, float Steer);
	void			 ApplyCamera(float DeltaYawDeg, float DeltaPitchDeg, float ZoomFactor, bool bReset);
	void			 SendTelemetry();
	USceneComponent* FindPoseComponent() const;

	UPROPERTY(Transient)
	TArray<TObjectPtr<URammsSonarSensorComponent>> Sonars;

	UPROPERTY(Transient)
	TObjectPtr<URammsDifferentialDriveController> Drive;

	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> PoseComponent;

	UPROPERTY(Transient)
	TObjectPtr<URammsStreamingSubsystem> Streaming;

	UPROPERTY(Transient)
	TObjectPtr<USpringArmComponent> CameraArm;

	UPROPERTY(Transient)
	TObjectPtr<URammsRobotCameraComponent> RobotCamera;

	FRotator CameraArmBaseRotation = FRotator::ZeroRotator;
	float	 CameraArmBaseLength = 0.0f;

	FDelegateHandle MessageHandle;
	float			TimeSinceTelemetry = 0.0f;
	uint32			TelemetrySeq = 0;
	double			LastCommandSeconds = -1.0;
	bool			bCommandActive = false;
};

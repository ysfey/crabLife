#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CrabLifeAudioSubsystem.generated.h"

class ACharacter;
class AController;
class APawn;
class APlayerController;
class UBoxComponent;
class UFMODAudioComponent;
class UFMODEvent;
class UPrimitiveComponent;
class UStaticMeshComponent;
class UTimelineComponent;

UCLASS()
class UCrabLifeAudioSubsystem final : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
    virtual bool DoesSupportWorldType(EWorldType::Type WorldType) const override;
    virtual void OnWorldBeginPlay(UWorld& World) override;
    virtual void Deinitialize() override;
    virtual void Tick(float DeltaSeconds) override;
    virtual bool IsTickable() const override;
    virtual TStatId GetStatId() const override;

private:
    struct FMovementSound
    {
        TWeakObjectPtr<UTimelineComponent> Timeline;
        TWeakObjectPtr<UFMODAudioComponent> Playback;
        bool bPlatform = false;
        bool bPlaying = false;
        bool bReversing = false;
        float Position = 0;
    };

    struct FPlate
    {
        TWeakObjectPtr<AActor> Actor;
        TWeakObjectPtr<UBoxComponent> Trigger;
        bool bPressed = false;
    };

    struct FScientist
    {
        TWeakObjectPtr<ACharacter> Actor;
        TWeakObjectPtr<UFMODAudioComponent> Voice;
        double NextVoice = 0;
        bool bHasBeenPossessed = false;
    };

    struct FProximitySound
    {
        TArray<TWeakObjectPtr<UStaticMeshComponent>> Sources;
        TWeakObjectPtr<UStaticMeshComponent> ActiveSource;
        TWeakObjectPtr<UFMODAudioComponent> Playback;
    };

    void RegisterActor(AActor* Actor);
    void ScanActor(AActor& Actor);
    void UpdatePlayer(APlayerController& Controller, APawn* Pawn, double Now);
    void UpdateMovementSounds();
    void UpdateScientists(APawn* Pawn, double Now);
    void UpdateFootsteps(ACharacter& Character, bool bScientist, bool bInVent, double Now);
    void UpdateAmbience(AController* Controller, APawn* Pawn, bool bScientist, bool bInVent, double Now);
    void UpdateProximitySound(FProximitySound& Sound, FName EventName, FVector Location, double Radius = 450.0);
    void OnInteracted(APlayerController& Controller, APawn& Pawn);
    bool IsInsideVent(const ACharacter& Character) const;
    int32 CountNearbyDrums(FVector Point) const;
    UFMODEvent* FindEvent(FName Name);
    void PlayOneShot(FName Name, FVector Location);
    UFMODAudioComponent* BeginAttached(FName Name, AActor& Actor);
    UFMODAudioComponent* BeginAttached(FName Name, USceneComponent& Parent);
    void SetLoop(TWeakObjectPtr<UFMODAudioComponent>& Handle, FName Name, AActor* Owner);
    static void EndSound(TWeakObjectPtr<UFMODAudioComponent>& Handle, bool bImmediate = false);

    UFUNCTION()
    void OnCrabHit(AActor* SelfActor, AActor* OtherActor, FVector NormalImpulse, const FHitResult& Hit);

    UFUNCTION()
    void OnScientistControllerChanged(APawn* Pawn, AController* OldController, AController* NewController);

    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UFMODEvent>> Events;

    TArray<TWeakObjectPtr<AActor>> PendingActors;
    TArray<FMovementSound> MovementSounds;
    TArray<FPlate> Plates;
    TArray<FScientist> Scientists;
    TArray<TWeakObjectPtr<AActor>> Panels;
    TArray<TWeakObjectPtr<UStaticMeshComponent>> Vents;
    TArray<TWeakObjectPtr<UStaticMeshComponent>> Drums;
    FProximitySound Lamps;
    FProximitySound Computers;
    FProximitySound Doners;
    FDelegateHandle ActorSpawnedHandle;
    TWeakObjectPtr<APawn> PreviousPawn;
    TWeakObjectPtr<UFMODAudioComponent> VentLoop;
    TWeakObjectPtr<UFMODAudioComponent> CrabStepsLoop;
    TWeakObjectPtr<UFMODAudioComponent> PossessionLoop;
    TWeakObjectPtr<UFMODAudioComponent> BackgroundLoop;
    FVector PreviousStepLocation = FVector::ZeroVector;
    float StepDistance = 0;
    int32 NextStep = 0;
    double NextStepTime = 0;
    double NextDrumTime = 0;
    double NextAmbienceCheck = 0;
    double NextVoiceCheck = 0;
    double LastWallHit = -100;
    bool bWasGrounded = false;
    bool bCrabWasPouncing = false;
    bool bAudioActive = false;
    bool bPlacedBackground = false;
};



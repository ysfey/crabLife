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
        float Volume = 0;
    };

    struct FPlate
    {
        TWeakObjectPtr<AActor> Actor;
        TWeakObjectPtr<UBoxComponent> Trigger;
        bool bPressed = false;
    };

    struct FBreakableDoor
    {
        TWeakObjectPtr<AActor> Actor;
        TWeakObjectPtr<UStaticMeshComponent> Leaf;
        FVector Location = FVector::ZeroVector;
        bool bBroken = false;
    };

    struct FScientist
    {
        TWeakObjectPtr<ACharacter> Actor;
        TWeakObjectPtr<UFMODAudioComponent> Voice;
        double NextVoice = 0;
        float Volume = 0;
        bool bHasBeenPossessed = false;
    };

    struct FAmbientSource
    {
        TWeakObjectPtr<UStaticMeshComponent> Mesh;
        TWeakObjectPtr<UFMODAudioComponent> Playback;
        float Volume = 0;
    };

    void RegisterActor(AActor* Actor);
    void ScanActor(AActor& Actor);
    void UpdatePlayer(APlayerController& Controller, APawn* Pawn, FVector Listener, double Now, float DeltaSeconds);
    void UpdateMovementSounds(FVector Listener, float DeltaSeconds);
    void UpdateBreakableDoors();
    void UpdateScientists(APawn* Pawn, FVector Listener, double Now, float DeltaSeconds);
    void UpdateFootsteps(ACharacter& Character, bool bScientist, bool bGuard, bool bInVent, double Now);
    void UpdateAmbience(AController* Controller, APawn* Pawn, FVector Listener, bool bScientist, bool bInVent, float DeltaSeconds);
    void UpdateProximitySound(TArray<FAmbientSource>& Sources, FName EventName, const FVector* Listener,
        double Radius, float DeltaSeconds, bool bDrums = false);
    void UpdateFadingLoop(TWeakObjectPtr<UFMODAudioComponent>& Handle, FName EventName, AActor* Owner,
        bool bActive, float& Volume, float DeltaSeconds, float AttackSeconds, float ReleaseSeconds);
    void OnInteracted(APlayerController& Controller, APawn& Pawn);
    bool IsInsideVent(const ACharacter& Character) const;
    UFMODEvent* FindEvent(FName Name);
    void PlayOneShot(FName Name, FVector Location, float Volume = 1.0f, float Pitch = 1.0f, int32 StepVariant = INDEX_NONE);
    UFMODAudioComponent* BeginAttached(FName Name, AActor& Actor, float Volume = 1.0f);
    UFMODAudioComponent* BeginAttached(FName Name, USceneComponent& Parent, float Volume,
        FVector RelativeLocation = FVector::ZeroVector, bool bDrum = false);
    void SetLoop(TWeakObjectPtr<UFMODAudioComponent>& Handle, FName Name, AActor* Owner);
    static void EndSound(TWeakObjectPtr<UFMODAudioComponent>& Handle, bool bImmediate = false);

    UFUNCTION()
    void OnCrabHit(AActor* SelfActor, AActor* OtherActor, FVector NormalImpulse, const FHitResult& Hit);

    UFUNCTION()
    void OnScientistControllerChanged(APawn* Pawn, AController* OldController, AController* NewController);

    UFUNCTION()
    void OnDonerCollected(AActor* Pickup);

    UFUNCTION()
    void OnBreakableDoorDestroyed(AActor* Door);

    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UFMODEvent>> Events;

    TArray<TWeakObjectPtr<AActor>> PendingActors;
    TArray<FMovementSound> MovementSounds;
    TArray<FPlate> Plates;
    TArray<FBreakableDoor> BreakableDoors;
    TArray<FScientist> Scientists;
    TArray<TWeakObjectPtr<AActor>> Panels;
    TArray<TWeakObjectPtr<UStaticMeshComponent>> Vents;
    TArray<FAmbientSource> Drums;
    TArray<FAmbientSource> Lamps;
    TArray<FAmbientSource> Computers;
    TArray<FAmbientSource> Doners;
    FDelegateHandle ActorSpawnedHandle;
    TWeakObjectPtr<APawn> PreviousPawn;
    TWeakObjectPtr<UFMODAudioComponent> VentLoop;
    TWeakObjectPtr<UFMODAudioComponent> LaserLoop;
    TWeakObjectPtr<UFMODAudioComponent> PossessionLoop;
    TWeakObjectPtr<UFMODAudioComponent> BackgroundLoop;
    FVector PreviousStepLocation = FVector::ZeroVector;
    float StepDistance = 0;
    TArray<int32> HumanStepOrder;
    TArray<int32> CrabStepOrder;
    int32 LastHumanStep = INDEX_NONE;
    int32 LastCrabStep = INDEX_NONE;
    double NextStepTime = 0;
    double VentAudibleUntil = 0;
    double LastWallHit = -100;
    float VentVolume = 0;
    float LaserVolume = 0;
    bool bWasGrounded = false;
    bool bCrabWasPouncing = false;
    bool bAudioActive = false;
    bool bPlacedBackground = false;
};



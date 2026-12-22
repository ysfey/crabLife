#include "CrabLifeAudioSubsystem.h"

#include "Components/BoxComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TimelineComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FMODAmbientSound.h"
#include "FMODAudioComponent.h"
#include "FMODBlueprintStatics.h"
#include "FMODEvent.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
#include "Modules/ModuleManager.h"
#include "UObject/UnrealType.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, CrabLifeAudio)
DEFINE_LOG_CATEGORY_STATIC(LogCrabLifeAudio, Log, All);

namespace
{
    bool HasClass(const AActor* Actor, FName ClassName)
    {
        for (const UClass* Type = Actor ? Actor->GetClass() : nullptr; Type; Type = Type->GetSuperClass())
        {
            if (Type->GetFName() == ClassName)
            {
                return true;
            }
        }
        return false;
    }

    bool IsScientist(const AActor* Actor)
    {
        return HasClass(Actor, TEXT("BP_Enemy_Scientist_C"));
    }

    bool IsCrab(const AActor* Actor)
    {
        return HasClass(Actor, TEXT("BP_Headcrab_C")) || HasClass(Actor, TEXT("BP_Headcrab_Fatih_C"));
    }

    bool IsGuard(const AActor* Actor)
    {
        return HasClass(Actor, TEXT("BP_Enemy_Guard_C"));
    }

    bool IsBrokenDoorLeaf(const UStaticMeshComponent& Leaf)
    {
        return !Leaf.IsVisible() && Leaf.GetCollisionEnabled() == ECollisionEnabled::NoCollision;
    }

    bool HasActiveLaser(const APawn& Guard)
    {
        TInlineComponentArray<UInstancedStaticMeshComponent*> Beams(&Guard);
        return Beams.ContainsByPredicate([](const UInstancedStaticMeshComponent* Beam)
        {
            const FName Name = Beam->GetFName();
            return (Name == TEXT("RayMesh") || Name == TEXT("defaultRayMesh") || Name == TEXT("affectedRayMesh")) &&
                Beam->GetInstanceCount() > 0;
        });
    }

    float NearGain(double Distance, double Radius, double FullVolumeDistance = 65.0)
    {
        const double Nearness = FMath::Clamp((Radius - Distance) / (Radius - FullVolumeDistance), 0.0, 1.0);
        const double Curve = Nearness * Nearness * (3.0 - 2.0 * Nearness);
        return static_cast<float>(FMath::Pow(Curve, 2.7));
    }

    float FadeVolume(float Current, float Target, float DeltaSeconds, float Seconds = 0.16f)
    {
        return FMath::Lerp(Current, Target, 1.0f - FMath::Exp(-DeltaSeconds / Seconds));
    }

    void SetFadingGain(UFMODAudioComponent& Component, float Volume)
    {
        const float Decibels = 20.0f * FMath::LogX(10.0f, FMath::Max(Volume, 0.0001f));
        Component.SetParameter(TEXT("ProximityGainDb"), Decibels);
    }

    int32 DrawFootstep(TArray<int32>& Order, int32& Last)
    {
        if (Order.IsEmpty())
        {
            for (int32 Index = 0; Index < 8; ++Index) Order.Add(Index);
            for (int32 End = Order.Num() - 1; End > 0; --End) Order.Swap(End, FMath::RandRange(0, End));
            if (Order.Last() == Last) Order.Swap(0, Order.Num() - 1);
        }
        Last = Order.Pop(EAllowShrinking::No);
        return Last;
    }

    TOptional<bool> ReadFlag(const AActor& Actor, FName Name)
    {
        const FBoolProperty* Property = FindFProperty<FBoolProperty>(Actor.GetClass(), Name);
        return Property ? TOptional<bool>(Property->GetPropertyValue_InContainer(&Actor)) : TOptional<bool>();
    }
}

bool UCrabLifeAudioSubsystem::DoesSupportWorldType(EWorldType::Type WorldType) const
{
    return WorldType == EWorldType::PIE || WorldType == EWorldType::Game;
}

void UCrabLifeAudioSubsystem::OnWorldBeginPlay(UWorld& World)
{
    Super::OnWorldBeginPlay(World);
    const FString MapName = World.GetMapName();
    if (World.GetNetMode() == NM_DedicatedServer ||
        (!MapName.EndsWith(TEXT("LVL_BlockOut_Lab"), ESearchCase::IgnoreCase) &&
         !MapName.EndsWith(TEXT("Lvl_Final"), ESearchCase::IgnoreCase)))
    {
        return;
    }
    bAudioActive = true;
    for (TActorIterator<AActor> It(&World); It; ++It)
    {
        ScanActor(**It);
    }
    ActorSpawnedHandle = World.AddOnActorSpawnedHandler(FOnActorSpawned::FDelegate::CreateUObject(
        this, &UCrabLifeAudioSubsystem::RegisterActor));
    UE_LOG(LogCrabLifeAudio, Log, TEXT("Watching %d door/platform timelines, %d plates, %d scientists, %d vents, %d drums, %d lamps, %d computers and %d doners"),
        MovementSounds.Num(), Plates.Num(), Scientists.Num(), Vents.Num(), Drums.Num(), Lamps.Num(), Computers.Num(), Doners.Num());
}

void UCrabLifeAudioSubsystem::Deinitialize()
{
    if (ActorSpawnedHandle.IsValid() && GetWorld())
    {
        GetWorld()->RemoveOnActorSpawnedHandler(ActorSpawnedHandle);
    }
    if (APawn* Pawn = PreviousPawn.Get())
    {
        Pawn->OnActorHit.RemoveDynamic(this, &UCrabLifeAudioSubsystem::OnCrabHit);
    }
    EndSound(VentLoop, true);
    EndSound(LaserLoop, true);
    EndSound(PossessionLoop, true);
    EndSound(BackgroundLoop, true);
    for (TArray<FAmbientSource>* Sources : {&Lamps, &Computers, &Doners, &Drums})
    {
        for (FAmbientSource& Source : *Sources) EndSound(Source.Playback, true);
    }
    for (FScientist& Scientist : Scientists)
    {
        if (ACharacter* Actor = Scientist.Actor.Get())
        {
            Actor->ReceiveControllerChangedDelegate.RemoveDynamic(this, &UCrabLifeAudioSubsystem::OnScientistControllerChanged);
        }
        EndSound(Scientist.Voice, true);
    }
    for (FMovementSound& Movement : MovementSounds) EndSound(Movement.Playback, true);
    bAudioActive = false;
    Super::Deinitialize();
}

bool UCrabLifeAudioSubsystem::IsTickable() const
{
    return bAudioActive && Super::IsTickable();
}

TStatId UCrabLifeAudioSubsystem::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(UCrabLifeAudioSubsystem, STATGROUP_Tickables);
}

void UCrabLifeAudioSubsystem::RegisterActor(AActor* Actor)
{
    PendingActors.Add(Actor);
}

void UCrabLifeAudioSubsystem::ScanActor(AActor& Actor)
{
    const bool bPlatform = HasClass(&Actor, TEXT("BP_Int_Plats_C"));
    if (bPlatform || HasClass(&Actor, TEXT("BP_Door_C")) || HasClass(&Actor, TEXT("BP_Door_Mechanic_C")))
    {
        if (UTimelineComponent* Timeline = Actor.FindComponentByClass<UTimelineComponent>())
        {
            FMovementSound& Movement = MovementSounds.AddDefaulted_GetRef();
            Movement.Timeline = Timeline;
            Movement.bPlatform = bPlatform;
            Movement.bPlaying = Timeline->IsPlaying();
            Movement.bReversing = Timeline->IsReversing();
            Movement.Position = Timeline->GetPlaybackPosition();
        }
    }
    if (bPlatform || HasClass(&Actor, TEXT("BP_Int_YKDoor_C"))) Panels.Add(&Actor);
    if (HasClass(&Actor, TEXT("BP_PressurePlate_C")) || HasClass(&Actor, TEXT("BP_Plate_C")) ||
        HasClass(&Actor, TEXT("BP_ScientistPlate_C")))
    {
        FPlate& Plate = Plates.AddDefaulted_GetRef();
        Plate.Actor = &Actor;
        Plate.Trigger = Actor.FindComponentByClass<UBoxComponent>();
        Plate.bPressed = !Plate.Trigger.IsValid() && ReadFlag(Actor, TEXT("isPressed")).Get(false);
    }
    ACharacter* Character = Cast<ACharacter>(&Actor);
    if (Character && IsScientist(Character))
    {
        FScientist& Scientist = Scientists.AddDefaulted_GetRef();
        Scientist.Actor = Character;
        Scientist.NextVoice = GetWorld()->GetTimeSeconds() + FMath::FRandRange(0.4f, 3.5f);
        Scientist.bHasBeenPossessed = Character->IsPlayerControlled();
        Character->ReceiveControllerChangedDelegate.AddUniqueDynamic(this, &UCrabLifeAudioSubsystem::OnScientistControllerChanged);
    }
    if (const AFMODAmbientSound* Sound = Cast<AFMODAmbientSound>(&Actor))
    {
        const UFMODAudioComponent* Component = Sound->FindComponentByClass<UFMODAudioComponent>();
        bPlacedBackground |= Component && Component->Event &&
            Component->Event->GetFName() == TEXT("General_Background_Sound") && Component->bAutoActivate;
        return;
    }

    if (HasClass(&Actor, TEXT("BP_DonerPickup_C")))
    {
        Actor.OnDestroyed.AddUniqueDynamic(this, &UCrabLifeAudioSubsystem::OnDonerCollected);
    }

    TInlineComponentArray<UStaticMeshComponent*> Meshes(&Actor);
    if (HasClass(&Actor, TEXT("BP_Blast_Door_C")) || HasClass(&Actor, TEXT("BP_MegaBlastDoor_C")) ||
        Actor.ActorHasTag(TEXT("softW")) || Actor.ActorHasTag(TEXT("hardW")))
    {
        if (UStaticMeshComponent** Leaf = Meshes.FindByPredicate([](const UStaticMeshComponent* Component)
        {
            const UStaticMesh* Mesh = Component->GetStaticMesh();
            return Mesh && (Mesh->GetFName() == TEXT("SM_HL1_BlastDoor_Kapi") ||
                Mesh->GetFName() == TEXT("SM_HL1_MegaBlast_Kapi"));
        }))
        {
            FBreakableDoor& Door = BreakableDoors.AddDefaulted_GetRef();
            Door.Actor = &Actor;
            Door.Leaf = *Leaf;
            Door.Location = (*Leaf)->Bounds.Origin;
            Door.bBroken = IsBrokenDoorLeaf(**Leaf);
            Actor.OnDestroyed.AddUniqueDynamic(this, &UCrabLifeAudioSubsystem::OnBreakableDoorDestroyed);
        }
    }
    for (UStaticMeshComponent* Component : Meshes)
    {
        const UStaticMesh* Mesh = Component->GetStaticMesh();
        if (!Mesh) continue;
        if (Mesh->GetFName() == TEXT("SM_RetroLab_ChemicalDrum"))
        {
            Drums.AddDefaulted_GetRef().Mesh = Component;
        }
        else if (Mesh->GetFName() == TEXT("SM_RetroLab_FluorescentGrateLight") ||
                 Mesh->GetFName() == TEXT("SM_RetroLab_FluorescentGrateLight6"))
        {
            Lamps.AddDefaulted_GetRef().Mesh = Component;
        }
        else if (Mesh->GetFName() == TEXT("SM_RetroLab_MainframeMonitorWall") ||
                 Mesh->GetFName() == TEXT("SM_RetroLab_LargeControlConsole"))
        {
            Computers.AddDefaulted_GetRef().Mesh = Component;
        }
        else if (Mesh->GetFName() == TEXT("SM_Doner"))
        {
            Doners.AddDefaulted_GetRef().Mesh = Component;
        }
        else if (Mesh->GetName().StartsWith(TEXT("SM_HL1_Duct_Duz")) ||
                 Mesh->GetFName() == TEXT("SM_HL1_Duct_Kenar") ||
                 Mesh->GetFName() == TEXT("SM_Vent"))
        {
            Vents.Add(Component);
        }
    }
}

void UCrabLifeAudioSubsystem::Tick(float DeltaSeconds)
{
    UWorld* World = GetWorld();
    if (!World || !World->HasBegunPlay()) return;

    PendingActors.RemoveAllSwap([this](const TWeakObjectPtr<AActor>& Weak)
    {
        AActor* Actor = Weak.Get();
        if (!Actor) return true;
        if (!Actor->HasActorBegunPlay()) return false;
        ScanActor(*Actor);
        return true;
    });

    APlayerController* Controller = World->GetFirstPlayerController();
    APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
    const double Now = World->GetTimeSeconds();
    FVector Listener = Pawn ? Pawn->GetActorLocation() : FVector::ZeroVector;
    FRotator View;
    if (Controller) Controller->GetPlayerViewPoint(Listener, View);
    UpdateMovementSounds(Listener, DeltaSeconds);
    UpdateBreakableDoors();
    if (Controller) UpdatePlayer(*Controller, Pawn, Listener, Now, DeltaSeconds);
    UpdateScientists(Pawn, Listener, Now, DeltaSeconds);
}

void UCrabLifeAudioSubsystem::UpdateBreakableDoors()
{
    BreakableDoors.RemoveAllSwap([](const FBreakableDoor& Door) { return !Door.Actor.IsValid(); }, EAllowShrinking::No);
    for (FBreakableDoor& Door : BreakableDoors)
    {
        const UStaticMeshComponent* Leaf = Door.Leaf.Get();
        if (!Leaf) continue;
        const bool bWasBroken = Door.bBroken;
        Door.bBroken = IsBrokenDoorLeaf(*Leaf);
        if (Door.bBroken && !bWasBroken)
        {
            PlayOneShot(TEXT("Door_Boom"), Leaf->Bounds.Origin);
        }
    }
}

void UCrabLifeAudioSubsystem::OnBreakableDoorDestroyed(AActor* Door)
{
    if (!Door || !GetWorld() || GetWorld()->bIsTearingDown) return;
    const TWeakObjectPtr<AActor> Key(Door);
    FBreakableDoor* State = BreakableDoors.FindByPredicate([&Key](const FBreakableDoor& Entry)
    {
        return Entry.Actor.HasSameIndexAndSerialNumber(Key);
    });
    if (State && !State->bBroken)
    {
        State->bBroken = true;
        PlayOneShot(TEXT("Door_Boom"), State->Location);
    }
}

void UCrabLifeAudioSubsystem::UpdateMovementSounds(FVector Listener, float DeltaSeconds)
{
    for (FMovementSound& Movement : MovementSounds)
    {
        UTimelineComponent* Timeline = Movement.Timeline.Get();
        if (!Timeline) continue;
        const bool bPlaying = Timeline->IsPlaying();
        const bool bReversing = Timeline->IsReversing();
        const float Position = Timeline->GetPlaybackPosition();
        const bool bStarted = bPlaying && (!Movement.bPlaying || bReversing != Movement.bReversing);
        const bool bFinishedBetweenTicks = !bPlaying && !Movement.bPlaying &&
            !FMath::IsNearlyEqual(Position, Movement.Position);
        if (bStarted || (!Movement.bPlatform && bFinishedBetweenTicks))
        {
            if (AActor* Owner = Timeline->GetOwner())
            {
                if (Movement.bPlatform)
                {
                    EndSound(Movement.Playback);
                    Movement.Volume = 0;
                    Movement.Playback = BeginAttached(TEXT("Platform"), *Owner, Movement.Volume);
                }
                else
                {
                    PlayOneShot(TEXT("Door_Opening"), Owner->GetActorLocation());
                }
            }
        }
        else if (!bPlaying && Movement.bPlaying && Movement.bPlatform)
        {
            EndSound(Movement.Playback);
        }
        if (UFMODAudioComponent* Playback = Movement.Playback.Get())
        {
            Movement.Volume = FadeVolume(Movement.Volume, NearGain(FVector::Distance(Listener, Timeline->GetOwner()->GetActorLocation()), 900.0), DeltaSeconds);
            SetFadingGain(*Playback, Movement.Volume);
        }
        Movement.bPlaying = bPlaying;
        Movement.bReversing = bReversing;
        Movement.Position = Position;
    }

    for (FPlate& State : Plates)
    {
        const AActor* Plate = State.Actor.Get();
        if (!Plate) continue;
        bool bPressed = false;
        if (const UBoxComponent* Trigger = State.Trigger.Get())
        {
            TArray<AActor*> Occupants;
            Trigger->GetOverlappingActors(Occupants, APawn::StaticClass());
            bPressed = Occupants.ContainsByPredicate([](const AActor* Actor)
            {
                return IsScientist(Actor) || IsCrab(Actor);
            });
        }
        else
        {
            bPressed = ReadFlag(*Plate, TEXT("isPressed")).Get(false);
        }
        if (bPressed && !State.bPressed)
        {
            PlayOneShot(TEXT("Pressure_plate"), Plate->GetActorLocation());
        }
        State.bPressed = bPressed;
    }
}

void UCrabLifeAudioSubsystem::UpdatePlayer(APlayerController& Controller, APawn* Pawn, FVector Listener, double Now, float DeltaSeconds)
{
    APawn* Previous = PreviousPawn.Get();
    const bool bScientist = IsScientist(Pawn);
    const bool bGuard = IsGuard(Pawn);
    if (Pawn != Previous)
    {
        if (Previous) Previous->OnActorHit.RemoveDynamic(this, &UCrabLifeAudioSubsystem::OnCrabHit);
        if (IsCrab(Pawn)) Pawn->OnActorHit.AddUniqueDynamic(this, &UCrabLifeAudioSubsystem::OnCrabHit);
        if (bScientist && IsCrab(Previous)) PlayOneShot(TEXT("Headcrab_Possesing_Sound"), Pawn->GetActorLocation());
        EndSound(PossessionLoop);
        EndSound(VentLoop);
        EndSound(LaserLoop, true);
        VentAudibleUntil = 0;
        VentVolume = 0;
        LaserVolume = 0;
        PreviousPawn = Pawn;
        bWasGrounded = false;
        NextStepTime = 0;
        StepDistance = 0;
        PreviousStepLocation = Pawn ? Pawn->GetActorLocation() : FVector::ZeroVector;
    }

    bCrabWasPouncing = IsCrab(Pawn) && ReadFlag(*Pawn, TEXT("IsPouching")).Get(false);
    ACharacter* Character = Cast<ACharacter>(Pawn);
    const bool bInVent = Character && IsCrab(Character) && IsInsideVent(*Character);
    if (bInVent) VentAudibleUntil = Now + 0.50;
    const bool bVentAudible = IsCrab(Pawn) && Now < VentAudibleUntil;
    const bool bLaserActive = bGuard && HasActiveLaser(*Pawn);
    UpdateFadingLoop(LaserLoop, TEXT("Laser_Gun_JEW"), Pawn, bLaserActive, LaserVolume, DeltaSeconds, 0.035f, 0.025f);
    UpdateAmbience(&Controller, Pawn, Listener, bScientist, bVentAudible, DeltaSeconds);
    if (Character) UpdateFootsteps(*Character, bScientist, bGuard, bVentAudible, Now);
    if (Pawn && Controller.WasInputKeyJustPressed(EKeys::E)) OnInteracted(Controller, *Pawn);
}

void UCrabLifeAudioSubsystem::OnInteracted(APlayerController& Controller, APawn& Pawn)
{
    if (!IsScientist(&Pawn)) return;

    FVector Eye;
    FRotator View;
    Controller.GetPlayerViewPoint(Eye, View);
    const FVector Look = View.Vector();
    AActor* Closest = nullptr;
    double BestDistance = TNumericLimits<double>::Max();

    for (const auto& Weak : Panels)
    {
        AActor* Panel = Weak.Get();
        if (!Panel) continue;
        const FVector Difference = Panel->GetActorLocation() - Eye;
        if (FVector::DotProduct(Look, Difference.GetSafeNormal()) < 0.15) continue;
        TInlineComponentArray<USphereComponent*> Spheres(Panel);
        for (const USphereComponent* Sphere : Spheres)
        {
            if (Sphere->GetFName() == TEXT("InsideSphere") && Sphere->IsOverlappingActor(&Pawn) &&
                Difference.SizeSquared() < BestDistance)
            {
                BestDistance = Difference.SizeSquared();
                Closest = Panel;
            }
        }
    }
    if (Closest) PlayOneShot(TEXT("Button_Using_Sound"), Closest->GetActorLocation());
}

bool UCrabLifeAudioSubsystem::IsInsideVent(const ACharacter& Character) const
{
    const FVector Point = Character.GetActorLocation();
    for (const auto& Weak : Vents)
    {
        const UStaticMeshComponent* Vent = Weak.Get();
        if (!Vent || !Vent->Bounds.GetBox().ExpandBy(9.0).IsInsideOrOn(Point)) continue;
        FVector Min;
        FVector Max;
        Vent->GetLocalBounds(Min, Max);
        const FTransform& Transform = Vent->GetComponentTransform();
        const FVector InVent = Transform.InverseTransformPosition(Point);
        const FVector Margin = FVector(7.0) / Transform.GetScale3D().GetAbs().ComponentMax(FVector(0.01));
        if (!FBox(Min - Margin, Max + Margin).IsInsideOrOn(InVent)) continue;
        if (Vent->GetStaticMesh()->GetFName() == TEXT("SM_HL1_Duct_Kenar"))
        {
            // This elbow occupies an annular quarter around its local bend center.
            const double BendRadius = FVector2D(InVent.X, InVent.Y + 65.0).Size();
            if (BendRadius < 27.0 || BendRadius > 103.0) continue;
        }
        return true;
    }
    return false;
}

void UCrabLifeAudioSubsystem::UpdateAmbience(AController* Controller, APawn* Pawn, FVector Listener,
    bool bScientist, bool bInVent, float DeltaSeconds)
{
    if (!bPlacedBackground) SetLoop(BackgroundLoop, TEXT("General_Background_Sound"), Controller);
    UpdateFadingLoop(VentLoop, TEXT("Vent_Background_Noise"), Pawn, bInVent, VentVolume, DeltaSeconds, 0.23f, 0.22f);
    SetLoop(PossessionLoop, TEXT("While_Possesed"), bScientist ? Pawn : nullptr);

    const FVector* Origin = Pawn ? &Listener : nullptr;
    UpdateProximitySound(Lamps, TEXT("Lamp"), Origin, 450.0, DeltaSeconds);
    UpdateProximitySound(Computers, TEXT("Computer_Hum"), Origin, 450.0, DeltaSeconds);
    UpdateProximitySound(Doners, TEXT("Kutsal_Doner"), Origin, 500.0, DeltaSeconds);
    UpdateProximitySound(Drums, TEXT("Barrel_Near_Sound"), Origin, 450.0, DeltaSeconds, true);
}

void UCrabLifeAudioSubsystem::UpdateProximitySound(TArray<FAmbientSource>& Sources, FName EventName,
    const FVector* Listener, double Radius, float DeltaSeconds, bool bDrums)
{
    Sources.RemoveAllSwap([](FAmbientSource& Source)
    {
        if (Source.Mesh.IsValid()) return false;
        EndSound(Source.Playback);
        return true;
    }, EAllowShrinking::No);

    for (FAmbientSource& Source : Sources)
    {
        UStaticMeshComponent& Mesh = *Source.Mesh.Get();
        const FVector Center = Mesh.Bounds.Origin;
        const float Target = Listener && Mesh.IsVisible()
            ? NearGain(FVector::Distance(*Listener, Center), Radius) : 0.0f;
        if (Target > 0.001f && !Source.Playback.IsValid())
        {
            Source.Volume = 0;
            const FVector Relative = Mesh.GetComponentTransform().InverseTransformPosition(Center);
            Source.Playback = BeginAttached(EventName, Mesh, Source.Volume, Relative, bDrums);
        }
        if (UFMODAudioComponent* Playback = Source.Playback.Get())
        {
            Source.Volume = FadeVolume(Source.Volume, Target, DeltaSeconds);
            if (Target <= 0.001f && Source.Volume <= 0.001f)
            {
                EndSound(Source.Playback);
            }
            else
            {
                SetFadingGain(*Playback, Source.Volume);
            }
        }
    }
}

void UCrabLifeAudioSubsystem::UpdateFadingLoop(TWeakObjectPtr<UFMODAudioComponent>& Handle, FName EventName,
    AActor* Owner, bool bActive, float& Volume, float DeltaSeconds, float AttackSeconds, float ReleaseSeconds)
{
    if (bActive && Owner && !Handle.IsValid())
    {
        Volume = 0;
        Handle = BeginAttached(EventName, *Owner, Volume);
    }
    if (UFMODAudioComponent* Playback = Handle.Get())
    {
        Volume = FadeVolume(Volume, bActive ? 1.0f : 0.0f, DeltaSeconds, bActive ? AttackSeconds : ReleaseSeconds);
        if (!bActive && Volume <= 0.001f)
        {
            EndSound(Handle, true);
        }
        else
        {
            SetFadingGain(*Playback, Volume);
        }
    }
}

void UCrabLifeAudioSubsystem::OnDonerCollected(AActor* Pickup)
{
    const UWorld* World = GetWorld();
    const APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
    const APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
    if (Pickup && Pawn && !World->bIsTearingDown && FVector::DistSquared(Pickup->GetActorLocation(), Pawn->GetActorLocation()) <= FMath::Square(230.0))
    {
        PlayOneShot(TEXT("Yippie"), Pickup->GetActorLocation());
    }
}

void UCrabLifeAudioSubsystem::OnScientistControllerChanged(APawn* Pawn, AController* OldController, AController* NewController)
{
    if (!Cast<APlayerController>(NewController)) return;
    for (FScientist& State : Scientists)
    {
        if (State.Actor.Get() != Pawn) continue;
        State.bHasBeenPossessed = true;
        EndSound(State.Voice, true);
        return;
    }
}

void UCrabLifeAudioSubsystem::UpdateScientists(APawn* Pawn, FVector Listener, double Now, float DeltaSeconds)
{
    for (FScientist& State : Scientists)
    {
        ACharacter* Scientist = State.Actor.Get();
        if (!Scientist || State.bHasBeenPossessed) continue;
        const bool bCanTalk = Pawn && Scientist != Pawn && !Scientist->IsPlayerControlled() &&
            !Scientist->IsHidden() && Scientist->GetVelocity().SizeSquared2D() < FMath::Square(24.0);
        const float Target = bCanTalk ? NearGain(FVector::Distance(Listener, Scientist->GetActorLocation()), 1350.0, 105.0) : 0.0f;
        if (Target > 0.001f && !State.Voice.IsValid() && Now >= State.NextVoice)
        {
            State.Volume = 0;
            State.Voice = BeginAttached(TEXT("Scientist_Idle"), *Scientist, State.Volume);
        }
        if (UFMODAudioComponent* Voice = State.Voice.Get())
        {
            State.Volume = FadeVolume(State.Volume, Target, DeltaSeconds);
            if (Target <= 0.001f && State.Volume <= 0.001f)
            {
                EndSound(State.Voice);
                State.NextVoice = Now + FMath::FRandRange(1.2f, 2.8f);
            }
            else
            {
                SetFadingGain(*Voice, State.Volume);
            }
        }
    }
}

void UCrabLifeAudioSubsystem::UpdateFootsteps(ACharacter& Character, bool bScientist, bool bGuard, bool bInVent, double Now)
{
    const UCharacterMovementComponent* Move = Character.GetCharacterMovement();
    if (!Move) return;
    const FVector Location = Character.GetActorLocation();
    const FVector Velocity = Character.GetVelocity();
    const bool bGrounded = Move->IsMovingOnGround();
    const bool bMoving = Velocity.SizeSquared2D() >= FMath::Square(18.0);
    const bool bCrab = IsCrab(&Character);
    if (bScientist && bWasGrounded && !bGrounded && Velocity.Z > 40.0)
    {
        PlayOneShot(TEXT("Scientist_Jump"), Location);
    }
    bWasGrounded = bGrounded;

    const double Distance = FVector::Dist2D(Location, PreviousStepLocation);
    PreviousStepLocation = Location;
    if ((!bScientist && !bGuard && !bCrab) || !bGrounded || !bMoving || (bCrab && bCrabWasPouncing) || Distance > 150.0)
    {
        StepDistance = 0;
        return;
    }

    StepDistance += Distance;
    const float Stride = bInVent ? 51.0f : bCrab ? 74.0f : 117.5f;
    if (StepDistance < Stride || Now < NextStepTime) return;
    const float Volume = FMath::FRandRange(0.79f, 1.15f);
    const float Pitch = FMath::FRandRange(bCrab ? 0.85f : 0.89f, bCrab ? 1.15f : 1.11f);
    if (bInVent)
    {
        PlayOneShot(TEXT("Vent_walking"), Location, Volume, Pitch);
    }
    else if (bCrab)
    {
        PlayOneShot(TEXT("Headcrab_Footsteps"), Location, Volume, Pitch, DrawFootstep(CrabStepOrder, LastCrabStep));
    }
    else
    {
        PlayOneShot(TEXT("Human_Footsteps"), Location, Volume, Pitch, DrawFootstep(HumanStepOrder, LastHumanStep));
    }
    NextStepTime = Now + (bInVent ? 0.16 : bCrab ? 0.15 : 0.25);
    StepDistance = 0;
}

void UCrabLifeAudioSubsystem::OnCrabHit(AActor* SelfActor, AActor* OtherActor, FVector NormalImpulse, const FHitResult& Hit)
{
    if (!SelfActor || !Hit.bBlockingHit || FMath::Abs(Hit.ImpactNormal.Z) > 0.42 ||
        Cast<APawn>(OtherActor) || (!bCrabWasPouncing && !ReadFlag(*SelfActor, TEXT("IsPouching")).Get(false)))
    {
        return;
    }
    const double Now = GetWorld()->GetTimeSeconds();
    if (Now - LastWallHit < 0.3) return;
    LastWallHit = Now;
    PlayOneShot(TEXT("Wall_Hit"), Hit.ImpactPoint);
}

UFMODEvent* UCrabLifeAudioSubsystem::FindEvent(FName Name)
{
    if (const TObjectPtr<UFMODEvent>* Existing = Events.Find(Name)) return Existing->Get();
    const FString NameString = Name.ToString();
    const FString Path = FString::Printf(TEXT("/Game/FMOD/Events/%s.%s"), *NameString, *NameString);
    UFMODEvent* Event = LoadObject<UFMODEvent>(nullptr, *Path);
    if (Event) Events.Add(Name, Event);
    return Event;
}

void UCrabLifeAudioSubsystem::PlayOneShot(FName Name, FVector Location, float Volume, float Pitch, int32 StepVariant)
{
    UFMODEvent* Event = FindEvent(Name);
    if (!Event) return;
    const bool bPlayerFootstep = StepVariant != INDEX_NONE || Name == TEXT("Vent_walking");
    if (const APlayerController* Controller = GetWorld()->GetFirstPlayerController(); Controller && !bPlayerFootstep)
    {
        FVector Listener;
        FRotator Rotation;
        Controller->GetPlayerViewPoint(Listener, Rotation);
        Volume *= NearGain(FVector::Distance(Listener, Location), 1050.0, 140.0);
    }
    if (Volume <= 0.001f) return;
    FFMODEventInstance Instance = UFMODBlueprintStatics::PlayEventAtLocation(GetWorld(), Event, FTransform(Location), false);
    if (!UFMODBlueprintStatics::EventInstanceIsValid(Instance)) return;
    UFMODBlueprintStatics::EventInstanceSetVolume(Instance, Volume);
    UFMODBlueprintStatics::EventInstanceSetPitch(Instance, Pitch);
    if (StepVariant != INDEX_NONE)
    {
        UFMODBlueprintStatics::EventInstanceSetParameter(Instance, TEXT("StepVariant"), StepVariant);
    }
    UFMODBlueprintStatics::EventInstancePlay(Instance);
    UFMODBlueprintStatics::EventInstanceRelease(Instance);
    UE_LOG(LogCrabLifeAudio, Verbose, TEXT("Cue %s (variant %d, gain %.3f, pitch %.3f)"), *Name.ToString(), StepVariant, Volume, Pitch);
}

UFMODAudioComponent* UCrabLifeAudioSubsystem::BeginAttached(FName Name, AActor& Actor, float Volume)
{
    USceneComponent* Root = Actor.GetRootComponent();
    return Root ? BeginAttached(Name, *Root, Volume) : nullptr;
}

UFMODAudioComponent* UCrabLifeAudioSubsystem::BeginAttached(FName Name, USceneComponent& Parent, float Volume,
    FVector RelativeLocation, bool bDrum)
{
    UFMODEvent* Event = FindEvent(Name);
    if (!Event) return nullptr;
    UFMODAudioComponent* Component = UFMODBlueprintStatics::PlayEventAttached(
        Event, &Parent, NAME_None, RelativeLocation, EAttachLocation::KeepRelativeOffset, true, false, false);
    if (Component)
    {
        if (Volume < 1.0f) SetFadingGain(*Component, Volume);
        if (bDrum) Component->SetParameter(TEXT("NearbyDrums"), 1.0f);
        Component->Activate(true);
        UE_LOG(LogCrabLifeAudio, Verbose, TEXT("Attached cue %s to %s"), *Name.ToString(), *Parent.GetPathName());
    }
    return Component;
}

void UCrabLifeAudioSubsystem::SetLoop(TWeakObjectPtr<UFMODAudioComponent>& Handle, FName Name, AActor* Owner)
{
    if (!Owner)
    {
        EndSound(Handle);
    }
    else if (!Handle.IsValid())
    {
        Handle = BeginAttached(Name, *Owner);
    }
}

void UCrabLifeAudioSubsystem::EndSound(TWeakObjectPtr<UFMODAudioComponent>& Handle, bool bImmediate)
{
    if (UFMODAudioComponent* Component = Handle.Get())
    {
        if (bImmediate)
        {
            Component->Stop(EFMODStudioStopMode::IMMEDIATE);
            Component->DestroyComponent();
        }
        else
        {
            Component->bAutoDestroy = true;
            Component->Stop(EFMODStudioStopMode::ALLOWFADEOUT);
        }
    }
    Handle.Reset();
}



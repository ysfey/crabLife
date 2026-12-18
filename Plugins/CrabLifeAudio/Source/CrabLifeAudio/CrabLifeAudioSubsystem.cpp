#include "CrabLifeAudioSubsystem.h"

#include "Components/BoxComponent.h"
#include "Components/CapsuleComponent.h"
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
        MovementSounds.Num(), Plates.Num(), Scientists.Num(), Vents.Num(), Drums.Num(), Lamps.Sources.Num(), Computers.Sources.Num(), Doners.Sources.Num());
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
    EndSound(CrabStepsLoop, true);
    EndSound(PossessionLoop, true);
    EndSound(BackgroundLoop, true);
    EndSound(Lamps.Playback, true);
    EndSound(Computers.Playback, true);
    EndSound(Doners.Playback, true);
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

    TInlineComponentArray<UStaticMeshComponent*> Meshes(&Actor);
    for (UStaticMeshComponent* Component : Meshes)
    {
        const UStaticMesh* Mesh = Component->GetStaticMesh();
        if (!Mesh) continue;
        if (Mesh->GetFName() == TEXT("SM_RetroLab_ChemicalDrum"))
        {
            Drums.Add(Component);
        }
        else if (Mesh->GetFName() == TEXT("SM_RetroLab_FluorescentGrateLight") ||
                 Mesh->GetFName() == TEXT("SM_RetroLab_FluorescentGrateLight6"))
        {
            Lamps.Sources.Add(Component);
        }
        else if (Mesh->GetFName() == TEXT("SM_RetroLab_MainframeMonitorWall") ||
                 Mesh->GetFName() == TEXT("SM_RetroLab_LargeControlConsole"))
        {
            Computers.Sources.Add(Component);
        }
        else if (Mesh->GetFName() == TEXT("SM_Doner"))
        {
            Doners.Sources.Add(Component);
        }
        else if (Mesh->GetName().StartsWith(TEXT("SM_HL1_Duct_Duz")) ||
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
    UpdateMovementSounds();

    if (Controller) UpdatePlayer(*Controller, Pawn, Now);
    if (Now >= NextVoiceCheck)
    {
        NextVoiceCheck = Now + 0.15;
        UpdateScientists(Pawn, Now);
    }
}

void UCrabLifeAudioSubsystem::UpdateMovementSounds()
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
                    Movement.Playback = BeginAttached(TEXT("Platform"), *Owner);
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

void UCrabLifeAudioSubsystem::UpdatePlayer(APlayerController& Controller, APawn* Pawn, double Now)
{
    APawn* Previous = PreviousPawn.Get();
    const bool bScientist = IsScientist(Pawn);
    if (Pawn != Previous)
    {
        if (Previous) Previous->OnActorHit.RemoveDynamic(this, &UCrabLifeAudioSubsystem::OnCrabHit);
        if (IsCrab(Pawn)) Pawn->OnActorHit.AddUniqueDynamic(this, &UCrabLifeAudioSubsystem::OnCrabHit);
        if (bScientist && IsCrab(Previous)) PlayOneShot(TEXT("Headcrab_Possesing_Sound"), Pawn->GetActorLocation());
        EndSound(PossessionLoop);
        EndSound(VentLoop);
        EndSound(CrabStepsLoop);
        PreviousPawn = Pawn;
        bWasGrounded = false;
        NextStep = 0;
        StepDistance = 0;
        PreviousStepLocation = Pawn ? Pawn->GetActorLocation() : FVector::ZeroVector;
    }

    bCrabWasPouncing = IsCrab(Pawn) && ReadFlag(*Pawn, TEXT("IsPouching")).Get(false);
    ACharacter* Character = Cast<ACharacter>(Pawn);
    const bool bInVent = Character && IsCrab(Character) && IsInsideVent(*Character);
    UpdateAmbience(&Controller, Pawn, bScientist, bInVent, Now);
    if (Character) UpdateFootsteps(*Character, bScientist, bInVent, Now);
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
        if (!Vent || !Vent->Bounds.GetBox().ExpandBy(5.0).IsInsideOrOn(Point)) continue;
        FVector Min;
        FVector Max;
        Vent->GetLocalBounds(Min, Max);
        const FVector InVent = Vent->GetComponentTransform().InverseTransformPosition(Point);
        if (FBox(Min, Max).IsInsideOrOn(InVent)) return true;
    }
    return false;
}

int32 UCrabLifeAudioSubsystem::CountNearbyDrums(FVector Point) const
{
    int32 Count = 0;
    for (const auto& Weak : Drums)
    {
        const UStaticMeshComponent* Drum = Weak.Get();
        if (Drum && FVector::DistSquared(Point, Drum->GetComponentLocation()) < FMath::Square(450.0) &&
            ++Count == 3)
        {
            break;
        }
    }
    return Count;
}

void UCrabLifeAudioSubsystem::UpdateAmbience(AController* Controller, APawn* Pawn, bool bScientist, bool bInVent, double Now)
{
    if (!bPlacedBackground) SetLoop(BackgroundLoop, TEXT("General_Background_Sound"), Controller);
    SetLoop(VentLoop, TEXT("Vent_Background_Noise"), bInVent ? Pawn : nullptr);
    SetLoop(PossessionLoop, TEXT("While_Possesed"), bScientist ? Pawn : nullptr);
    if (!Pawn)
    {
        EndSound(Lamps.Playback);
        Lamps.ActiveSource.Reset();
        EndSound(Computers.Playback);
        Computers.ActiveSource.Reset();
        EndSound(Doners.Playback);
        Doners.ActiveSource.Reset();
        return;
    }
    if (Now < NextAmbienceCheck) return;

    NextAmbienceCheck = Now + 0.12;
    const FVector Location = Pawn->GetActorLocation();
    UpdateProximitySound(Lamps, TEXT("Lamp"), Location);
    UpdateProximitySound(Computers, TEXT("Computer_Hum"), Location);
    UpdateProximitySound(Doners, TEXT("Kutsal_Doner"), Location, 500.0);

    const int32 Nearby = CountNearbyDrums(Location);
    if (Nearby == 0 || Now < NextDrumTime) return;

    if (UFMODEvent* Event = FindEvent(TEXT("Barrel_Near_Sound")))
    {
        FFMODEventInstance Instance = UFMODBlueprintStatics::PlayEventAtLocation(Pawn, Event, Pawn->GetActorTransform(), false);
        if (UFMODBlueprintStatics::EventInstanceIsValid(Instance))
        {
            UFMODBlueprintStatics::EventInstanceSetParameter(Instance, TEXT("NearbyDrums"), Nearby);
            UFMODBlueprintStatics::EventInstancePlay(Instance);
            UFMODBlueprintStatics::EventInstanceRelease(Instance);
            UE_LOG(LogCrabLifeAudio, Verbose, TEXT("Barrel_Near_Sound with %d nearby drums"), Nearby);
        }
    }
    NextDrumTime = Now + FMath::FRandRange(0.46f, 0.81f);
}

void UCrabLifeAudioSubsystem::UpdateProximitySound(FProximitySound& Sound, FName EventName, FVector Location, double Radius)
{
    UStaticMeshComponent* Nearest = nullptr;
    double NearestDistanceSquared = FMath::Square(Radius);
    for (const auto& Weak : Sound.Sources)
    {
        UStaticMeshComponent* Component = Weak.Get();
        if (!Component) continue;
        const double DistanceSquared = FVector::DistSquared(Location, Component->Bounds.Origin);
        if (DistanceSquared < NearestDistanceSquared)
        {
            NearestDistanceSquared = DistanceSquared;
            Nearest = Component;
        }
    }
    if (Sound.ActiveSource.Get() != Nearest || !Nearest)
    {
        EndSound(Sound.Playback);
        Sound.ActiveSource = Nearest;
    }
    if (Nearest && !Sound.Playback.IsValid())
    {
        Sound.Playback = BeginAttached(EventName, *Nearest);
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

void UCrabLifeAudioSubsystem::UpdateScientists(APawn* Pawn, double Now)
{
    for (FScientist& State : Scientists)
    {
        ACharacter* Scientist = State.Actor.Get();
        if (!Scientist || State.bHasBeenPossessed) continue;
        const bool bCanTalk = Pawn && Scientist != Pawn && !Scientist->IsPlayerControlled() &&
            !Scientist->IsHidden() && Scientist->GetVelocity().SizeSquared2D() < FMath::Square(24.0) &&
            FVector::DistSquared(Scientist->GetActorLocation(), Pawn->GetActorLocation()) < FMath::Square(1350.0);
        if (!bCanTalk)
        {
            if (State.Voice.IsValid()) State.NextVoice = Now + FMath::FRandRange(1.2f, 2.8f);
            EndSound(State.Voice, Scientist == Pawn);
        }
        else if (!State.Voice.IsValid() && Now >= State.NextVoice)
        {
            State.Voice = BeginAttached(TEXT("Scientist_Idle"), *Scientist);
        }
    }
}

void UCrabLifeAudioSubsystem::UpdateFootsteps(ACharacter& Character, bool bScientist, bool bInVent, double Now)
{
    const UCharacterMovementComponent* Move = Character.GetCharacterMovement();
    if (!Move) return;
    const FVector Location = Character.GetActorLocation();
    const FVector Velocity = Character.GetVelocity();
    const bool bGrounded = Move->IsMovingOnGround();
    const bool bMoving = Velocity.SizeSquared2D() >= FMath::Square(18.0);
    const bool bCrabWalking = IsCrab(&Character) && bGrounded && bMoving && !bInVent && !bCrabWasPouncing;
    SetLoop(CrabStepsLoop, TEXT("Crab_Steps"), bCrabWalking ? &Character : nullptr);
    if (bScientist && bWasGrounded && !bGrounded && Velocity.Z > 40.0)
    {
        PlayOneShot(TEXT("Scientist_Jump"), Location);
    }
    bWasGrounded = bGrounded;

    const double Distance = FVector::Dist2D(Location, PreviousStepLocation);
    PreviousStepLocation = Location;
    if ((!bScientist && !bInVent) || !bGrounded || !bMoving || Distance > 150.0)
    {
        StepDistance = 0;
        return;
    }

    StepDistance += Distance;
    if (StepDistance < (bInVent ? 51.0f : 117.5f) || Now < NextStepTime) return;

    static const FName Steps[]{TEXT("Steps1"), TEXT("Steps2"), TEXT("Steps3")};
    PlayOneShot(bInVent ? FName(TEXT("Vent_walking")) : Steps[NextStep], Location);
    if (!bInVent) NextStep = (NextStep + 1) % UE_ARRAY_COUNT(Steps);
    NextStepTime = Now + (bInVent ? 0.16 : 0.25);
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

void UCrabLifeAudioSubsystem::PlayOneShot(FName Name, FVector Location)
{
    if (UFMODEvent* Event = FindEvent(Name))
    {
        UFMODBlueprintStatics::PlayEventAtLocation(GetWorld(), Event, FTransform(Location), true);
        UE_LOG(LogCrabLifeAudio, Verbose, TEXT("Cue %s"), *Name.ToString());
    }
}

UFMODAudioComponent* UCrabLifeAudioSubsystem::BeginAttached(FName Name, AActor& Actor)
{
    USceneComponent* Root = Actor.GetRootComponent();
    return Root ? BeginAttached(Name, *Root) : nullptr;
}

UFMODAudioComponent* UCrabLifeAudioSubsystem::BeginAttached(FName Name, USceneComponent& Parent)
{
    UFMODEvent* Event = FindEvent(Name);
    if (!Event) return nullptr;
    UFMODAudioComponent* Component = UFMODBlueprintStatics::PlayEventAttached(
        Event, &Parent, NAME_None, FVector::ZeroVector, EAttachLocation::KeepRelativeOffset, true, false, false);
    if (Component)
    {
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



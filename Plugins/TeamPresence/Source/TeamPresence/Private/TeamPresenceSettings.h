#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "TeamPresenceSettings.generated.h"

// Shared by the whole team: Project Settings > Plugins > Team Presence.
// Saved to Config/DefaultEditor.ini, so it is committed and everyone talks to the same database.
UCLASS(config = Editor, defaultconfig, meta = (DisplayName = "Team Presence"))
class UTeamPresenceProjectSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UTeamPresenceProjectSettings()
	{
		CategoryName = TEXT("Plugins");
	}

	virtual FName GetContainerName() const override { return TEXT("Project"); }

	UPROPERTY(config, EditAnywhere, Category = "Firebase",
		meta = (DisplayName = "Realtime Database URL",
			ToolTip = "Firebase > Realtime Database sayfasinin ustundeki adres. Ornek: https://crabgame-1234-default-rtdb.europe-west1.firebasedatabase.app"))
	FString DatabaseUrl;

	UPROPERTY(config, EditAnywhere, Category = "Firebase",
		meta = (DisplayName = "Web API Key",
			ToolTip = "Firebase > Project settings > General > Web API Key. Doluysa anonim giris yapilir. Bos birakilirsa veritabani kurallari herkese acik olmak zorunda."))
	FString WebApiKey;

	// Lets several projects share one Firebase database without seeing each other.
	UPROPERTY(config, EditAnywhere, Category = "Firebase",
		meta = (DisplayName = "Project Id",
			ToolTip = "Bu projeyi veritabaninda ayiran ad. Bos birakilirsa .uproject adi kullanilir. Ayni ekip icin herkeste ayni olmali."))
	FString ProjectId;

	// How often this editor says "I'm still here".
	UPROPERTY(config, EditAnywhere, Category = "Timing", meta = (ClampMin = "15", ClampMax = "600", Units = "s"))
	int32 HeartbeatSeconds = 60;

	// How often the list of other people is downloaded.
	UPROPERTY(config, EditAnywhere, Category = "Timing", meta = (ClampMin = "10", ClampMax = "600", Units = "s"))
	int32 RefreshSeconds = 30;

	// Someone whose last heartbeat is older than this is treated as gone (crash, lost connection).
	UPROPERTY(config, EditAnywhere, Category = "Timing", meta = (ClampMin = "60", ClampMax = "3600", Units = "s"))
	int32 OfflineAfterSeconds = 180;
};

// Per user: Editor Preferences > Plugins > Team Presence.
// Stored in Saved/Config (EditorPerProjectUserSettings), never committed.
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "Team Presence"))
class UTeamPresenceUserSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UTeamPresenceUserSettings()
	{
		CategoryName = TEXT("Plugins");
	}

	virtual FName GetContainerName() const override { return TEXT("Editor"); }

	// Takes effect immediately; turning it off removes you from the list.
	UPROPERTY(config, EditAnywhere, Category = "Team Presence",
		meta = (DisplayName = "Aktif", ToolTip = "Kapaliysa kimseye gorunmezsin ve listeyi de goremezsin."))
	bool bEnabled = true;

	UPROPERTY(config, EditAnywhere, Category = "Team Presence",
		meta = (DisplayName = "Gorunen ad", ToolTip = "Bos birakilirsa Windows kullanici adin kullanilir."))
	FString DisplayName;

	UPROPERTY(config, EditAnywhere, Category = "Team Presence",
		meta = (DisplayName = "Ayni level/asset uyarisi", ToolTip = "Baska biri senin actigin level'i ya da asset'i acmissa bildirim goster."))
	bool bWarnOnSharedAsset = true;

	// Firebase anonymous sign-in refresh token, so each editor start reuses the same account.
	UPROPERTY(config)
	FString SavedRefreshToken;
};

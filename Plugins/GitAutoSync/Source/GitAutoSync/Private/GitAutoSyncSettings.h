#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "GitAutoSyncSettings.generated.h"

// Per-user switches, shown under Editor Preferences > Plugins > Git Auto Sync.
// Stored in Saved/Config (EditorPerProjectUserSettings), so each person decides for themselves
// and the choice is never committed.
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "Git Auto Sync"))
class UGitAutoSyncSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UGitAutoSyncSettings()
	{
		CategoryName = TEXT("Plugins");
	}

	virtual FName GetContainerName() const override { return TEXT("Editor"); }

	// Takes effect the next time the editor opens.
	UPROPERTY(config, EditAnywhere, Category = "Git Auto Sync",
		meta = (DisplayName = "Editor acilirken pull sor", ToolTip = "Kapaliysa editor acilirken GitHub kontrol edilmez, pull sorulmaz."))
	bool bAskPullOnStartup = true;

	// Takes effect immediately.
	UPROPERTY(config, EditAnywhere, Category = "Git Auto Sync",
		meta = (DisplayName = "Editor kapanirken commit ve push sor", ToolTip = "Kapaliysa editor kapanirken commit/push sorulmaz; degisiklikler sadece bu bilgisayarda kalir."))
	bool bAskPushOnClose = true;
};

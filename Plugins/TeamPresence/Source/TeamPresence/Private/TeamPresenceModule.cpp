// Team Presence
// Shows who has this project open in Unreal right now, through a Firebase Realtime Database.
// - Every HeartbeatSeconds: PUT /presence/<key>.json  {name, machine, startedAt, lastSeen, level, assets}
// - Every RefreshSeconds:   GET /presence.json; entries older than OfflineAfterSeconds are hidden,
//                           entries older than a day are deleted (left behind by crashes).
// - Editor closes:          DELETE /presence/<key>.json
// - Heartbeat also lists "modified" packages: unsaved, or saved this session (likely not pushed yet).
// - A notification when someone modified a file you have open/modified, or has open a file you modified
//   (once per person, file and kind). Both merely having it open is not warned about.
// Toolbar: "Aktif: N" button in the level editor toolbar; its menu lists everyone.
// Content Browser: a badge on assets other people have open (blue eye) or modified (red).
// Auth: Firebase anonymous sign-in when a Web API Key is set; the refresh token stays in the user's Saved config.

#include "TeamPresenceSettings.h"
#include "Modules/ModuleManager.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Containers/Ticker.h"
#include "HAL/PlatformProcess.h"
#include "HttpModule.h"
#include "HttpManager.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenus.h"
#include "Styling/AppStyle.h"
#include "ISettingsModule.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Text/STextBlock.h"
#include "ContentBrowserModule.h"
#include "AssetRegistry/AssetData.h"
#include "FileHelpers.h"
#include "UObject/Package.h"
#include "UObject/ObjectSaveContext.h"

#define LOCTEXT_NAMESPACE "TeamPresence"

DEFINE_LOG_CATEGORY_STATIC(LogTeamPresence, Log, All);

namespace TeamPresence
{
	struct FEntry
	{
		FString Key;
		FString Name;
		FString Machine;
		FString Level;
		TArray<FString> Assets;
		TArray<FString> Modified; // unsaved, or saved this session (so most likely not pushed yet)
		int64 StartedAt = 0;
		int64 LastSeen = 0;
	};

	static int64 NowUnix()
	{
		return FDateTime::UtcNow().ToUnixTimestamp();
	}

	// Firebase keys may not contain . $ # [ ] / or control characters.
	static FString SanitizeKey(const FString& In)
	{
		FString Out;
		for (const TCHAR C : In)
		{
			const bool bBad = C < 32 || C == 127 || C == TEXT('.') || C == TEXT('$') || C == TEXT('#')
				|| C == TEXT('[') || C == TEXT(']') || C == TEXT('/');
			Out.AppendChar(bBad ? TEXT('_') : C);
		}
		return Out.IsEmpty() ? FString(TEXT("unknown")) : Out;
	}

	static FString ShortName(const FString& PackagePath)
	{
		return PackagePath.IsEmpty() ? FString(TEXT("-")) : FPackageName::GetShortName(PackagePath);
	}

	static FString ToJson(const TSharedRef<FJsonObject>& Object)
	{
		FString Out;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Object, Writer);
		return Out;
	}

	static TSharedPtr<FJsonObject> ParseObject(const FString& Text)
	{
		TSharedPtr<FJsonObject> Object;
		const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
		if (!FJsonSerializer::Deserialize(Reader, Object))
		{
			return nullptr;
		}
		return Object;
	}

	static FText Minutes(int64 Seconds)
	{
		return FText::AsNumber(FMath::Max<int64>(0, Seconds) / 60);
	}

	// Who else has a package open / modified; drives the Content Browser badge.
	struct FBadge
	{
		TArray<FString> Editors; // modified it
		TArray<FString> Viewers; // only have it open
	};
}

class FTeamPresenceModule : public IModuleInterface
{
	using FHttpRequestRef = TSharedRef<IHttpRequest, ESPMode::ThreadSafe>;

public:
	virtual void StartupModule() override
	{
		if (!GIsEditor || IsRunningCommandlet() || FApp::IsUnattended())
		{
			return;
		}

		Alive = MakeShared<bool>(true);
		StartedAt = TeamPresence::NowUnix();

		TickHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FTeamPresenceModule::Tick), 1.0f);

		UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FTeamPresenceModule::RegisterMenus));

		// OnEnginePreExit runs before core modules (HTTP included) shut down.
		PreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FTeamPresenceModule::GoOfflineBlocking);
		MapOpenedHandle = FEditorDelegates::OnMapOpened.AddRaw(this, &FTeamPresenceModule::OnMapOpened);

		if (GEditor)
		{
			if (UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
			{
				AssetOpenedHandle = AssetEditors->OnAssetOpenedInEditor().AddRaw(this, &FTeamPresenceModule::OnAssetOpened);
			}
		}

		PackageSavedHandle = UPackage::PackageSavedWithContextEvent.AddRaw(this, &FTeamPresenceModule::OnPackageSaved);
		PackageDirtyHandle = UPackage::PackageMarkedDirtyEvent.AddRaw(this, &FTeamPresenceModule::OnPackageMarkedDirty);

		FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
		BadgeHandle = ContentBrowser.AddAssetViewExtraStateGenerator(FAssetViewExtraStateGenerator(
			FOnGenerateAssetViewExtraStateIndicators::CreateRaw(this, &FTeamPresenceModule::MakeBadgeIcon),
			FOnGenerateAssetViewExtraStateIndicators::CreateRaw(this, &FTeamPresenceModule::MakeBadgeTooltip)));
	}

	virtual void ShutdownModule() override
	{
		// Pending HTTP callbacks check this and do nothing once the module is gone.
		Alive.Reset();

		if (TickHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
			TickHandle.Reset();
		}

		FCoreDelegates::OnEnginePreExit.Remove(PreExitHandle);
		FEditorDelegates::OnMapOpened.Remove(MapOpenedHandle);
		UPackage::PackageSavedWithContextEvent.Remove(PackageSavedHandle);
		UPackage::PackageMarkedDirtyEvent.Remove(PackageDirtyHandle);

		if (BadgeHandle.IsValid())
		{
			if (FContentBrowserModule* ContentBrowser = FModuleManager::GetModulePtr<FContentBrowserModule>(TEXT("ContentBrowser")))
			{
				ContentBrowser->RemoveAssetViewExtraStateGenerator(BadgeHandle);
			}
			BadgeHandle.Reset();
		}

		if (GEditor && UObjectInitialized())
		{
			if (UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
			{
				AssetEditors->OnAssetOpenedInEditor().Remove(AssetOpenedHandle);
			}
		}

		if (UObjectInitialized() && UToolMenus::TryGet())
		{
			UToolMenus::UnRegisterStartupCallback(this);
			UToolMenus::UnregisterOwner(this);
		}
	}

private:
	TSharedPtr<bool> Alive;
	FTSTicker::FDelegateHandle TickHandle;
	FDelegateHandle PreExitHandle;
	FDelegateHandle MapOpenedHandle;
	FDelegateHandle AssetOpenedHandle;
	FDelegateHandle PackageSavedHandle;
	FDelegateHandle PackageDirtyHandle;
	FDelegateHandle BadgeHandle;

	int64 StartedAt = 0;
	TSet<FString> SavedThisSession;   // /Game/ packages saved since the editor opened
	TSet<FString> LastSentModified;   // what the last heartbeat reported
	TMap<FString, TeamPresence::FBadge> Badges; // package -> other people on it

	// Firebase auth
	FString IdToken;
	double TokenExpiresAt = 0.0;
	double NextAuthAttempt = 0.0;
	bool bAuthInFlight = false;

	// Scheduling
	double NextHeartbeat = 0.0;
	double NextFetch = 0.0;
	bool bHeartbeatNow = true;
	bool bFetchNow = true;
	bool bHeartbeatInFlight = false;
	bool bFetchInFlight = false;

	// State
	bool bOnline = false;          // our entry exists on the server
	FString LastSentKey;           // key our entry was written under
	FString LastError;
	TArray<TeamPresence::FEntry> Others;
	TSet<FString> WarnedPairs;     // "<otherKey>|<package>" already notified

	// ---------------------------------------------------------------- settings / identity

	static const UTeamPresenceProjectSettings* Project() { return GetDefault<UTeamPresenceProjectSettings>(); }
	static const UTeamPresenceUserSettings* User() { return GetDefault<UTeamPresenceUserSettings>(); }

	static bool IsConfigured() { return !Project()->DatabaseUrl.TrimStartAndEnd().IsEmpty(); }
	static bool UsesAuth() { return !Project()->WebApiKey.TrimStartAndEnd().IsEmpty(); }

	static FString MyName()
	{
		const FString Name = User()->DisplayName.TrimStartAndEnd();
		return Name.IsEmpty() ? FString(FPlatformProcess::UserName()) : Name;
	}

	static FString MyMachine()
	{
		return FPlatformProcess::ComputerName();
	}

	static FString MyKey()
	{
		return TeamPresence::SanitizeKey(MyName() + TEXT("_") + MyMachine());
	}

	static FString CurrentLevel()
	{
		if (!GEditor)
		{
			return FString();
		}
		const UWorld* World = GEditor->GetEditorWorldContext().World();
		if (!World)
		{
			return FString();
		}
		const FString Package = World->GetOutermost()->GetName();
		return Package.StartsWith(TEXT("/Game/")) ? Package : FString();
	}

	static TArray<FString> OpenAssets()
	{
		TArray<FString> Result;
		if (!GEditor)
		{
			return Result;
		}
		if (UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			for (const UObject* Asset : AssetEditors->GetAllEditedAssets())
			{
				if (!Asset || Asset->IsA<UWorld>())
				{
					continue;
				}
				const FString Package = Asset->GetOutermost()->GetName();
				if (Package.StartsWith(TEXT("/Game/")))
				{
					Result.AddUnique(Package);
				}
			}
		}
		Result.Sort();
		return Result;
	}

	TArray<FString> ModifiedAssets() const
	{
		TSet<FString> Packages = SavedThisSession;
		TArray<UPackage*> Dirty;
		FEditorFileUtils::GetDirtyPackages(Dirty);
		for (const UPackage* Package : Dirty)
		{
			const FString Name = Package ? Package->GetName() : FString();
			if (Name.StartsWith(TEXT("/Game/")))
			{
				Packages.Add(Name);
			}
		}
		TArray<FString> Result = Packages.Array();
		Result.Sort();
		return Result;
	}

	// ---------------------------------------------------------------- HTTP helpers

	static FHttpRequestRef MakeRequest(const FString& Verb, const FString& Url, const FString& Body,
		const FString& ContentType = TEXT("application/json"))
	{
		FHttpRequestRef Request = FHttpModule::Get().CreateRequest();
		Request->SetVerb(Verb);
		Request->SetURL(Url);
		Request->SetTimeout(10.f);
		if (!Body.IsEmpty())
		{
			Request->SetHeader(TEXT("Content-Type"), ContentType);
			Request->SetContentAsString(Body);
		}
		return Request;
	}

	FString DbUrl(const FString& Path) const
	{
		FString Base = Project()->DatabaseUrl.TrimStartAndEnd();
		while (Base.EndsWith(TEXT("/")))
		{
			Base.LeftChopInline(1);
		}
		FString Url = Base + Path + TEXT(".json");
		if (!IdToken.IsEmpty())
		{
			Url += TEXT("?auth=") + IdToken;
		}
		return Url;
	}

	// Binds a completion handler that is skipped if the module has shut down meanwhile.
	template <typename FHandler>
	void Send(const FHttpRequestRef& Request, FHandler&& Handler)
	{
		TWeakPtr<bool> WeakAlive = Alive;
		Request->OnProcessRequestComplete().BindLambda(
			[this, WeakAlive, Handler = MoveTemp(Handler)](FHttpRequestPtr, FHttpResponsePtr Response, bool bConnected)
			{
				if (!WeakAlive.IsValid())
				{
					return;
				}
				const int32 Code = (bConnected && Response.IsValid()) ? Response->GetResponseCode() : 0;
				const FString Body = Response.IsValid() ? Response->GetContentAsString() : FString();
				Handler(Code, Body);
			});
		Request->ProcessRequest();
	}

	void SetError(const FString& Error)
	{
		if (LastError != Error)
		{
			UE_LOG(LogTeamPresence, Warning, TEXT("%s"), *Error);
		}
		LastError = Error;
	}

	// Server said the token is bad: drop it so the next tick signs in again.
	void HandleAuthFailure(int32 Code, const FString& Body)
	{
		if (UsesAuth())
		{
			IdToken.Empty();
		}
		SetError(FString::Printf(TEXT("Firebase erisimi reddetti (%d). Veritabani kurallarini ve Web API Key'i kontrol et. %s"),
			Code, *Body.Left(200)));
	}

	// ---------------------------------------------------------------- auth

	// Returns true when requests can be sent (signed in, or no auth configured).
	bool EnsureAuth()
	{
		if (!UsesAuth())
		{
			IdToken.Empty();
			return true;
		}

		const double Now = FPlatformTime::Seconds();
		if (!IdToken.IsEmpty() && Now < TokenExpiresAt - 300.0)
		{
			return true;
		}
		if (bAuthInFlight || Now < NextAuthAttempt)
		{
			return !IdToken.IsEmpty() && Now < TokenExpiresAt;
		}

		const FString ApiKey = Project()->WebApiKey.TrimStartAndEnd();
		const FString SavedRefresh = User()->SavedRefreshToken;
		bAuthInFlight = true;

		if (!SavedRefresh.IsEmpty())
		{
			const FString Body = TEXT("grant_type=refresh_token&refresh_token=") + FGenericPlatformHttp::UrlEncode(SavedRefresh);
			Send(MakeRequest(TEXT("POST"), TEXT("https://securetoken.googleapis.com/v1/token?key=") + ApiKey, Body,
					TEXT("application/x-www-form-urlencoded")),
				[this](int32 Code, const FString& Response)
				{
					bAuthInFlight = false;
					const TSharedPtr<FJsonObject> Json = TeamPresence::ParseObject(Response);
					if (Code == 200 && Json.IsValid())
					{
						StoreToken(Json->GetStringField(TEXT("id_token")), Json->GetStringField(TEXT("refresh_token")),
							Json->GetStringField(TEXT("expires_in")));
						return;
					}
					// Refresh token revoked or from another Firebase project: sign up again next tick.
					SaveRefreshToken(FString());
					NextAuthAttempt = FPlatformTime::Seconds() + 5.0;
					SetError(FString::Printf(TEXT("Firebase token yenilenemedi (%d). %s"), Code, *Response.Left(200)));
				});
		}
		else
		{
			Send(MakeRequest(TEXT("POST"), TEXT("https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=") + ApiKey,
					TEXT("{\"returnSecureToken\":true}")),
				[this](int32 Code, const FString& Response)
				{
					bAuthInFlight = false;
					const TSharedPtr<FJsonObject> Json = TeamPresence::ParseObject(Response);
					if (Code == 200 && Json.IsValid())
					{
						StoreToken(Json->GetStringField(TEXT("idToken")), Json->GetStringField(TEXT("refreshToken")),
							Json->GetStringField(TEXT("expiresIn")));
						return;
					}
					NextAuthAttempt = FPlatformTime::Seconds() + 30.0;
					SetError(FString::Printf(
						TEXT("Firebase'e giris yapilamadi (%d). Authentication > Sign-in method > Anonymous acik mi? %s"),
						Code, *Response.Left(200)));
				});
		}
		return false;
	}

	void StoreToken(const FString& Token, const FString& Refresh, const FString& ExpiresIn)
	{
		IdToken = Token;
		TokenExpiresAt = FPlatformTime::Seconds() + FMath::Max(60, FCString::Atoi(*ExpiresIn));
		if (!Refresh.IsEmpty())
		{
			SaveRefreshToken(Refresh);
		}
		LastError.Empty();
		bHeartbeatNow = true;
		bFetchNow = true;
	}

	static void SaveRefreshToken(const FString& Token)
	{
		UTeamPresenceUserSettings* Settings = GetMutableDefault<UTeamPresenceUserSettings>();
		if (Settings->SavedRefreshToken != Token)
		{
			Settings->SavedRefreshToken = Token;
			Settings->SaveConfig();
		}
	}

	// ---------------------------------------------------------------- main loop

	bool Tick(float)
	{
		if (!User()->bEnabled || !IsConfigured())
		{
			if (bOnline)
			{
				RemoveEntry(LastSentKey);
				bOnline = false;
				LastSentKey.Empty();
			}
			Others.Reset();
			Badges.Reset();
			WarnedPairs.Reset();
			return true;
		}

		// An unquoted URL in an .ini is cut at "//" (read as a comment), leaving just "https:".
		const FString Url = Project()->DatabaseUrl.TrimStartAndEnd();
		if (!Url.StartsWith(TEXT("https://")) || Url.Len() <= 8)
		{
			SetError(FString::Printf(
				TEXT("Database URL bozuk: '%s'. Config/DefaultEditor.ini icinde DatabaseUrl=\"https://...\" seklinde tirnak icinde olmali."),
				*Url));
			return true;
		}

		if (!EnsureAuth())
		{
			return true;
		}

		const double Now = FPlatformTime::Seconds();
		if ((bHeartbeatNow || Now >= NextHeartbeat) && !bHeartbeatInFlight)
		{
			SendHeartbeat();
		}
		if ((bFetchNow || Now >= NextFetch) && !bFetchInFlight)
		{
			FetchOthers();
		}
		return true;
	}

	void SendHeartbeat()
	{
		bHeartbeatNow = false;
		NextHeartbeat = FPlatformTime::Seconds() + Project()->HeartbeatSeconds;

		const FString Key = MyKey();
		if (bOnline && !LastSentKey.IsEmpty() && LastSentKey != Key)
		{
			RemoveEntry(LastSentKey); // display name changed
		}

		const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
		Body->SetStringField(TEXT("name"), MyName());
		Body->SetStringField(TEXT("machine"), MyMachine());
		Body->SetNumberField(TEXT("startedAt"), static_cast<double>(StartedAt));
		Body->SetNumberField(TEXT("lastSeen"), static_cast<double>(TeamPresence::NowUnix()));
		Body->SetStringField(TEXT("level"), CurrentLevel());
		TArray<TSharedPtr<FJsonValue>> Assets;
		for (const FString& Asset : OpenAssets())
		{
			Assets.Add(MakeShared<FJsonValueString>(Asset));
		}
		Body->SetArrayField(TEXT("assets"), Assets);
		TArray<TSharedPtr<FJsonValue>> Modified;
		LastSentModified.Reset();
		for (const FString& Package : ModifiedAssets())
		{
			Modified.Add(MakeShared<FJsonValueString>(Package));
			LastSentModified.Add(Package);
		}
		Body->SetArrayField(TEXT("modified"), Modified);

		bHeartbeatInFlight = true;
		Send(MakeRequest(TEXT("PUT"), DbUrl(TEXT("/presence/") + Key), TeamPresence::ToJson(Body)),
			[this, Key](int32 Code, const FString& Response)
			{
				bHeartbeatInFlight = false;
				if (Code == 200)
				{
					bOnline = true;
					LastSentKey = Key;
					LastError.Empty();
				}
				else if (Code == 401 || Code == 403)
				{
					HandleAuthFailure(Code, Response);
				}
				else
				{
					SetError(FString::Printf(TEXT("Heartbeat gonderilemedi (%d). Internet ya da Database URL? %s"),
						Code, *Response.Left(200)));
				}
			});
	}

	void FetchOthers()
	{
		bFetchNow = false;
		NextFetch = FPlatformTime::Seconds() + Project()->RefreshSeconds;
		bFetchInFlight = true;

		Send(MakeRequest(TEXT("GET"), DbUrl(TEXT("/presence")), FString()),
			[this](int32 Code, const FString& Response)
			{
				bFetchInFlight = false;
				if (Code == 401 || Code == 403)
				{
					HandleAuthFailure(Code, Response);
					return;
				}
				if (Code != 200)
				{
					SetError(FString::Printf(TEXT("Liste alinamadi (%d). %s"), Code, *Response.Left(200)));
					return;
				}
				ParseOthers(Response);
				CheckConflicts();
			});
	}

	void ParseOthers(const FString& Response)
	{
		Others.Reset();
		const TSharedPtr<FJsonObject> Root = TeamPresence::ParseObject(Response); // "null" when empty
		if (!Root.IsValid())
		{
			return;
		}

		const FString Self = MyKey();
		const int64 Now = TeamPresence::NowUnix();
		const int64 OfflineAfter = Project()->OfflineAfterSeconds;

		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Root->Values)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (Pair.Key == Self || !Pair.Value.IsValid() || !Pair.Value->TryGetObject(Object) || !Object)
			{
				continue;
			}

			TeamPresence::FEntry Entry;
			Entry.Key = Pair.Key;
			(*Object)->TryGetStringField(TEXT("name"), Entry.Name);
			(*Object)->TryGetStringField(TEXT("machine"), Entry.Machine);
			(*Object)->TryGetStringField(TEXT("level"), Entry.Level);
			(*Object)->TryGetStringArrayField(TEXT("assets"), Entry.Assets);
			(*Object)->TryGetStringArrayField(TEXT("modified"), Entry.Modified);
			double Number = 0.0;
			if ((*Object)->TryGetNumberField(TEXT("startedAt"), Number)) { Entry.StartedAt = static_cast<int64>(Number); }
			if ((*Object)->TryGetNumberField(TEXT("lastSeen"), Number)) { Entry.LastSeen = static_cast<int64>(Number); }

			const int64 Age = Now - Entry.LastSeen;
			if (Age > 24 * 60 * 60)
			{
				RemoveEntry(Entry.Key); // left behind by a crash long ago
				continue;
			}
			if (Age > OfflineAfter)
			{
				continue;
			}
			if (Entry.Name.IsEmpty())
			{
				Entry.Name = Entry.Key;
			}
			Others.Add(MoveTemp(Entry));
		}

		Others.Sort([](const TeamPresence::FEntry& A, const TeamPresence::FEntry& B) { return A.Name < B.Name; });
		RebuildBadges();
	}

	void RebuildBadges()
	{
		Badges.Reset();
		for (const TeamPresence::FEntry& Other : Others)
		{
			TSet<FString> Seen;
			for (const FString& Package : Other.Modified)
			{
				Badges.FindOrAdd(Package).Editors.Add(Other.Name);
				Seen.Add(Package);
			}
			TArray<FString> Open = Other.Assets;
			if (!Other.Level.IsEmpty())
			{
				Open.Add(Other.Level);
			}
			for (const FString& Package : Open)
			{
				if (!Seen.Contains(Package))
				{
					Badges.FindOrAdd(Package).Viewers.Add(Other.Name);
					Seen.Add(Package);
				}
			}
		}
	}

	void RemoveEntry(const FString& Key)
	{
		if (!Key.IsEmpty())
		{
			Send(MakeRequest(TEXT("DELETE"), DbUrl(TEXT("/presence/") + Key), FString()), [](int32, const FString&) {});
		}
	}

	// Editor is closing: delete our entry and wait briefly so it actually leaves the machine.
	void GoOfflineBlocking()
	{
		if (!bOnline || LastSentKey.IsEmpty())
		{
			return;
		}
		bOnline = false;

		FHttpRequestRef Request = MakeRequest(TEXT("DELETE"), DbUrl(TEXT("/presence/") + LastSentKey), FString());
		Request->ProcessRequest();

		const double Deadline = FPlatformTime::Seconds() + 2.0;
		while (!EHttpRequestStatus::IsFinished(Request->GetStatus()) && FPlatformTime::Seconds() < Deadline)
		{
			FHttpModule::Get().GetHttpManager().Tick(0.05f);
			FPlatformProcess::Sleep(0.05f);
		}
	}

	// ---------------------------------------------------------------- conflicts

	void OnAssetOpened(UObject*, IAssetEditorInstance*)
	{
		bHeartbeatNow = true;
		bFetchNow = true;
	}

	void OnMapOpened(const FString&, bool)
	{
		bHeartbeatNow = true;
		bFetchNow = true;
	}

	void OnPackageSaved(const FString&, UPackage* Package, FObjectPostSaveContext)
	{
		const FString Name = Package ? Package->GetName() : FString();
		if (Name.StartsWith(TEXT("/Game/")) && !SavedThisSession.Contains(Name))
		{
			SavedThisSession.Add(Name);
			bHeartbeatNow = true;
		}
	}

	void OnPackageMarkedDirty(UPackage* Package, bool)
	{
		const FString Name = Package ? Package->GetName() : FString();
		// Only a package we haven't reported yet is news; avoids a heartbeat per edit.
		if (Name.StartsWith(TEXT("/Game/")) && !LastSentModified.Contains(Name))
		{
			LastSentModified.Add(Name);
			bHeartbeatNow = true;
			bFetchNow = true;
		}
	}

	// Only overlaps where someone actually changed the file count: both just looking at it is harmless.
	void CheckConflicts()
	{
		if (!User()->bWarnOnSharedAsset)
		{
			WarnedPairs.Reset();
			return;
		}

		TSet<FString> MyOpen(OpenAssets());
		const FString MyLevel = CurrentLevel();
		if (!MyLevel.IsEmpty())
		{
			MyOpen.Add(MyLevel);
		}
		const TSet<FString> MyModified(ModifiedAssets());
		TSet<FString> Active;

		for (const TeamPresence::FEntry& Other : Others)
		{
			TSet<FString> OtherOpen(Other.Assets);
			if (!Other.Level.IsEmpty())
			{
				OtherOpen.Add(Other.Level);
			}
			const TSet<FString> OtherModified(Other.Modified);

			for (const FString& Package : OtherModified)
			{
				if (MyOpen.Contains(Package) || MyModified.Contains(Package))
				{
					WarnOnce(Active, Other, Package, /*bTheyModified*/ true);
				}
			}
			for (const FString& Package : MyModified)
			{
				if (OtherOpen.Contains(Package) && !OtherModified.Contains(Package))
				{
					WarnOnce(Active, Other, Package, /*bTheyModified*/ false);
				}
			}
		}

		// Forget pairs that no longer overlap, so a later overlap warns again.
		WarnedPairs = MoveTemp(Active);
	}

	void WarnOnce(TSet<FString>& Active, const TeamPresence::FEntry& Other, const FString& Package, bool bTheyModified)
	{
		// Kind is part of the key: "they opened it" turning into "they changed it" warns again.
		const FString PairKey = Other.Key + TEXT("|") + Package + (bTheyModified ? TEXT("|mod") : TEXT("|open"));
		Active.Add(PairKey);
		if (WarnedPairs.Contains(PairKey))
		{
			return;
		}

		const FText Name = FText::FromString(Other.Name);
		const FText File = FText::FromString(TeamPresence::ShortName(Package));
		FNotificationInfo Info(bTheyModified
			? FText::Format(LOCTEXT("TheyModified",
				"Dikkat: {0} bu dosyayi DEGISTIRDI ve henuz push etmedi: {1}\nSen de degistirirsen biriniz digerinin isini ezer."), Name, File)
			: FText::Format(LOCTEXT("TheyOpened",
				"Dikkat: senin degistirdigin {1} dosyasi su an {0} tarafindan da acik.\nO da degistirirse cakisma olur, haber ver."), Name, File));
		Info.ExpireDuration = 10.f;
		Info.bFireAndForget = true;
		Info.Image = FAppStyle::GetBrush(TEXT("Icons.WarningWithColor"));
		FSlateNotificationManager::Get().AddNotification(Info);
	}

	// ---------------------------------------------------------------- Content Browser badges

	// Built once per asset tile; the lambdas read the latest Badges every frame, so they stay current.
	TSharedRef<SWidget> MakeBadgeIcon(const FAssetData& AssetData)
	{
		const FString Package = AssetData.PackageName.ToString();
		TWeakPtr<bool> WeakAlive = Alive;
		return SNew(SImage)
			.Image_Lambda([this, WeakAlive, Package]() -> const FSlateBrush*
			{
				const TeamPresence::FBadge* Badge = WeakAlive.IsValid() ? Badges.Find(Package) : nullptr;
				const bool bModified = Badge && Badge->Editors.Num() > 0;
				return FAppStyle::GetBrush(bModified ? TEXT("RevisionControl.CheckedOutByOtherUser") : TEXT("Icons.Visible"));
			})
			.ColorAndOpacity_Lambda([this, WeakAlive, Package]()
			{
				const TeamPresence::FBadge* Badge = WeakAlive.IsValid() ? Badges.Find(Package) : nullptr;
				return (Badge && Badge->Editors.Num() > 0) ? FSlateColor(FLinearColor(1.f, 0.25f, 0.2f)) : FSlateColor(FLinearColor(0.3f, 0.7f, 1.f));
			})
			.Visibility_Lambda([this, WeakAlive, Package]()
			{
				return (WeakAlive.IsValid() && Badges.Contains(Package)) ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
			});
	}

	TSharedRef<SWidget> MakeBadgeTooltip(const FAssetData& AssetData)
	{
		const FString Package = AssetData.PackageName.ToString();
		TWeakPtr<bool> WeakAlive = Alive;
		return SNew(STextBlock)
			.Text_Lambda([this, WeakAlive, Package]()
			{
				const TeamPresence::FBadge* Badge = WeakAlive.IsValid() ? Badges.Find(Package) : nullptr;
				if (!Badge)
				{
					return FText::GetEmpty();
				}
				FString Text;
				if (Badge->Editors.Num() > 0)
				{
					Text += TEXT("Degistiriyor: ") + FString::Join(Badge->Editors, TEXT(", "));
				}
				if (Badge->Viewers.Num() > 0)
				{
					Text += (Text.IsEmpty() ? TEXT("") : TEXT("\n")) + FString(TEXT("Acik: ")) + FString::Join(Badge->Viewers, TEXT(", "));
				}
				return FText::FromString(Text);
			})
			.Visibility_Lambda([this, WeakAlive, Package]()
			{
				return (WeakAlive.IsValid() && Badges.Contains(Package)) ? EVisibility::Visible : EVisibility::Collapsed;
			});
	}

	// ---------------------------------------------------------------- toolbar

	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);

		UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.LevelEditorToolBar.User"));
		FToolMenuSection& Section = Toolbar->FindOrAddSection(TEXT("TeamPresence"));

		FToolMenuEntry Entry = FToolMenuEntry::InitComboButton(
			TEXT("TeamPresenceButton"),
			FUIAction(),
			FNewToolMenuDelegate::CreateRaw(this, &FTeamPresenceModule::FillMenu),
			TAttribute<FText>::CreateRaw(this, &FTeamPresenceModule::ButtonLabel),
			TAttribute<FText>::CreateRaw(this, &FTeamPresenceModule::ButtonTooltip),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.GroupActors")));
		Entry.StyleNameOverride = TEXT("CalloutToolbar"); // show the label next to the icon
		Section.AddEntry(Entry);
	}

	FText ButtonLabel() const
	{
		if (!User()->bEnabled)
		{
			return LOCTEXT("LabelOff", "Presence: kapali");
		}
		if (!IsConfigured())
		{
			return LOCTEXT("LabelNoConfig", "Presence: ayar yok");
		}
		if (!bOnline && !LastError.IsEmpty())
		{
			return LOCTEXT("LabelError", "Presence: hata");
		}
		return FText::Format(LOCTEXT("LabelActive", "Aktif: {0}"), FText::AsNumber(Others.Num() + 1));
	}

	FText ButtonTooltip() const
	{
		if (!LastError.IsEmpty())
		{
			return FText::FromString(LastError);
		}
		TArray<FString> Names;
		Names.Add(MyName());
		for (const TeamPresence::FEntry& Other : Others)
		{
			Names.Add(Other.Name);
		}
		return FText::Format(LOCTEXT("TooltipActive", "Projede su an acik olanlar: {0}"),
			FText::FromString(FString::Join(Names, TEXT(", "))));
	}

	FText EntryTooltip(const TeamPresence::FEntry& Entry) const
	{
		const int64 Now = TeamPresence::NowUnix();
		FString Assets;
		for (const FString& Asset : Entry.Assets)
		{
			Assets += TEXT("\n  - ") + TeamPresence::ShortName(Asset);
		}
		if (Assets.IsEmpty())
		{
			Assets = TEXT(" yok");
		}
		FString Modified;
		for (const FString& Package : Entry.Modified)
		{
			Modified += TEXT("\n  - ") + TeamPresence::ShortName(Package);
		}
		if (Modified.IsEmpty())
		{
			Modified = TEXT(" yok");
		}
		return FText::Format(
			LOCTEXT("EntryTooltip", "Bilgisayar: {0}\nLevel: {1}\n{2} dakikadir acik, son sinyal {3} sn once\nDegistirdikleri (push edilmemis olabilir):{5}\nAcik asset'ler:{4}"),
			FText::FromString(Entry.Machine),
			FText::FromString(TeamPresence::ShortName(Entry.Level)),
			TeamPresence::Minutes(Now - Entry.StartedAt),
			FText::AsNumber(FMath::Max<int64>(0, Now - Entry.LastSeen)),
			FText::FromString(Assets),
			FText::FromString(Modified));
	}

	static FText EntryLabel(const TeamPresence::FEntry& Entry, bool bIsMe)
	{
		FString Label = Entry.Name + (bIsMe ? TEXT(" (sen)") : TEXT("")) + TEXT(" - ") + TeamPresence::ShortName(Entry.Level);
		if (Entry.Modified.Num() > 0)
		{
			Label += FString::Printf(TEXT("  [%d degisiklik]"), Entry.Modified.Num());
		}
		return FText::FromString(Label);
	}

	void FillMenu(UToolMenu* Menu)
	{
		FToolMenuSection& People = Menu->AddSection(TEXT("People"), LOCTEXT("PeopleHeader", "Su an projede"));

		TeamPresence::FEntry Me;
		Me.Name = MyName();
		Me.Machine = MyMachine();
		Me.Level = CurrentLevel();
		Me.Assets = OpenAssets();
		Me.Modified = ModifiedAssets();
		Me.StartedAt = StartedAt;
		Me.LastSeen = TeamPresence::NowUnix();
		People.AddMenuEntry(TEXT("Me"), EntryLabel(Me, true), EntryTooltip(Me), FSlateIcon(), FUIAction());

		for (const TeamPresence::FEntry& Other : Others)
		{
			People.AddMenuEntry(FName(*Other.Key), EntryLabel(Other, false), EntryTooltip(Other), FSlateIcon(), FUIAction());
		}
		if (Others.IsEmpty())
		{
			People.AddMenuEntry(TEXT("Nobody"), LOCTEXT("Nobody", "Baska kimse yok"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction(), FCanExecuteAction::CreateLambda([] { return false; })));
		}

		if (!LastError.IsEmpty())
		{
			FToolMenuSection& Errors = Menu->AddSection(TEXT("Error"), LOCTEXT("ErrorHeader", "Hata"));
			Errors.AddMenuEntry(TEXT("LastError"), FText::FromString(LastError.Left(120)), FText::FromString(LastError),
				FSlateIcon(), FUIAction());
		}

		FToolMenuSection& Actions = Menu->AddSection(TEXT("Actions"), LOCTEXT("ActionsHeader", "Islemler"));
		Actions.AddMenuEntry(TEXT("Refresh"), LOCTEXT("Refresh", "Simdi yenile"), FText(),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Refresh")),
			FUIAction(FExecuteAction::CreateLambda([this]
			{
				bHeartbeatNow = true;
				bFetchNow = true;
				NextAuthAttempt = 0.0;
			})));
		Actions.AddMenuEntry(TEXT("ProjectSettings"), LOCTEXT("ProjectSettings", "Firebase ayarlari (Project Settings)..."), FText(),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Settings")),
			FUIAction(FExecuteAction::CreateLambda([]
			{
				OpenSettings(TEXT("Project"), GetDefault<UTeamPresenceProjectSettings>()->GetSectionName());
			})));
		Actions.AddMenuEntry(TEXT("UserSettings"), LOCTEXT("UserSettings", "Kisisel ayarlar (Editor Preferences)..."), FText(),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Settings")),
			FUIAction(FExecuteAction::CreateLambda([]
			{
				OpenSettings(TEXT("Editor"), GetDefault<UTeamPresenceUserSettings>()->GetSectionName());
			})));
	}

	static void OpenSettings(FName Container, FName Section)
	{
		if (ISettingsModule* Settings = FModuleManager::GetModulePtr<ISettingsModule>(TEXT("Settings")))
		{
			Settings->ShowViewer(Container, TEXT("Plugins"), Section);
		}
	}
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FTeamPresenceModule, TeamPresence)

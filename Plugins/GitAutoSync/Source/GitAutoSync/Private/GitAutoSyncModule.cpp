// Git Auto Sync
// - Editor opens  -> `git fetch`; if the remote has new commits, asks "pull?" and runs
//                    `git pull --ff-only` (never merges or rebases on its own).
// - Editor closes -> asks "push?"; on Yes: save all, ask for a commit title (required) and
//                    note (optional), then `git add -A`, commit, `git push`.
//                    Before committing it fetches; if someone pushed changes to the same files it warns
//                    and offers to commit without pushing. If they changed other files only, our commit
//                    is rebased onto theirs (`git pull --rebase`) so the push goes through.
// Anything that fails is shown in a dialog; the editor is never left in a half-merged state.
// Both prompts can be switched off per user: Editor Preferences > Plugins > Git Auto Sync.
// git.exe is looked up on PATH, in the usual Git for Windows folders, then in GitHub Desktop's bundled copy;
// if none is found the editor says so once at startup.
// The pull / push / conflict questions use a project-styled dialog (Resources/Crab.png).
// Status bar: "main · 2 geride · 1 ileride · 3 degisiklik", refreshed in the background every 2 minutes.
// Content Browser tooltip: who last changed the asset in git, when, and the commit title.

#include "GitAutoSyncSettings.h"
#include "Interfaces/IPluginManager.h"
#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "ToolMenus.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateBrush.h"
#include "Brushes/SlateImageBrush.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "ContentBrowserModule.h"
#include "AssetRegistry/AssetData.h"
#include "Modules/ModuleManager.h"
#include "Interfaces/IMainFrameModule.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/ScopedSlowTask.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformMisc.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "FileHelpers.h"
#include "Misc/FileHelper.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SWindow.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"

#define LOCTEXT_NAMESPACE "GitAutoSync"

DEFINE_LOG_CATEGORY_STATIC(LogGitAutoSync, Log, All);

namespace GitAutoSync
{
	struct FGitResult
	{
		bool bLaunched = false;
		int32 Code = -1;
		FString Out;
		FString Err;

		bool Ok() const { return bLaunched && Code == 0; }

		FString Combined() const
		{
			FString Text = (Out + TEXT("\n") + Err).TrimStartAndEnd();
			// Keep dialogs readable.
			if (Text.Len() > 1500)
			{
				Text = Text.Left(1500) + TEXT("\n...");
			}
			return Text;
		}
	};

	static FString FindGit()
	{
		TArray<FString> Dirs;
		FPlatformMisc::GetEnvironmentVariable(TEXT("PATH")).ParseIntoArray(Dirs, TEXT(";"), true);
		for (const FString& Dir : Dirs)
		{
			const FString Candidate = FPaths::Combine(Dir.TrimQuotes(), TEXT("git.exe"));
			if (IFileManager::Get().FileExists(*Candidate))
			{
				return Candidate;
			}
		}

		const FString Fallbacks[] = {
			TEXT("C:/Program Files/Git/cmd/git.exe"),
			TEXT("C:/Program Files (x86)/Git/cmd/git.exe"),
			FPaths::Combine(FPlatformMisc::GetEnvironmentVariable(TEXT("LOCALAPPDATA")), TEXT("Programs/Git/cmd/git.exe")),
		};
		for (const FString& Candidate : Fallbacks)
		{
			if (IFileManager::Get().FileExists(*Candidate))
			{
				return Candidate;
			}
		}

		// GitHub Desktop ships its own git under %LOCALAPPDATA%/GitHubDesktop/app-<version>/ and does not
		// add it to PATH. Several versions can sit side by side; take the most recently installed one.
		const FString DesktopRoot = FPaths::Combine(FPlatformMisc::GetEnvironmentVariable(TEXT("LOCALAPPDATA")), TEXT("GitHubDesktop"));
		TArray<FString> AppDirs;
		IFileManager::Get().FindFiles(AppDirs, *FPaths::Combine(DesktopRoot, TEXT("app-*")), /*Files*/ false, /*Directories*/ true);
		FString Newest;
		FDateTime NewestTime = FDateTime::MinValue();
		for (const FString& AppDir : AppDirs)
		{
			const FString Candidate = FPaths::Combine(DesktopRoot, AppDir, TEXT("resources/app/git/cmd/git.exe"));
			const FDateTime Time = IFileManager::Get().GetTimeStamp(*FPaths::Combine(DesktopRoot, AppDir));
			if (IFileManager::Get().FileExists(*Candidate) && Time > NewestTime)
			{
				Newest = Candidate;
				NewestTime = Time;
			}
		}
		return Newest;
	}

	static const FString& GitPath()
	{
		static const FString Git = FindGit();
		return Git;
	}

	static FString RepoDir()
	{
		FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
		Dir.RemoveFromEnd(TEXT("/"));
		return Dir;
	}

	static FGitResult RunGit(const FString& Args)
	{
		FGitResult Result;
		const FString& Git = GitPath();
		if (Git.IsEmpty())
		{
			Result.Err = TEXT("git.exe bulunamadi. Git for Windows kurulu mu?");
			return Result;
		}

		const FString Dir = RepoDir();
		const FString Params = FString::Printf(TEXT("-C \"%s\" %s"), *Dir, *Args);
		Result.bLaunched = FPlatformProcess::ExecProcess(*Git, *Params, &Result.Code, &Result.Out, &Result.Err, *Dir);
		UE_LOG(LogGitAutoSync, Log, TEXT("git %s -> %d\n%s"), *Args, Result.Code, *Result.Combined());
		return Result;
	}

	static bool IsGitRepo()
	{
		return RunGit(TEXT("rev-parse --is-inside-work-tree")).Ok();
	}

	// Output lines of a git command; empty on failure. quotepath=false keeps non-ASCII paths readable.
	static TArray<FString> GitLines(const FString& Args)
	{
		TArray<FString> Lines;
		const FGitResult Result = RunGit(TEXT("-c core.quotepath=false ") + Args);
		if (Result.Ok())
		{
			Result.Out.ParseIntoArrayLines(Lines, /*CullEmpty*/ true);
		}
		return Lines;
	}

	// Commits on the remote branch that we don't have yet. 0 when there is no upstream.
	static int32 CommitsBehind()
	{
		const FGitResult Behind = RunGit(TEXT("rev-list --count HEAD..@{u}"));
		return Behind.Ok() ? FCString::Atoi(*Behind.Out.TrimStartAndEnd()) : 0;
	}

	// Files changed here: uncommitted (incl. untracked) plus committed-but-not-pushed.
	static TSet<FString> LocalChangedFiles()
	{
		TSet<FString> Files;
		for (const FString& Line : GitLines(TEXT("status --porcelain --untracked-files=all")))
		{
			if (Line.Len() < 4)
			{
				continue;
			}
			FString Path = Line.Mid(3); // "XY path" or "XY old -> new"
			FString Renamed;
			if (Path.Split(TEXT(" -> "), nullptr, &Renamed))
			{
				Path = Renamed;
			}
			Files.Add(Path.TrimQuotes());
		}
		for (const FString& Path : GitLines(TEXT("diff --name-only @{u}...HEAD")))
		{
			Files.Add(Path.TrimStartAndEnd());
		}
		return Files;
	}

	// Files changed on the remote since our histories split.
	static TSet<FString> RemoteChangedFiles()
	{
		TSet<FString> Files;
		for (const FString& Path : GitLines(TEXT("diff --name-only HEAD...@{u}")))
		{
			Files.Add(Path.TrimStartAndEnd());
		}
		return Files;
	}

	static FString LastRemoteAuthor(const FString& Path)
	{
		const TArray<FString> Lines = GitLines(FString::Printf(TEXT("log -1 --format=%%an HEAD..@{u} -- \"%s\""), *Path));
		return Lines.Num() > 0 ? Lines[0].TrimStartAndEnd() : FString(TEXT("?"));
	}

	// ------------------------------------------------------------------ styled dialog

	static const FLinearColor CrabOrange(0.82f, 0.18f, 0.045f);   // #E8743B in linear space
	static const FLinearColor ConflictRed(1.f, 0.25f, 0.2f);

	static const FSlateBrush* CrabBrush()
	{
		static TUniquePtr<FSlateImageBrush> Brush;
		if (!Brush.IsValid())
		{
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("GitAutoSync"));
			const FString Path = Plugin.IsValid() ? FPaths::Combine(Plugin->GetBaseDir(), TEXT("Resources/Crab.png")) : FString();
			if (Path.IsEmpty() || !IFileManager::Get().FileExists(*Path))
			{
				return nullptr;
			}
			Brush = MakeUnique<FSlateImageBrush>(FPaths::ConvertRelativePathToFull(Path), FVector2D(48.f, 48.f));
		}
		return Brush.Get();
	}

	static void RunTeamPresenceCommand(const TCHAR* CommandName)
	{
		if (!FModuleManager::Get().IsModuleLoaded(TEXT("TeamPresence")))
		{
			FModuleManager::Get().LoadModule(TEXT("TeamPresence"));
		}
		if (IConsoleObject* Obj = IConsoleManager::Get().FindConsoleObject(CommandName))
		{
			if (IConsoleCommand* Cmd = Obj->AsCommand())
			{
				Cmd->Execute(TArray<FString>(), nullptr, *GLog);
			}
		}
	}

	// Modal dialog in the project's colors. Returns the index of the clicked button, or CloseIndex when
	// the window is closed with X. The first button is drawn as the primary one.
	static int32 ShowDialog(const FText& Title, const FText& Message, const TArray<FString>& ListLines,
		const FLinearColor& ListColor, const TArray<FText>& Buttons, int32 CloseIndex,
		bool bWithRecitationControls = false)
	{
		TSharedRef<int32> Result = MakeShared<int32>(CloseIndex);
		TSharedPtr<SWindow> WindowPtr;
		TSharedRef<bool> bReciting = MakeShared<bool>(bWithRecitationControls);
		if (bWithRecitationControls)
		{
			RunTeamPresenceCommand(TEXT("TeamPresence.PlayAyetelKursi"));
		}

		TSharedRef<SVerticalBox> ListBox = SNew(SVerticalBox);
		for (const FString& Line : ListLines)
		{
			ListBox->AddSlot().AutoHeight().Padding(0.f, 1.f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Line))
				.ColorAndOpacity(ListColor)
				.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
			];
		}

		TSharedRef<SHorizontalBox> ButtonRow = SNew(SHorizontalBox);
		for (int32 Index = 0; Index < Buttons.Num(); ++Index)
		{
			ButtonRow->AddSlot().AutoWidth().Padding(6.f, 0.f, 0.f, 0.f)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), Index == 0 ? TEXT("PrimaryButton") : TEXT("Button"))
				.ContentPadding(FMargin(14.f, 6.f))
				.Text(Buttons[Index])
				.OnClicked_Lambda([Result, Index, &WindowPtr]()
				{
					*Result = Index;
					if (WindowPtr.IsValid())
					{
						WindowPtr->RequestDestroyWindow();
					}
					return FReply::Handled();
				})
			];
		}

		const FSlateBrush* Crab = CrabBrush();
		TSharedRef<SWindow> Window = SNew(SWindow)
			.Title(Title)
			.SizingRule(ESizingRule::Autosized)
			.SupportsMinimize(false)
			.SupportsMaximize(false)
			[
				SNew(SBox)
				.WidthOverride(560.f)
				[
					SNew(SVerticalBox)
					// Header: logo + title on the project color
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SBorder)
						.BorderImage(FAppStyle::GetBrush(TEXT("WhiteBrush")))
						.BorderBackgroundColor(CrabOrange)
						.Padding(FMargin(14.f, 10.f))
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 12.f, 0.f)
							[
								Crab ? StaticCastSharedRef<SWidget>(SNew(SImage).Image(Crab)) : SNullWidget::NullWidget
							]
							+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
							[
								SNew(STextBlock)
								.Text(Title)
								.Font(FCoreStyle::GetDefaultFontStyle("Bold", 14))
								.ColorAndOpacity(FLinearColor::White)
							]
						]
					]
					// Message
					+ SVerticalBox::Slot().AutoHeight().Padding(16.f, 14.f, 16.f, 8.f)
					[
						SNew(STextBlock).Text(Message).AutoWrapText(true)
					]
					// Optional list (commits / files)
					+ SVerticalBox::Slot().AutoHeight().Padding(16.f, 0.f, 16.f, 8.f)
					[
						SNew(SBorder)
						.Visibility(ListLines.Num() > 0 ? EVisibility::Visible : EVisibility::Collapsed)
						.BorderImage(FAppStyle::GetBrush(TEXT("Brushes.Recessed")))
						.Padding(8.f)
						[
							SNew(SBox)
							.MaxDesiredHeight(220.f)
							[
								SNew(SScrollBox) + SScrollBox::Slot()[ ListBox ]
							]
						]
					]
					// Buttons
					+ SVerticalBox::Slot().AutoHeight().Padding(16.f, 6.f, 16.f, 14.f)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
						[
							SNew(SButton)
							.Visibility(bWithRecitationControls ? EVisibility::Visible : EVisibility::Collapsed)
							.ButtonStyle(FAppStyle::Get(), TEXT("Button"))
							.ContentPadding(FMargin(12.f, 6.f))
							.Text_Lambda([bReciting]()
							{
								return *bReciting
									? LOCTEXT("StopAyetelKursi", "Ayetel Kursi Durdur")
									: LOCTEXT("PlayAyetelKursi", "Ayetel Kursi Oku");
							})
							.OnClicked_Lambda([bReciting]()
							{
								*bReciting = !*bReciting;
								RunTeamPresenceCommand(*bReciting ? TEXT("TeamPresence.PlayAyetelKursi") : TEXT("TeamPresence.StopAyetelKursi"));
								return FReply::Handled();
							})
						]
						+ SHorizontalBox::Slot().FillWidth(1.f)
						[
							SNullWidget::NullWidget
						]
						+ SHorizontalBox::Slot().AutoWidth()
						[
							ButtonRow
						]
					]
				]
			];
		WindowPtr = Window;

		TSharedPtr<SWindow> Parent;
		if (FModuleManager::Get().IsModuleLoaded(TEXT("MainFrame")))
		{
			Parent = FModuleManager::GetModuleChecked<IMainFrameModule>(TEXT("MainFrame")).GetParentWindow();
		}
		FSlateApplication::Get().AddModalWindow(Window, Parent);
		WindowPtr.Reset();
		return *Result;
	}

	// ------------------------------------------------------------------ status bar info

	struct FLastChange
	{
		FString Author;
		int64 Time = 0; // unix seconds
		FString Subject;
	};

	// "Content/Maps/L.umap" -> "/Game/Maps/L"; empty for anything that isn't an asset.
	static FString PathToPackage(const FString& Path)
	{
		FString Clean = Path.TrimStartAndEnd().TrimQuotes();
		if (!Clean.StartsWith(TEXT("Content/")) || !(Clean.EndsWith(TEXT(".uasset")) || Clean.EndsWith(TEXT(".umap"))))
		{
			return FString();
		}
		Clean = FPaths::GetBaseFilename(Clean, /*bRemovePath*/ false);
		return TEXT("/Game/") + Clean.RightChop(8);
	}

	// One pass over the history of Content/: the first time a file shows up is its newest commit.
	static TMap<FString, FLastChange> ReadHistory()
	{
		TMap<FString, FLastChange> History;
		FLastChange Current;
		for (const FString& Line : GitLines(TEXT("log --format=@@%an%x1f%at%x1f%s --name-only -- Content")))
		{
			if (Line.StartsWith(TEXT("@@")))
			{
				TArray<FString> Parts;
				Line.RightChop(2).ParseIntoArray(Parts, TEXT("\x1f"), /*CullEmpty*/ false);
				Current = FLastChange();
				if (Parts.Num() >= 3)
				{
					Current.Author = Parts[0];
					Current.Time = FCString::Atoi64(*Parts[1]);
					Current.Subject = Parts[2];
				}
				continue;
			}
			const FString Package = PathToPackage(Line);
			if (!Package.IsEmpty() && !History.Contains(Package))
			{
				History.Add(Package, Current);
			}
		}
		return History;
	}

	static FString Ago(int64 Time)
	{
		const int64 Seconds = FMath::Max<int64>(0, FDateTime::UtcNow().ToUnixTimestamp() - Time);
		if (Seconds < 60) { return TEXT("az once"); }
		if (Seconds < 3600) { return FString::Printf(TEXT("%lld dk once"), Seconds / 60); }
		if (Seconds < 86400) { return FString::Printf(TEXT("%lld saat once"), Seconds / 3600); }
		return FString::Printf(TEXT("%lld gun once"), Seconds / 86400);
	}

	struct FRepoStatus
	{
		bool bValid = false;
		FString Branch;
		int32 Behind = 0;
		int32 Ahead = 0;
		int32 Changed = 0;
		FDateTime CheckedAt;
		TMap<FString, FLastChange> History; // package name -> newest commit touching it
		TSet<FString> LocalChanged;         // packages with uncommitted changes here
	};

	// Runs on a worker thread. --no-optional-locks keeps `status` from taking the index lock,
	// so it can't collide with a commit running on the game thread.
	static FRepoStatus ReadRepoStatus()
	{
		FRepoStatus Status;
		if (GitPath().IsEmpty() || !RunGit(TEXT("--no-optional-locks fetch -q")).bLaunched)
		{
			return Status;
		}
		const FGitResult Branch = RunGit(TEXT("rev-parse --abbrev-ref HEAD"));
		if (!Branch.Ok())
		{
			return Status;
		}
		Status.bValid = true;
		Status.Branch = Branch.Out.TrimStartAndEnd();
		const FGitResult Counts = RunGit(TEXT("rev-list --left-right --count HEAD...@{u}"));
		if (Counts.Ok())
		{
			FString Left, Right;
			if (Counts.Out.TrimStartAndEnd().Split(TEXT("\t"), &Left, &Right))
			{
				Status.Ahead = FCString::Atoi(*Left);
				Status.Behind = FCString::Atoi(*Right);
			}
		}
		const TArray<FString> Porcelain = GitLines(TEXT("--no-optional-locks status --porcelain --untracked-files=all"));
		Status.Changed = Porcelain.Num();
		for (const FString& Line : Porcelain)
		{
			const FString Package = Line.Len() > 3 ? PathToPackage(Line.Mid(3)) : FString();
			if (!Package.IsEmpty())
			{
				Status.LocalChanged.Add(Package);
			}
		}
		Status.History = ReadHistory();
		Status.CheckedAt = FDateTime::Now();
		return Status;
	}

	static bool ShouldRun()
	{
		return GIsEditor && !IsRunningCommandlet() && !FApp::IsUnattended();
	}

	// Shared between the dialog's widgets; outlives the window safely.
	struct FCommitDialogState
	{
		TSharedPtr<SEditableTextBox> TitleBox;
		TSharedPtr<SMultiLineEditableTextBox> NoteBox;
		TWeakPtr<SWindow> Window;
		bool bConfirmed = false;

		FString Title() const { return TitleBox.IsValid() ? TitleBox->GetText().ToString().TrimStartAndEnd() : FString(); }
		FString Note() const { return NoteBox.IsValid() ? NoteBox->GetText().ToString().TrimStartAndEnd() : FString(); }

		void Confirm()
		{
			if (Title().IsEmpty())
			{
				return;
			}
			bConfirmed = true;
			if (TSharedPtr<SWindow> Pinned = Window.Pin())
			{
				Pinned->RequestDestroyWindow();
			}
		}
	};

	// Modal dialog: title (required) + note (optional). Returns false if the user cancelled.
	static bool AskCommitMessage(FString& OutTitle, FString& OutNote)
	{
		TSharedRef<FCommitDialogState> State = MakeShared<FCommitDialogState>();

		TSharedRef<SWindow> Window = SNew(SWindow)
			.Title(LOCTEXT("CommitWindowTitle", "Git Auto Sync - Commit"))
			.ClientSize(FVector2D(560.f, 340.f))
			.SupportsMinimize(false)
			.SupportsMaximize(false)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(12.f, 12.f, 12.f, 4.f)
				[
					SNew(STextBlock).Text(LOCTEXT("TitleLabel", "Baslik (zorunlu)"))
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(12.f, 0.f)
				[
					SAssignNew(State->TitleBox, SEditableTextBox)
					.HintText(LOCTEXT("TitleHint", "Ne degisti? Kisa ozet"))
					.OnTextCommitted_Lambda([State](const FText&, ETextCommit::Type Type)
					{
						if (Type == ETextCommit::OnEnter)
						{
							State->Confirm();
						}
					})
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(12.f, 10.f, 12.f, 4.f)
				[
					SNew(STextBlock).Text(LOCTEXT("NoteLabel", "Not (istege bagli)"))
				]
				+ SVerticalBox::Slot().FillHeight(1.f).Padding(12.f, 0.f)
				[
					SAssignNew(State->NoteBox, SMultiLineEditableTextBox)
					.HintText(LOCTEXT("NoteHint", "Ayrintilar, neden, dikkat edilmesi gerekenler..."))
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(12.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 8.f, 0.f)
					[
						SNew(SButton)
						.Text(LOCTEXT("CommitButton", "Commit ve Push"))
						.IsEnabled_Lambda([State]() { return !State->Title().IsEmpty(); })
						.OnClicked_Lambda([State]() { State->Confirm(); return FReply::Handled(); })
					]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SButton)
						.Text(LOCTEXT("CancelButton", "Iptal"))
						.OnClicked_Lambda([State]()
						{
							if (TSharedPtr<SWindow> Pinned = State->Window.Pin())
							{
								Pinned->RequestDestroyWindow();
							}
							return FReply::Handled();
						})
					]
				]
			];

		State->Window = Window;
		Window->SetWidgetToFocusOnActivate(State->TitleBox);

		TSharedPtr<SWindow> Parent;
		if (FModuleManager::Get().IsModuleLoaded(TEXT("MainFrame")))
		{
			Parent = FModuleManager::GetModuleChecked<IMainFrameModule>(TEXT("MainFrame")).GetParentWindow();
		}
		FSlateApplication::Get().AddModalWindow(Window, Parent);

		if (!State->bConfirmed)
		{
			return false;
		}
		OutTitle = State->Title();
		OutNote = State->Note();
		return true;
	}

	// Commits via a message file so quotes, newlines and non-ASCII text survive intact.
	static FGitResult CommitWithMessage(const FString& Title, const FString& Note)
	{
		FString Message = Title;
		if (!Note.IsEmpty())
		{
			Message += TEXT("\n\n") + Note;
		}
		Message += FString::Printf(TEXT("\n\nEditor auto-commit: %s, %s\n"),
			FPlatformProcess::UserName(), *FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));

		const FString MsgFile = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("GitAutoSync_CommitMessage.txt")));
		if (!FFileHelper::SaveStringToFile(Message, *MsgFile, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			FGitResult Failed;
			Failed.Err = FString::Printf(TEXT("Commit mesaji dosyasi yazilamadi: %s"), *MsgFile);
			return Failed;
		}

		// --cleanup=whitespace keeps note lines that start with '#'.
		const FGitResult Result = RunGit(FString::Printf(TEXT("commit --cleanup=whitespace -F \"%s\""), *MsgFile));
		IFileManager::Get().Delete(*MsgFile);
		return Result;
	}
}

class FGitAutoSyncModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		if (!GitAutoSync::ShouldRun())
		{
			return;
		}

		const UGitAutoSyncSettings* Settings = GetDefault<UGitAutoSyncSettings>();
		if (GitAutoSync::GitPath().IsEmpty())
		{
			// Without git nothing below can work; say so instead of silently doing nothing.
			if (Settings->bAskPullOnStartup || Settings->bAskPushOnClose)
			{
				FMessageDialog::Open(EAppMsgType::Ok,
					LOCTEXT("GitMissing",
						"Git bulunamadi, otomatik pull/push calismayacak.\n\n"
						"Cozum: Git for Windows kur (https://git-scm.com/download/win ya da PowerShell'de "
						"'winget install --id Git.Git -e'), sonra editoru yeniden ac. "
						"GitHub Desktop kuruluysa onun Git'i de otomatik bulunur.\n\n"
						"Bu uyariyi kapatmak icin: Editor Preferences > Plugins > Git Auto Sync."),
					LOCTEXT("GitMissingTitle", "Git Auto Sync"));
			}
			return;
		}
		UE_LOG(LogGitAutoSync, Log, TEXT("Using git: %s"), *GitAutoSync::GitPath());

		if (!GitAutoSync::IsGitRepo())
		{
			return;
		}

		if (GetDefault<UGitAutoSyncSettings>()->bAskPullOnStartup)
		{
			PullOnStartup();
		}

		// Registered even when push is switched off, so turning it back on works without a restart.
		IMainFrameModule& MainFrame = FModuleManager::LoadModuleChecked<IMainFrameModule>(TEXT("MainFrame"));
		CanCloseHandle = MainFrame.RegisterCanCloseEditor(
			IMainFrameModule::FMainFrameCanCloseEditor::CreateRaw(this, &FGitAutoSyncModule::OnCanCloseEditor));

		// Status bar: branch and how far we are from GitHub.
		Alive = MakeShared<bool>(true);
		StatusTickHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FGitAutoSyncModule::TickStatus), 2.0f);
		FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
		HistoryTooltipHandle = ContentBrowser.AddAssetViewExtraStateGenerator(FAssetViewExtraStateGenerator(
			FOnGenerateAssetViewExtraStateIndicators::CreateLambda([](const FAssetData&) { return SNullWidget::NullWidget; }),
			FOnGenerateAssetViewExtraStateIndicators::CreateRaw(this, &FGitAutoSyncModule::MakeHistoryTooltip)));

		UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FGitAutoSyncModule::RegisterStatusBar));
	}

	virtual void ShutdownModule() override
	{
		Alive.Reset();
		bClosing = true;
		if (StatusTickHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(StatusTickHandle);
			StatusTickHandle.Reset();
		}
		// The worker runs code from this DLL; let it finish before the module goes away.
		if (StatusFuture.IsValid())
		{
			StatusFuture.Wait();
		}
		if (HistoryTooltipHandle.IsValid())
		{
			if (FContentBrowserModule* ContentBrowser = FModuleManager::GetModulePtr<FContentBrowserModule>(TEXT("ContentBrowser")))
			{
				ContentBrowser->RemoveAssetViewExtraStateGenerator(HistoryTooltipHandle);
			}
			HistoryTooltipHandle.Reset();
		}
		if (UObjectInitialized() && UToolMenus::TryGet())
		{
			UToolMenus::UnRegisterStartupCallback(this);
			UToolMenus::UnregisterOwner(this);
		}

		if (CanCloseHandle.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("MainFrame")))
		{
			FModuleManager::GetModuleChecked<IMainFrameModule>(TEXT("MainFrame")).UnregisterCanCloseEditor(CanCloseHandle);
		}
		CanCloseHandle.Reset();
	}

private:
	FDelegateHandle CanCloseHandle;

	// Status bar state
	TSharedPtr<bool> Alive;
	FTSTicker::FDelegateHandle StatusTickHandle;
	TFuture<void> StatusFuture;
	GitAutoSync::FRepoStatus RepoStatus;
	bool bStatusInFlight = false;
	bool bClosing = false;
	double NextStatusRefresh = 0.0;

	bool TickStatus(float)
	{
		if (bClosing || bStatusInFlight || FPlatformTime::Seconds() < NextStatusRefresh)
		{
			return true;
		}
		bStatusInFlight = true;
		NextStatusRefresh = FPlatformTime::Seconds() + 120.0;

		TWeakPtr<bool> WeakAlive = Alive;
		StatusFuture = Async(EAsyncExecution::ThreadPool, [this, WeakAlive]()
		{
			GitAutoSync::FRepoStatus Status = GitAutoSync::ReadRepoStatus();
			AsyncTask(ENamedThreads::GameThread, [this, WeakAlive, Status = MoveTemp(Status)]()
			{
				if (WeakAlive.IsValid())
				{
					RepoStatus = Status;
					bStatusInFlight = false;
				}
			});
		});
		return true;
	}

	FDelegateHandle HistoryTooltipHandle;

	// Content Browser tooltip: "Son degisiklik: Ali, 2 saat once" + commit title.
	TSharedRef<SWidget> MakeHistoryTooltip(const FAssetData& AssetData)
	{
		const FString Package = AssetData.PackageName.ToString();
		TWeakPtr<bool> WeakAlive = Alive;
		return SNew(STextBlock)
			.Text_Lambda([this, WeakAlive, Package]() { return WeakAlive.IsValid() ? HistoryText(Package) : FText::GetEmpty(); })
			.Visibility_Lambda([this, WeakAlive, Package]()
			{
				return (WeakAlive.IsValid() && (RepoStatus.History.Contains(Package) || RepoStatus.LocalChanged.Contains(Package)))
					? EVisibility::Visible : EVisibility::Collapsed;
			});
	}

	FText HistoryText(const FString& Package) const
	{
		FString Text;
		if (const GitAutoSync::FLastChange* Change = RepoStatus.History.Find(Package))
		{
			Text = FString::Printf(TEXT("Son degisiklik: %s, %s\n\"%s\""),
				*Change->Author, *GitAutoSync::Ago(Change->Time), *Change->Subject);
		}
		if (RepoStatus.LocalChanged.Contains(Package))
		{
			Text += (Text.IsEmpty() ? TEXT("") : TEXT("\n")) + FString(TEXT("Sende commit edilmemis degisiklik var"));
		}
		return FText::FromString(Text);
	}

	void RegisterStatusBar()
	{
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenu* StatusBar = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.StatusBar.ToolBar"));
		FToolMenuSection& Section = StatusBar->FindOrAddSection(TEXT("GitAutoSync"));
		Section.AddEntry(FToolMenuEntry::InitWidget(TEXT("GitAutoSyncStatus"),
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton"))
			.ToolTipText_Lambda([this]() { return StatusTooltip(); })
			.OnClicked_Lambda([this]()
			{
				NextStatusRefresh = 0.0; // refresh now
				return FReply::Handled();
			})
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return StatusText(); })
				.ColorAndOpacity_Lambda([this]()
				{
					return RepoStatus.Behind > 0 ? FSlateColor(GitAutoSync::CrabOrange) : FSlateColor::UseForeground();
				})
			],
			FText::GetEmpty()));
	}

	FText StatusText() const
	{
		if (!RepoStatus.bValid)
		{
			return bStatusInFlight ? LOCTEXT("StatusChecking", "git: kontrol ediliyor...") : LOCTEXT("StatusUnknown", "git: ?");
		}
		FString Text = RepoStatus.Branch;
		if (RepoStatus.Behind > 0)
		{
			Text += FString::Printf(TEXT("  |  %d geride"), RepoStatus.Behind);
		}
		if (RepoStatus.Ahead > 0)
		{
			Text += FString::Printf(TEXT("  |  %d ileride"), RepoStatus.Ahead);
		}
		if (RepoStatus.Changed > 0)
		{
			Text += FString::Printf(TEXT("  |  %d degisiklik"), RepoStatus.Changed);
		}
		if (RepoStatus.Behind == 0 && RepoStatus.Ahead == 0 && RepoStatus.Changed == 0)
		{
			Text += TEXT("  |  guncel");
		}
		return FText::FromString(Text);
	}

	FText StatusTooltip() const
	{
		return FText::Format(LOCTEXT("StatusTooltip",
			"geride: GitHub'da olup sende olmayan commit (editoru kapatip acinca pull sorulur)\n"
			"ileride: sende olup GitHub'a push edilmemis commit\n"
			"degisiklik: commit edilmemis dosya\n\n"
			"Son kontrol: {0}. Tiklayinca hemen yenilenir."),
			RepoStatus.bValid ? FText::FromString(RepoStatus.CheckedAt.ToString(TEXT("%H:%M"))) : LOCTEXT("Never", "-"));
	}

	void PullOnStartup()
	{
		// Find out first whether the remote has anything new; skip the question if not.
		{
			FScopedSlowTask FetchTask(1.f, LOCTEXT("Fetching", "GitHub kontrol ediliyor (git fetch)..."));
			FetchTask.MakeDialog();
			FetchTask.EnterProgressFrame();
			GitAutoSync::RunGit(TEXT("fetch"));
		}

		const GitAutoSync::FGitResult Behind = GitAutoSync::RunGit(TEXT("rev-list --count HEAD..@{u}"));
		const int32 NewCommits = Behind.Ok() ? FCString::Atoi(*Behind.Out.TrimStartAndEnd()) : 0;
		if (NewCommits <= 0)
		{
			return;
		}

		TArray<FString> Commits = GitAutoSync::GitLines(TEXT("log --format=\"%an: %s  (%ar)\" HEAD..@{u}"));
		if (Commits.Num() > 30)
		{
			const int32 Extra = Commits.Num() - 30;
			Commits.SetNum(30);
			Commits.Add(FString::Printf(TEXT("... ve %d commit daha"), Extra));
		}

		const int32 Choice = GitAutoSync::ShowDialog(
			FText::Format(LOCTEXT("AskPullTitle", "GitHub'da {0} yeni commit var"), FText::AsNumber(NewCommits)),
			LOCTEXT("AskPull", "Takim arkadaslarin su degisiklikleri push etmis. Proje acilmadan once cekilsin mi?"),
			Commits, FLinearColor(0.85f, 0.85f, 0.85f),
			{ LOCTEXT("PullYes", "Evet, pull et"),
			  LOCTEXT("PullNo", "Hayir, yerel haliyle ac") },
			/*CloseIndex*/ 1);
		if (Choice != 0)
		{
			return;
		}

		FScopedSlowTask Task(1.f, LOCTEXT("Pulling", "GitHub'dan son degisiklikler cekiliyor (git pull)..."));
		Task.MakeDialog();
		Task.EnterProgressFrame();

		const GitAutoSync::FGitResult Pull = GitAutoSync::RunGit(TEXT("pull --ff-only"));
		if (!Pull.Ok())
		{
			TArray<FString> ErrorLines;
			Pull.Combined().ParseIntoArrayLines(ErrorLines, /*CullEmpty*/ true);
			GitAutoSync::ShowDialog(
				LOCTEXT("PullFailedTitle", "Git Auto Sync - Pull Basarisiz"),
				LOCTEXT("PullFailed",
					"Git pull basarisiz oldu. Proje yerel haliyle acildi.\n\n"
					"Genelde sebep: commit edilmemis degisiklik, uzak repo ile ayrismis gecmis ya da acik eklenti DLL kilidi. "
					"Editoru kapatip GitHub Desktop veya terminalden pull edebilirsin."),
				ErrorLines, GitAutoSync::ConflictRed,
				{ LOCTEXT("PullFailedOk", "Tamam") },
				/*CloseIndex*/ 0,
				/*bWithRecitationControls*/ true);
		}
	}

	bool HasAnythingToPush()
	{
		TArray<UPackage*> DirtyPackages;
		FEditorFileUtils::GetDirtyPackages(DirtyPackages);
		if (DirtyPackages.Num() > 0)
		{
			return true;
		}

		const GitAutoSync::FGitResult Status = GitAutoSync::RunGit(TEXT("status --porcelain"));
		if (Status.Ok() && !Status.Out.TrimStartAndEnd().IsEmpty())
		{
			return true;
		}

		// Local commits not pushed yet. No upstream -> treat as "something to push".
		const GitAutoSync::FGitResult Ahead = GitAutoSync::RunGit(TEXT("rev-list --count @{u}..HEAD"));
		return !Ahead.Ok() || FCString::Atoi(*Ahead.Out.TrimStartAndEnd()) > 0;
	}

	// Runs before the engine's own "save changes?" prompt. Return false to keep the editor open.
	bool OnCanCloseEditor()
	{
		if (!GetDefault<UGitAutoSyncSettings>()->bAskPushOnClose || !HasAnythingToPush())
		{
			return true;
		}

		// Show what would go out: unsaved assets plus changed files.
		TArray<FString> Lines;
		TArray<UPackage*> Dirty;
		FEditorFileUtils::GetDirtyPackages(Dirty);
		for (const UPackage* Package : Dirty)
		{
			if (Package)
			{
				Lines.Add(Package->GetName() + TEXT("   (kaydedilmemis)"));
			}
		}
		for (const FString& Path : GitAutoSync::LocalChangedFiles())
		{
			Lines.Add(Path);
		}
		Lines.Sort();
		if (Lines.Num() > 40)
		{
			const int32 Extra = Lines.Num() - 40;
			Lines.SetNum(40);
			Lines.Add(FString::Printf(TEXT("... ve %d dosya daha"), Extra));
		}

		const int32 Choice = GitAutoSync::ShowDialog(
			LOCTEXT("AskPushTitle", "GitHub'a gonderilsin mi?"),
			LOCTEXT("AskPush", "Kapatmadan once degisikliklerin kaydedilip commit edilsin ve GitHub'a push edilsin mi?"),
			Lines, FLinearColor(0.85f, 0.85f, 0.85f),
			{ LOCTEXT("PushYes", "Commit ve push"),
			  LOCTEXT("PushNo", "Push etmeden kapat"),
			  LOCTEXT("PushCancel", "Editoru kapatma") },
			/*CloseIndex*/ 2);

		if (Choice == 2)
		{
			return false;
		}
		if (Choice == 1)
		{
			return true;
		}

		bClosing = true; // stop background git while we commit
		const bool bClose = CommitAndPush();
		bClosing = bClose;
		return bClose;
	}

	bool CommitAndPush()
	{
		// Save everything so the commit contains what the user sees in the editor.
		FEditorFileUtils::SaveDirtyPackages(/*bPromptUserToSave*/ false, /*bSaveMapPackages*/ true, /*bSaveContentPackages*/ true);

		// Has someone pushed changes to the same files meanwhile? Unreal assets can't be merged,
		// so find out before committing instead of after a failed push.
		{
			FScopedSlowTask FetchTask(1.f, LOCTEXT("CheckingRemote", "GitHub'daki yeni degisiklikler kontrol ediliyor (git fetch)..."));
			FetchTask.MakeDialog();
			FetchTask.EnterProgressFrame();
			GitAutoSync::RunGit(TEXT("fetch"));
		}
		const int32 Behind = GitAutoSync::CommitsBehind();
		bool bPushAllowed = true;
		if (Behind > 0)
		{
			const TSet<FString> Remote = GitAutoSync::RemoteChangedFiles();
			TArray<FString> Overlap = GitAutoSync::LocalChangedFiles().Intersect(Remote).Array();
			Overlap.Sort();
			if (Overlap.Num() > 0)
			{
				TArray<FString> Lines;
				for (int32 Index = 0; Index < Overlap.Num() && Index < 40; ++Index)
				{
					Lines.Add(FString::Printf(TEXT("%s   (%s)"), *Overlap[Index], *GitAutoSync::LastRemoteAuthor(Overlap[Index])));
				}
				if (Overlap.Num() > 40)
				{
					Lines.Add(FString::Printf(TEXT("... ve %d dosya daha"), Overlap.Num() - 40));
				}

				const int32 Choice = GitAutoSync::ShowDialog(
					LOCTEXT("ConflictAheadTitle", "Cakisma: ayni dosyalar degismis"),
					FText::Format(LOCTEXT("ConflictAhead",
						"Senin degistirdigin {0} dosyayi baskasi da degistirip GitHub'a push etmis. "
						"Unreal dosyalari birlestirilemez; push edersen ikinizden birinin isi kaybolur.\n\n"
						"Kimin degisikliginin kalacagina birlikte karar verin."),
						FText::AsNumber(Overlap.Num())),
					Lines, GitAutoSync::ConflictRed,
					{ LOCTEXT("ConflictCommitOnly", "Commit et, push etme"),
					  LOCTEXT("ConflictSkip", "Commit etmeden kapat"),
					  LOCTEXT("ConflictCancel", "Editoru kapatma") },
					/*CloseIndex*/ 2,
					/*bWithRecitationControls*/ true);
				if (Choice == 2)
				{
					return false;
				}
				if (Choice == 1)
				{
					return true;
				}
				bPushAllowed = false;
			}
		}

		// Ask for the message before the progress dialog opens. Cancel keeps the editor open.
		FString Title;
		FString Note;
		const GitAutoSync::FGitResult Status = GitAutoSync::RunGit(TEXT("status --porcelain"));
		const bool bHasChanges = Status.Ok() && !Status.Out.TrimStartAndEnd().IsEmpty();
		if (bHasChanges && !GitAutoSync::AskCommitMessage(Title, Note))
		{
			return false;
		}

		FScopedSlowTask Task(3.f, LOCTEXT("Pushing", "GitHub'a gonderiliyor..."));
		Task.MakeDialog();

		Task.EnterProgressFrame(1.f, LOCTEXT("Adding", "git add"));
		GitAutoSync::FGitResult Step = GitAutoSync::RunGit(TEXT("add -A"));
		if (!Step.Ok())
		{
			return AskCloseAfterFailure(Step);
		}

		Task.EnterProgressFrame(1.f, LOCTEXT("Committing", "git commit"));
		const GitAutoSync::FGitResult Staged = GitAutoSync::RunGit(TEXT("diff --cached --quiet"));
		if (Staged.bLaunched && Staged.Code == 1) // 1 = there are staged changes
		{
			if (Title.IsEmpty() && !GitAutoSync::AskCommitMessage(Title, Note))
			{
				GitAutoSync::RunGit(TEXT("reset -q"));
				return false;
			}
			Step = GitAutoSync::CommitWithMessage(Title, Note);
			if (!Step.Ok())
			{
				return AskCloseAfterFailure(Step);
			}
		}

		if (!bPushAllowed)
		{
			FMessageDialog::Open(EAppMsgType::Ok,
				LOCTEXT("KeptLocal",
					"Commit bu bilgisayarda kaldi, push edilmedi.\n"
					"Diger kisiyle konustuktan sonra GitHub Desktop'tan pull/push yapin."),
				LOCTEXT("KeptLocalTitle", "Git Auto Sync"));
			return true;
		}

		Task.EnterProgressFrame(1.f, LOCTEXT("PushingStep", "git push"));
		if (Behind > 0)
		{
			// Remote changed only other files: put our commit on top of theirs so the push can go through.
			Step = GitAutoSync::RunGit(TEXT("pull --rebase"));
			if (!Step.Ok())
			{
				GitAutoSync::RunGit(TEXT("rebase --abort"));
				return AskCloseAfterFailure(Step);
			}
		}
		Step = GitAutoSync::RunGit(TEXT("push -u origin HEAD"));
		if (!Step.Ok())
		{
			return AskCloseAfterFailure(Step);
		}

		return true;
	}

	bool AskCloseAfterFailure(const GitAutoSync::FGitResult& Failed)
	{
		TArray<FString> ErrorLines;
		Failed.Combined().ParseIntoArrayLines(ErrorLines, /*CullEmpty*/ true);
		const int32 Choice = GitAutoSync::ShowDialog(
			LOCTEXT("PushFailedTitle", "Git Auto Sync - Push Basarisiz"),
			LOCTEXT("PushFailed",
				"Push basarisiz oldu. Commit yerelde duruyor, kaybolmadi.\n"
				"Uzak repoda yeni degisiklik varsa once pull edip sonra tekrar push et.\n\n"
				"Editor yine de kapatilsin mi?"),
			ErrorLines, GitAutoSync::ConflictRed,
			{ LOCTEXT("PushFailedClose", "Evet, editoru kapat"),
			  LOCTEXT("PushFailedKeepOpen", "Hayir, acik kalsin") },
			/*CloseIndex*/ 1,
			/*bWithRecitationControls*/ true);
		return Choice == 0;
	}
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FGitAutoSyncModule, GitAutoSync)

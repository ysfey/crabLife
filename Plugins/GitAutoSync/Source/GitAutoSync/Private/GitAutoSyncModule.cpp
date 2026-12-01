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

#include "GitAutoSyncSettings.h"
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
	}

	virtual void ShutdownModule() override
	{
		if (CanCloseHandle.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("MainFrame")))
		{
			FModuleManager::GetModuleChecked<IMainFrameModule>(TEXT("MainFrame")).UnregisterCanCloseEditor(CanCloseHandle);
		}
		CanCloseHandle.Reset();
	}

private:
	FDelegateHandle CanCloseHandle;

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

		const EAppReturnType::Type Answer = FMessageDialog::Open(EAppMsgType::YesNo,
			FText::Format(LOCTEXT("AskPull",
				"GitHub'da {0} yeni commit var. Simdi pull edilsin mi?\n\n"
				"Evet: degisiklikleri cek, sonra projeyi ac\n"
				"Hayir: yerel haliyle ac"),
				FText::AsNumber(NewCommits)),
			LOCTEXT("AskPullTitle", "Git Auto Sync"));
		if (Answer != EAppReturnType::Yes)
		{
			return;
		}

		FScopedSlowTask Task(1.f, LOCTEXT("Pulling", "GitHub'dan son degisiklikler cekiliyor (git pull)..."));
		Task.MakeDialog();
		Task.EnterProgressFrame();

		const GitAutoSync::FGitResult Pull = GitAutoSync::RunGit(TEXT("pull --ff-only"));
		if (!Pull.Ok())
		{
			FMessageDialog::Open(EAppMsgType::Ok,
				FText::Format(LOCTEXT("PullFailed",
					"Git pull basarisiz oldu. Proje yerel haliyle acildi.\n\n"
					"Genelde sebep: commit edilmemis degisiklik ya da uzak repo ile ayrismis gecmis. "
					"GitHub Desktop veya terminalden duzeltebilirsin.\n\n{0}"),
					FText::FromString(Pull.Combined())),
				LOCTEXT("PullFailedTitle", "Git Auto Sync"));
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

		const EAppReturnType::Type Answer = FMessageDialog::Open(EAppMsgType::YesNoCancel,
			LOCTEXT("AskPush",
				"Kapatmadan once degisiklikler GitHub'a push edilsin mi?\n\n"
				"Evet: hepsini kaydet, commit et, push et\n"
				"Hayir: push etmeden kapat\n"
				"Iptal: editoru kapatma"),
			LOCTEXT("AskPushTitle", "Git Auto Sync"));

		if (Answer == EAppReturnType::Cancel)
		{
			return false;
		}
		if (Answer == EAppReturnType::No)
		{
			return true;
		}

		return CommitAndPush();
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
				FString List;
				for (int32 Index = 0; Index < Overlap.Num() && Index < 15; ++Index)
				{
					List += FString::Printf(TEXT("  - %s  (%s)\n"), *Overlap[Index], *GitAutoSync::LastRemoteAuthor(Overlap[Index]));
				}
				if (Overlap.Num() > 15)
				{
					List += FString::Printf(TEXT("  ... ve %d dosya daha\n"), Overlap.Num() - 15);
				}

				const EAppReturnType::Type Answer = FMessageDialog::Open(EAppMsgType::YesNoCancel,
					FText::Format(LOCTEXT("ConflictAhead",
						"Dikkat: senin degistirdigin {0} dosyayi baskasi da degistirip GitHub'a push etmis:\n\n{1}\n"
						"Unreal dosyalari birlestirilemez; ikinizden birinin degisikligi kaybolur.\n\n"
						"Evet: commit et ama push etme (kimin degisikliginin kalacagina birlikte karar verin)\n"
						"Hayir: commit ve push yapmadan kapat\n"
						"Iptal: editoru kapatma"),
						FText::AsNumber(Overlap.Num()), FText::FromString(List)),
					LOCTEXT("ConflictAheadTitle", "Git Auto Sync - Cakisma"));
				if (Answer == EAppReturnType::Cancel)
				{
					return false;
				}
				if (Answer == EAppReturnType::No)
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
		const EAppReturnType::Type Answer = FMessageDialog::Open(EAppMsgType::YesNo,
			FText::Format(LOCTEXT("PushFailed",
				"Push basarisiz oldu. Commit yerelde duruyor, kaybolmadi.\n"
				"Uzak repoda yeni degisiklik varsa once pull edip sonra tekrar push et.\n\n{0}\n\n"
				"Editor yine de kapatilsin mi?"),
				FText::FromString(Failed.Combined())),
			LOCTEXT("PushFailedTitle", "Git Auto Sync"));
		return Answer == EAppReturnType::Yes;
	}
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FGitAutoSyncModule, GitAutoSync)

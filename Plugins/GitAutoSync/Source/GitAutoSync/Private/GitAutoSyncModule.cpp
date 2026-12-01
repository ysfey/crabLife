// Git Auto Sync
// - Editor opens  -> `git fetch`; if the remote has new commits, asks "pull?" and runs
//                    `git pull --ff-only` (never merges or rebases on its own).
// - Editor closes -> asks "push?"; on Yes: save all, `git add -A`, commit, `git push`.
// Anything that fails is shown in a dialog; the editor is never left in a half-merged state.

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
		return FString();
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
		static const FString Git = FindGit();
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

	static bool ShouldRun()
	{
		return GIsEditor && !IsRunningCommandlet() && !FApp::IsUnattended();
	}
}

class FGitAutoSyncModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		if (!GitAutoSync::ShouldRun() || !GitAutoSync::IsGitRepo())
		{
			return;
		}

		PullOnStartup();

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
		if (!HasAnythingToPush())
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
			const FString Message = FString::Printf(TEXT("Editor auto-commit (%s, %s)"),
				FPlatformProcess::UserName(), *FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));
			Step = GitAutoSync::RunGit(FString::Printf(TEXT("commit -m \"%s\""), *Message));
			if (!Step.Ok())
			{
				return AskCloseAfterFailure(Step);
			}
		}

		Task.EnterProgressFrame(1.f, LOCTEXT("PushingStep", "git push"));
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

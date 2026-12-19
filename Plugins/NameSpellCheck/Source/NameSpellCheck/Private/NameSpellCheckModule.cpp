// Name Spell Check
// - Editor opens -> asks "run the spell check?"; Yes opens the result window.
// - Tools > Yazim Kontrolu opens the same window any time.

#include "Modules/ModuleManager.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/MessageDialog.h"
#include "ToolMenus.h"
#include "Widgets/SWindow.h"
#include "SNameSpellCheckPanel.h"
#include "SpellCore.h"

#define LOCTEXT_NAMESPACE "NameSpellCheck"

class FNameSpellCheckModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		if (!GIsEditor || IsRunningCommandlet() || FApp::IsUnattended())
		{
			return;
		}

		UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FNameSpellCheckModule::RegisterMenus));
		InitCompleteHandle = FCoreDelegates::OnFEngineLoopInitComplete.AddRaw(this, &FNameSpellCheckModule::AskOnStartup);
	}

	virtual void ShutdownModule() override
	{
		FCoreDelegates::OnFEngineLoopInitComplete.Remove(InitCompleteHandle);
		if (UObjectInitialized())
		{
			UToolMenus::UnRegisterStartupCallback(this);
			UToolMenus::UnregisterOwner(this);
		}
		if (TSharedPtr<SWindow> Window = ResultWindow.Pin())
		{
			Window->RequestDestroyWindow();
		}
	}

private:
	FDelegateHandle InitCompleteHandle;
	TWeakPtr<SWindow> ResultWindow;
	TWeakPtr<SNameSpellCheckPanel> ResultPanel;

	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		FToolMenuSection& Section = Menu->FindOrAddSection(TEXT("CrabGameTools"), LOCTEXT("SectionName", "CrabGame"));
		Section.AddMenuEntry(
			TEXT("NameSpellCheck"),
			LOCTEXT("MenuLabel", "Yazim Kontrolu"),
			LOCTEXT("MenuTip", "Asset ve Blueprint isimlerindeki yazim hatalarini bul ve duzelt"),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateRaw(this, &FNameSpellCheckModule::OpenWindow)));
	}

	void AskOnStartup()
	{
		const EAppReturnType::Type Answer = FMessageDialog::Open(EAppMsgType::YesNo,
			LOCTEXT("AskScan", "Asset ve Blueprint isimlerinde yazim kontrolu yapilsin mi?\n\n(Istedigin zaman Tools > Yazim Kontrolu ile de acabilirsin.)"),
			LOCTEXT("AskScanTitle", "Yazim Kontrolu"));
		if (Answer == EAppReturnType::Yes)
		{
			OpenWindow();
		}
	}

	void OpenWindow()
	{
		if (!NameSpellCheck::IsAvailable())
		{
			FMessageDialog::Open(EAppMsgType::Ok,
				LOCTEXT("NoChecker", "Windows'ta Ingilizce yazim denetleyicisi bulunamadi.\nAyarlar > Zaman ve Dil > Dil kismindan English (United States) ekleyebilirsin."),
				LOCTEXT("NoCheckerTitle", "Yazim Kontrolu"));
			return;
		}

		// Already open: bring it forward and scan again.
		if (TSharedPtr<SWindow> Existing = ResultWindow.Pin())
		{
			Existing->BringToFront();
			if (TSharedPtr<SNameSpellCheckPanel> Panel = ResultPanel.Pin())
			{
				Panel->Rescan();
			}
			return;
		}

		TSharedPtr<SNameSpellCheckPanel> Panel;
		TSharedRef<SWindow> Window = SNew(SWindow)
			.Title(LOCTEXT("WindowTitle", "Yazim Kontrolu"))
			.ClientSize(FVector2D(1200.f, 640.f))
			.SupportsMaximize(true)
			.SupportsMinimize(true)
			[
				SAssignNew(Panel, SNameSpellCheckPanel)
			];

		ResultWindow = Window;
		ResultPanel = Panel;
		FSlateApplication::Get().AddWindow(Window);
	}
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FNameSpellCheckModule, NameSpellCheck)

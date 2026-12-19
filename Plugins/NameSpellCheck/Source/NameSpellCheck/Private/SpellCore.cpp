#include "SpellCore.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Engine/Blueprint.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SCS_Node.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CustomEvent.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/Kismet2NameValidators.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/PackageName.h"
#include "Misc/ScopedSlowTask.h"
#include "ScopedTransaction.h"
#include "UObject/ObjectRedirector.h"
#include "Microsoft/COMPointer.h"

#include "Windows/AllowWindowsPlatformTypes.h"
#include <spellcheck.h>
#include "Windows/HideWindowsPlatformTypes.h"

#define LOCTEXT_NAMESPACE "NameSpellCheck"

DEFINE_LOG_CATEGORY_STATIC(LogNameSpellCheck, Log, All);

FText FSpellIssue::KindText() const
{
	switch (Kind)
	{
	case ESpellIssueKind::Asset:             return LOCTEXT("KindAsset", "Asset");
	case ESpellIssueKind::Variable:          return LOCTEXT("KindVariable", "Degisken");
	case ESpellIssueKind::Dispatcher:        return LOCTEXT("KindDispatcher", "Event Dispatcher");
	case ESpellIssueKind::Function:          return LOCTEXT("KindFunction", "Fonksiyon");
	case ESpellIssueKind::Macro:             return LOCTEXT("KindMacro", "Macro");
	case ESpellIssueKind::CustomEvent:       return LOCTEXT("KindCustomEvent", "Custom Event");
	case ESpellIssueKind::Component:         return LOCTEXT("KindComponent", "Component");
	case ESpellIssueKind::InterfaceFunction: return LOCTEXT("KindInterface", "Interface Fonksiyonu");
	}
	return FText::GetEmpty();
}

namespace
{
	// ---------------------------------------------------------------- Windows spell checker

	class FWinSpellChecker
	{
	public:
		FWinSpellChecker()
		{
			bComInitialized = SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));

			TComPtr<ISpellCheckerFactory> Factory;
			if (FAILED(::CoCreateInstance(__uuidof(SpellCheckerFactory), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Factory))))
			{
				return;
			}
			Create(Factory, L"en-US", English);
			// Turkish is accepted too, so Turkish words in names are not reported.
			Create(Factory, L"tr-TR", Turkish);
		}

		~FWinSpellChecker()
		{
			English.Reset();
			Turkish.Reset();
			if (bComInitialized)
			{
				::CoUninitialize();
			}
		}

		bool IsValid() const { return English.IsValid(); }

		bool IsCorrect(const FString& Word)
		{
			if (const bool* Cached = CorrectCache.Find(Word))
			{
				return *Cached;
			}
			const bool bCorrect = IsCorrectIn(English, Word) || (Turkish.IsValid() && IsCorrectIn(Turkish, Word));
			CorrectCache.Add(Word, bCorrect);
			return bCorrect;
		}

		const TArray<FString>& Suggest(const FString& Word)
		{
			if (const TArray<FString>* Cached = SuggestCache.Find(Word))
			{
				return *Cached;
			}

			TArray<FString> Result;
			TComPtr<IEnumString> Enum;
			if (SUCCEEDED(English->Suggest(*Word, &Enum)) && Enum.IsValid())
			{
				LPOLESTR Str = nullptr;
				ULONG Fetched = 0;
				while (Enum->Next(1, &Str, &Fetched) == S_OK && Str)
				{
					Result.Add(FString(Str));
					::CoTaskMemFree(Str);
					Str = nullptr;
				}
			}
			return SuggestCache.Add(Word, MoveTemp(Result));
		}

	private:
		static void Create(const TComPtr<ISpellCheckerFactory>& Factory, const wchar_t* Lang, TComPtr<ISpellChecker>& Out)
		{
			BOOL bSupported = 0;
			if (SUCCEEDED(Factory->IsSupported(Lang, &bSupported)) && bSupported)
			{
				Factory->CreateSpellChecker(Lang, &Out);
			}
		}

		static bool IsCorrectIn(const TComPtr<ISpellChecker>& Checker, const FString& Word)
		{
			TComPtr<IEnumSpellingError> Errors;
			if (FAILED(Checker->Check(*Word, &Errors)) || !Errors.IsValid())
			{
				return true; // Cannot tell -> do not report.
			}
			TComPtr<ISpellingError> Error;
			return Errors->Next(&Error) != S_OK;
		}

		bool bComInitialized = false;
		TComPtr<ISpellChecker> English;
		TComPtr<ISpellChecker> Turkish;
		TMap<FString, bool> CorrectCache;
		TMap<FString, TArray<FString>> SuggestCache;
	};

	// ---------------------------------------------------------------- ignore list

	struct FIgnoreList
	{
		TSet<FString> Words;          // lower case
		TArray<FString> Folders;      // e.g. /Game/Variants

		bool IsFolderIgnored(const FString& PackagePath) const
		{
			for (const FString& Folder : Folders)
			{
				if (PackagePath == Folder || PackagePath.StartsWith(Folder + TEXT("/")))
				{
					return true;
				}
			}
			return false;
		}
	};

	// Game-dev words a normal dictionary does not know.
	const TCHAR* const BuiltInWords[] = {
		TEXT("anim"), TEXT("anims"), TEXT("niagara"), TEXT("bool"), TEXT("enum"), TEXT("struct"), TEXT("config"),
		TEXT("prefab"), TEXT("prefabs"), TEXT("respawn"), TEXT("spawner"), TEXT("hitbox"), TEXT("hurtbox"),
		TEXT("gameplay"), TEXT("gamemode"), TEXT("gamestate"), TEXT("playerstate"), TEXT("ragdoll"), TEXT("skybox"),
		TEXT("navmesh"), TEXT("lerp"), TEXT("interp"), TEXT("async"), TEXT("tooltip"), TEXT("cooldown"),
		TEXT("minimap"), TEXT("metahuman"), TEXT("mannequin"), TEXT("emissive"), TEXT("albedo"), TEXT("texel"),
		TEXT("lightmap"), TEXT("cubemap"), TEXT("postprocess"), TEXT("flipbook"), TEXT("init"), TEXT("param"),
		TEXT("params"), TEXT("temp"), TEXT("debug"), TEXT("widget"), TEXT("widgets"), TEXT("material"),
		TEXT("unreal"), TEXT("blueprint"), TEXT("crab"), TEXT("possessable"), TEXT("interactable"),
		TEXT("interactables"), TEXT("pickup"), TEXT("pickups"), TEXT("checkpoint"), TEXT("teleport"),
	};

	const TCHAR* const DefaultIgnoreFile =
		TEXT("# Name Spell Check - yoksayilan kelimeler ve klasorler\n")
		TEXT("# Her satira bir kelime (buyuk/kucuk harf fark etmez).\n")
		TEXT("# /Game ile baslayan satirlar taranmayacak klasorlerdir.\n")
		TEXT("/Game/Variants\n")
		TEXT("/Game/__ExternalActors__\n")
		TEXT("/Game/__ExternalObjects__\n")
		TEXT("/Game/ActiveLevel/ModelsAssets\n");

	FIgnoreList LoadIgnoreList()
	{
		FIgnoreList List;
		for (const TCHAR* Word : BuiltInWords)
		{
			List.Words.Add(Word);
		}

		const FString Path = NameSpellCheck::IgnoreFilePath();
		if (!FPaths::FileExists(Path))
		{
			FFileHelper::SaveStringToFile(DefaultIgnoreFile, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}

		TArray<FString> Lines;
		FFileHelper::LoadFileToStringArray(Lines, *Path);
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.IsEmpty() || Line.StartsWith(TEXT("#")))
			{
				continue;
			}
			if (Line.StartsWith(TEXT("/")))
			{
				Line.RemoveFromEnd(TEXT("/"));
				List.Folders.Add(Line);
			}
			else
			{
				List.Words.Add(Line.ToLower());
			}
		}
		return List;
	}

	// ---------------------------------------------------------------- name -> words

	struct FToken
	{
		int32 Start;
		int32 Len;
	};

	int32 CharKind(TCHAR C)
	{
		if (FChar::IsUpper(C)) return 1;
		if (FChar::IsLower(C)) return 2;
		if (FChar::IsDigit(C)) return 3;
		return 0; // separator: _ - space . etc.
	}

	/** "BP_DoorButton2" -> BP, Door, Button, 2.  "HUDWidget" -> HUD, Widget. */
	void Tokenize(const FString& Name, TArray<FToken>& Out)
	{
		int32 Start = INDEX_NONE;
		auto Flush = [&](int32 End)
		{
			if (Start != INDEX_NONE && End > Start)
			{
				Out.Add({ Start, End - Start });
			}
			Start = INDEX_NONE;
		};

		for (int32 i = 0; i < Name.Len(); ++i)
		{
			const int32 Kind = CharKind(Name[i]);
			if (Kind == 0)
			{
				Flush(i);
				continue;
			}
			if (Start == INDEX_NONE)
			{
				Start = i;
				continue;
			}

			const int32 Prev = CharKind(Name[i - 1]);
			if ((Kind == 3) != (Prev == 3) || (Kind == 1 && Prev == 2))
			{
				// letter<->digit, or lower->Upper ("doorButton")
				Flush(i);
				Start = i;
			}
			else if (Kind == 2 && Prev == 1 && i - 1 > Start)
			{
				// "HUDWidget": the last capital starts the next word
				Flush(i - 1);
				Start = i - 1;
			}
		}
		Flush(Name.Len());
	}

	bool ShouldCheck(const FString& Word, const FIgnoreList& Ignore)
	{
		if (Word.Len() < 4)
		{
			return false; // BP, BPI, SM, Mat, ...
		}
		bool bAllUpper = true;
		for (TCHAR C : Word)
		{
			if (!FChar::IsAlpha(C))
			{
				return false;
			}
			bAllUpper &= FChar::IsUpper(C);
		}
		if (bAllUpper)
		{
			return false; // acronym: HUD, NPC, ...
		}
		return !Ignore.Words.Contains(Word.ToLower());
	}

	FString Capitalized(const FString& Word)
	{
		FString Result = Word.ToLower();
		if (Result.Len() > 0)
		{
			Result[0] = FChar::ToUpper(Result[0]);
		}
		return Result;
	}

	/** Gives the suggestion the same casing style as the word it replaces. */
	FString MatchCase(const FString& Suggestion, const FString& Original)
	{
		const bool bOriginalLower = Original.Len() > 0 && FChar::IsLower(Original[0]);
		return bOriginalLower ? Suggestion.ToLower() : Capitalized(Suggestion);
	}

	// ---------------------------------------------------------------- scanning

	struct FScanContext
	{
		FWinSpellChecker& Spell;
		const FIgnoreList& Ignore;
		TArray<FSpellIssue>& Issues;
	};

	void CheckName(FScanContext& Ctx, const FString& Name, ESpellIssueKind Kind, const FAssetData& Asset)
	{
		TArray<FToken> Tokens;
		Tokenize(Name, Tokens);

		for (const FToken& Token : Tokens)
		{
			const FString Word = Name.Mid(Token.Start, Token.Len);
			if (!ShouldCheck(Word, Ctx.Ignore) || Ctx.Spell.IsCorrect(Capitalized(Word)))
			{
				continue;
			}

			FSpellIssue& Issue = Ctx.Issues.AddDefaulted_GetRef();
			Issue.Kind = Kind;
			Issue.AssetPath = Asset.GetSoftObjectPath();
			Issue.OwnerLabel = Asset.AssetName.ToString();
			Issue.Name = Name;
			Issue.BadWord = Word;

			for (const FString& Suggestion : Ctx.Spell.Suggest(Capitalized(Word)))
			{
				bool bLettersOnly = Suggestion.Len() > 0;
				for (TCHAR C : Suggestion)
				{
					bLettersOnly &= FChar::IsAlpha(C);
				}
				if (!bLettersOnly || Suggestion.Equals(Word, ESearchCase::IgnoreCase))
				{
					continue;
				}

				Issue.Suggestions.AddUnique(Name.Left(Token.Start) + MatchCase(Suggestion, Word) + Name.Mid(Token.Start + Token.Len));
				if (Issue.Suggestions.Num() >= 5)
				{
					break;
				}
			}
		}
	}

	void ScanBlueprint(FScanContext& Ctx, UBlueprint* BP, const FAssetData& Asset)
	{
		const bool bInterface = BP->BlueprintType == BPTYPE_Interface;

		for (const FBPVariableDescription& Var : BP->NewVariables)
		{
			const bool bDispatcher = Var.VarType.PinCategory == UEdGraphSchema_K2::PC_MCDelegate;
			CheckName(Ctx, Var.VarName.ToString(), bDispatcher ? ESpellIssueKind::Dispatcher : ESpellIssueKind::Variable, Asset);
		}

		for (UEdGraph* Graph : BP->FunctionGraphs)
		{
			if (!Graph || Graph->GetFName() == UEdGraphSchema_K2::FN_UserConstructionScript)
			{
				continue;
			}
			// Overrides of parent functions keep the parent's name; not ours to rename.
			if (BP->ParentClass && BP->ParentClass->FindFunctionByName(Graph->GetFName()))
			{
				continue;
			}
			CheckName(Ctx, Graph->GetName(), bInterface ? ESpellIssueKind::InterfaceFunction : ESpellIssueKind::Function, Asset);
		}

		for (UEdGraph* Graph : BP->MacroGraphs)
		{
			if (Graph)
			{
				CheckName(Ctx, Graph->GetName(), ESpellIssueKind::Macro, Asset);
			}
		}

		for (UEdGraph* Graph : BP->UbergraphPages)
		{
			if (!Graph)
			{
				continue;
			}
			TArray<UK2Node_CustomEvent*> Events;
			Graph->GetNodesOfClass(Events);
			for (UK2Node_CustomEvent* Event : Events)
			{
				if (Event && !Event->IsOverride())
				{
					CheckName(Ctx, Event->CustomFunctionName.ToString(), ESpellIssueKind::CustomEvent, Asset);
				}
			}
		}

		if (BP->SimpleConstructionScript)
		{
			for (USCS_Node* Node : BP->SimpleConstructionScript->GetAllNodes())
			{
				if (Node)
				{
					CheckName(Ctx, Node->GetVariableName().ToString(), ESpellIssueKind::Component, Asset);
				}
			}
		}
	}

	UEdGraph* FindGraph(const TArray<TObjectPtr<UEdGraph>>& Graphs, const FString& Name)
	{
		for (UEdGraph* Graph : Graphs)
		{
			if (Graph && Graph->GetName() == Name)
			{
				return Graph;
			}
		}
		return nullptr;
	}
}

namespace NameSpellCheck
{
	FString IgnoreFilePath()
	{
		return FPaths::Combine(FPaths::ProjectConfigDir(), TEXT("NameSpellCheckIgnore.txt"));
	}

	bool IsAvailable()
	{
		FWinSpellChecker Spell;
		return Spell.IsValid();
	}

	TArray<FSpellIssue> ScanProject()
	{
		TArray<FSpellIssue> Issues;

		FWinSpellChecker Spell;
		if (!Spell.IsValid())
		{
			UE_LOG(LogNameSpellCheck, Warning, TEXT("Windows English spell checker is not available."));
			return Issues;
		}
		const FIgnoreList Ignore = LoadIgnoreList();

		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.SearchAllAssets(true);

		FARFilter Filter;
		Filter.PackagePaths.Add(TEXT("/Game"));
		Filter.bRecursivePaths = true;
		TArray<FAssetData> Assets;
		Registry.GetAssets(Filter, Assets);

		Assets.RemoveAll([&Ignore](const FAssetData& Asset)
		{
			return Asset.AssetClassPath == UObjectRedirector::StaticClass()->GetClassPathName()
				|| Ignore.IsFolderIgnored(Asset.PackagePath.ToString());
		});

		FScanContext Ctx{ Spell, Ignore, Issues };

		FScopedSlowTask Task(Assets.Num(), LOCTEXT("Scanning", "Yazim kontrolu yapiliyor..."));
		Task.MakeDialog(/*bShowCancelButton*/ true);

		for (const FAssetData& Asset : Assets)
		{
			Task.EnterProgressFrame(1.f, FText::FromName(Asset.AssetName));
			if (Task.ShouldCancel())
			{
				break;
			}

			CheckName(Ctx, Asset.AssetName.ToString(), ESpellIssueKind::Asset, Asset);

			if (Asset.IsInstanceOf(UBlueprint::StaticClass()))
			{
				if (UBlueprint* BP = Cast<UBlueprint>(Asset.GetAsset()))
				{
					ScanBlueprint(Ctx, BP, Asset);
				}
			}
		}

		UE_LOG(LogNameSpellCheck, Log, TEXT("Scanned %d assets, %d possible typos."), Assets.Num(), Issues.Num());
		return Issues;
	}

	bool ApplyFix(const FSpellIssue& Issue, const FString& InNewName, FText& OutError)
	{
		const FString NewName = InNewName.TrimStartAndEnd();
		if (NewName.IsEmpty() || NewName == Issue.Name)
		{
			OutError = LOCTEXT("SameName", "Yeni isim bos ya da eskisiyle ayni.");
			return false;
		}
		if (!Issue.CanAutoFix())
		{
			OutError = LOCTEXT("NoAutoFix", "Bu tur isim otomatik degistirilmiyor; diger Blueprint'leri bozabilir. Elle degistir.");
			return false;
		}
		FText Reason;
		if (!FName::IsValidXName(NewName, INVALID_OBJECTNAME_CHARACTERS, &Reason))
		{
			OutError = Reason;
			return false;
		}

		UObject* Object = Issue.AssetPath.TryLoad();
		if (!Object)
		{
			OutError = LOCTEXT("LoadFailed", "Asset yuklenemedi. Silinmis ya da tasinmis olabilir; yeniden tara.");
			return false;
		}

		if (Issue.Kind == ESpellIssueKind::Asset)
		{
			const FString PackagePath = FPackageName::GetLongPackagePath(Object->GetOutermost()->GetName());
			const FSoftObjectPath NewPath(PackagePath / NewName + TEXT(".") + NewName);

			IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			if (Registry.GetAssetByObjectPath(NewPath).IsValid())
			{
				OutError = LOCTEXT("AssetExists", "Bu isimde bir asset zaten var.");
				return false;
			}

			// RenameAssets fixes every reference and leaves a redirector behind.
			IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
			TArray<FAssetRenameData> Renames;
			Renames.Emplace(Object, PackagePath, NewName);
			if (!AssetTools.RenameAssets(Renames))
			{
				OutError = LOCTEXT("RenameFailed", "Asset yeniden adlandirilamadi. Output Log'a bak.");
				return false;
			}
			return true;
		}

		UBlueprint* BP = Cast<UBlueprint>(Object);
		if (!BP)
		{
			OutError = LOCTEXT("NotBlueprint", "Blueprint bulunamadi.");
			return false;
		}

		FKismetNameValidator Validator(BP);
		if (Validator.IsValid(NewName, false) != EValidatorResult::Ok)
		{
			OutError = LOCTEXT("NameTaken", "Bu isim Blueprint'te zaten kullaniliyor ya da gecersiz.");
			return false;
		}

		const FScopedTransaction Transaction(LOCTEXT("FixTypo", "Yazim hatasi duzelt"));
		BP->Modify();
		bool bDone = false;

		switch (Issue.Kind)
		{
		case ESpellIssueKind::Variable:
			if (FBlueprintEditorUtils::FindNewVariableIndex(BP, FName(*Issue.Name)) != INDEX_NONE)
			{
				FBlueprintEditorUtils::RenameMemberVariable(BP, FName(*Issue.Name), FName(*NewName));
				bDone = true;
			}
			break;

		case ESpellIssueKind::Function:
		case ESpellIssueKind::Macro:
			if (UEdGraph* Graph = FindGraph(Issue.Kind == ESpellIssueKind::Function ? BP->FunctionGraphs : BP->MacroGraphs, Issue.Name))
			{
				FBlueprintEditorUtils::RenameGraph(Graph, NewName);
				bDone = true;
			}
			break;

		case ESpellIssueKind::CustomEvent:
			for (UEdGraph* Graph : BP->UbergraphPages)
			{
				TArray<UK2Node_CustomEvent*> Events;
				if (Graph)
				{
					Graph->GetNodesOfClass(Events);
				}
				for (UK2Node_CustomEvent* Event : Events)
				{
					if (Event && Event->CustomFunctionName.ToString() == Issue.Name)
					{
						Event->Modify();
						Event->OnRenameNode(NewName);
						bDone = true;
					}
				}
			}
			break;

		case ESpellIssueKind::Component:
			if (BP->SimpleConstructionScript)
			{
				if (USCS_Node* Node = BP->SimpleConstructionScript->FindSCSNode(FName(*Issue.Name)))
				{
					FBlueprintEditorUtils::RenameComponentMemberVariable(BP, Node, FName(*NewName));
					bDone = true;
				}
			}
			break;

		default:
			break;
		}

		if (!bDone)
		{
			OutError = LOCTEXT("MemberGone", "Isim Blueprint'te bulunamadi. Zaten degismis olabilir; yeniden tara.");
			return false;
		}

		FKismetEditorUtilities::CompileBlueprint(BP);
		BP->MarkPackageDirty();
		return true;
	}

	void AddIgnoredWord(const FString& Word)
	{
		const FString Path = IgnoreFilePath();
		FString Content;
		FFileHelper::LoadFileToString(Content, *Path);
		if (!Content.IsEmpty() && !Content.EndsWith(TEXT("\n")))
		{
			Content += TEXT("\n");
		}
		Content += Word.ToLower() + TEXT("\n");
		FFileHelper::SaveStringToFile(Content, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
}

#undef LOCTEXT_NAMESPACE

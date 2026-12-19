#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"

enum class ESpellIssueKind : uint8
{
	Asset,
	Variable,
	Dispatcher,
	Function,
	Macro,
	CustomEvent,
	Component,
	InterfaceFunction,
};

struct FSpellIssue
{
	ESpellIssueKind Kind = ESpellIssueKind::Asset;

	/** Asset that owns the name (the asset itself, or the Blueprint the member lives in). */
	FSoftObjectPath AssetPath;

	/** Short asset name shown in the list, e.g. BP_DoorButton. */
	FString OwnerLabel;

	/** Full current name, e.g. BP_Intracteable or InsideShere. */
	FString Name;

	/** The misspelled word exactly as it appears inside Name. */
	FString BadWord;

	/** Whole-name suggestions, best first, e.g. BP_Interactable. */
	TArray<FString> Suggestions;

	/** Renaming these automatically could break other Blueprints, so they are list-only. */
	bool CanAutoFix() const
	{
		return Kind != ESpellIssueKind::InterfaceFunction && Kind != ESpellIssueKind::Dispatcher;
	}

	FText KindText() const;
};

namespace NameSpellCheck
{
	/** True when Windows has an English spell checker available. */
	bool IsAvailable();

	/** Scans /Game (minus ignored folders). Shows a progress dialog; loads Blueprints. */
	TArray<FSpellIssue> ScanProject();

	/** Renames the asset / Blueprint member. Blueprints are recompiled and left dirty (not saved). */
	bool ApplyFix(const FSpellIssue& Issue, const FString& NewName, FText& OutError);

	/** Adds a word to Config/NameSpellCheckIgnore.txt (shared through git). */
	void AddIgnoredWord(const FString& Word);

	/** Path of the shared ignore file. */
	FString IgnoreFilePath();
}

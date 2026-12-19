#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"
#include "SpellCore.h"

/** One line in the result list. */
struct FSpellRow
{
	FSpellIssue Issue;
	FString NewName;
	FText Status;
	bool bClosed = false; // fixed, ignored, or made stale by another fix
};

/** Result list: kind | asset | name | wrong word | new name (+suggestions) | Fix / Ignore / Open. */
class SNameSpellCheckPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SNameSpellCheckPanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Runs a full scan and refreshes the list. */
	void Rescan();

	FReply OnFix(TSharedPtr<FSpellRow> Row);
	FReply OnIgnore(TSharedPtr<FSpellRow> Row);
	FReply OnOpen(TSharedPtr<FSpellRow> Row);

private:
	TSharedRef<ITableRow> GenerateRow(TSharedPtr<FSpellRow> Row, const TSharedRef<STableViewBase>& Owner);
	FText GetSummary() const;

	TArray<TSharedPtr<FSpellRow>> Rows;
	TSharedPtr<SListView<TSharedPtr<FSpellRow>>> ListView;
};

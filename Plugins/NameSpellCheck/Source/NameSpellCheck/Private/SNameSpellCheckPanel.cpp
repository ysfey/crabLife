#include "SNameSpellCheckPanel.h"

#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Misc/MessageDialog.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SHeaderRow.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "NameSpellCheck"

namespace SpellColumns
{
	static const FName Kind(TEXT("Kind"));
	static const FName Owner(TEXT("Owner"));
	static const FName Name(TEXT("Name"));
	static const FName Word(TEXT("Word"));
	static const FName NewName(TEXT("NewName"));
	static const FName Actions(TEXT("Actions"));
}

class SSpellIssueRow : public SMultiColumnTableRow<TSharedPtr<FSpellRow>>
{
public:
	SLATE_BEGIN_ARGS(SSpellIssueRow) {}
		SLATE_ARGUMENT(TSharedPtr<FSpellRow>, Row)
		SLATE_ARGUMENT(TWeakPtr<SNameSpellCheckPanel>, Panel)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& Owner)
	{
		Row = InArgs._Row;
		Panel = InArgs._Panel;
		SMultiColumnTableRow<TSharedPtr<FSpellRow>>::Construct(FSuperRowType::FArguments().Padding(FMargin(2.f, 3.f)), Owner);
	}

	virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& Column) override
	{
		const FSpellIssue& Issue = Row->Issue;

		if (Column == SpellColumns::Kind)
		{
			return SNew(STextBlock).Text(Issue.KindText());
		}
		if (Column == SpellColumns::Owner)
		{
			return SNew(STextBlock).Text(FText::FromString(Issue.OwnerLabel)).ToolTipText(FText::FromString(Issue.AssetPath.ToString()));
		}
		if (Column == SpellColumns::Name)
		{
			return SNew(STextBlock).Text(FText::FromString(Issue.Name));
		}
		if (Column == SpellColumns::Word)
		{
			return SNew(STextBlock)
				.Text(FText::FromString(Issue.BadWord))
				.ColorAndOpacity(FLinearColor(1.f, 0.35f, 0.3f));
		}
		if (Column == SpellColumns::NewName)
		{
			return BuildNewNameCell();
		}
		if (Column == SpellColumns::Actions)
		{
			return BuildActionsCell();
		}
		return SNullWidget::NullWidget;
	}

private:
	TSharedRef<SWidget> BuildNewNameCell()
	{
		TSharedPtr<FSpellRow> Item = Row;
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f)
			[
				SNew(SEditableTextBox)
				.Text_Lambda([Item]() { return FText::FromString(Item->NewName); })
				.OnTextChanged_Lambda([Item](const FText& Text) { Item->NewName = Text.ToString(); })
				.IsEnabled_Lambda([Item]() { return !Item->bClosed && Item->Issue.CanAutoFix(); })
				.HintText(LOCTEXT("NoSuggestion", "oneri yok, kendin yaz"))
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f, 0.f)
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([Item]() { return !Item->bClosed && Item->Issue.Suggestions.Num() > 0; })
				.ToolTipText(LOCTEXT("Suggestions", "Diger oneriler"))
				.OnGetMenuContent_Lambda([Item]()
				{
					FMenuBuilder Menu(/*bShouldCloseWindowAfterMenuSelection*/ true, nullptr);
					for (const FString& Suggestion : Item->Issue.Suggestions)
					{
						Menu.AddMenuEntry(FText::FromString(Suggestion), FText::GetEmpty(), FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([Item, Suggestion]() { Item->NewName = Suggestion; })));
					}
					return Menu.MakeWidget();
				})
			];
	}

	TSharedRef<SWidget> BuildActionsCell()
	{
		TSharedPtr<FSpellRow> Item = Row;
		TWeakPtr<SNameSpellCheckPanel> WeakPanel = Panel;

		auto Call = [WeakPanel, Item](FReply (SNameSpellCheckPanel::*Fn)(TSharedPtr<FSpellRow>))
		{
			TSharedPtr<SNameSpellCheckPanel> Pinned = WeakPanel.Pin();
			return Pinned.IsValid() ? ((*Pinned).*Fn)(Item) : FReply::Handled();
		};

		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(1.f, 0.f)
			[
				SNew(SButton)
				.Text(LOCTEXT("Fix", "Duzelt"))
				.ToolTipText_Lambda([Item]()
				{
					return Item->Issue.CanAutoFix()
						? LOCTEXT("FixTip", "Ismi degistir; referanslar otomatik guncellenir")
						: LOCTEXT("FixTipNo", "Bu tur isim baska Blueprint'leri bozabilecegi icin elle degistirilmeli");
				})
				.IsEnabled_Lambda([Item]() { return !Item->bClosed && Item->Issue.CanAutoFix() && !Item->NewName.IsEmpty(); })
				.OnClicked_Lambda([Call]() { return Call(&SNameSpellCheckPanel::OnFix); })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(1.f, 0.f)
			[
				SNew(SButton)
				.Text(LOCTEXT("Ignore", "Yoksay"))
				.ToolTipText(LOCTEXT("IgnoreTip", "Bu kelimeyi takim sozlugune ekle (Config/NameSpellCheckIgnore.txt)"))
				.IsEnabled_Lambda([Item]() { return !Item->bClosed; })
				.OnClicked_Lambda([Call]() { return Call(&SNameSpellCheckPanel::OnIgnore); })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(1.f, 0.f)
			[
				SNew(SButton)
				.Text(LOCTEXT("Open", "Ac"))
				.OnClicked_Lambda([Call]() { return Call(&SNameSpellCheckPanel::OnOpen); })
			]
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(6.f, 0.f)
			[
				SNew(STextBlock).Text_Lambda([Item]() { return Item->Status; })
			];
	}

	TSharedPtr<FSpellRow> Row;
	TWeakPtr<SNameSpellCheckPanel> Panel;
};

void SNameSpellCheckPanel::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(8.f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
				[
					SNew(STextBlock).Text(this, &SNameSpellCheckPanel::GetSummary)
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("Rescan", "Yeniden Tara"))
					.OnClicked_Lambda([this]() { Rescan(); return FReply::Handled(); })
				]
			]
			+ SVerticalBox::Slot().FillHeight(1.f)
			[
				SAssignNew(ListView, SListView<TSharedPtr<FSpellRow>>)
				.ListItemsSource(&Rows)
				.SelectionMode(ESelectionMode::None)
				.OnGenerateRow(this, &SNameSpellCheckPanel::GenerateRow)
				.HeaderRow
				(
					SNew(SHeaderRow)
					+ SHeaderRow::Column(SpellColumns::Kind).DefaultLabel(LOCTEXT("ColKind", "Tur")).FillWidth(0.11f)
					+ SHeaderRow::Column(SpellColumns::Owner).DefaultLabel(LOCTEXT("ColOwner", "Asset")).FillWidth(0.15f)
					+ SHeaderRow::Column(SpellColumns::Name).DefaultLabel(LOCTEXT("ColName", "Isim")).FillWidth(0.17f)
					+ SHeaderRow::Column(SpellColumns::Word).DefaultLabel(LOCTEXT("ColWord", "Hatali Kelime")).FillWidth(0.10f)
					+ SHeaderRow::Column(SpellColumns::NewName).DefaultLabel(LOCTEXT("ColNew", "Yeni Isim")).FillWidth(0.20f)
					+ SHeaderRow::Column(SpellColumns::Actions).DefaultLabel(FText::GetEmpty()).FillWidth(0.27f)
				)
			]
		]
	];

	Rescan();
}

void SNameSpellCheckPanel::Rescan()
{
	Rows.Reset();
	for (FSpellIssue& Issue : NameSpellCheck::ScanProject())
	{
		TSharedPtr<FSpellRow> Row = MakeShared<FSpellRow>();
		Row->NewName = Issue.Suggestions.Num() > 0 ? Issue.Suggestions[0] : FString();
		Row->Issue = MoveTemp(Issue);
		if (!Row->Issue.CanAutoFix())
		{
			Row->Status = LOCTEXT("ManualOnly", "Elle duzeltilmeli");
		}
		Rows.Add(Row);
	}
	if (ListView.IsValid())
	{
		ListView->RequestListRefresh();
	}
}

TSharedRef<ITableRow> SNameSpellCheckPanel::GenerateRow(TSharedPtr<FSpellRow> Row, const TSharedRef<STableViewBase>& Owner)
{
	return SNew(SSpellIssueRow, Owner)
		.Row(Row)
		.Panel(StaticCastSharedRef<SNameSpellCheckPanel>(AsShared()));
}

FText SNameSpellCheckPanel::GetSummary() const
{
	int32 Open = 0;
	for (const TSharedPtr<FSpellRow>& Row : Rows)
	{
		Open += Row->bClosed ? 0 : 1;
	}
	if (Rows.Num() == 0)
	{
		return LOCTEXT("NoIssues", "Yazim hatasi bulunamadi.");
	}
	return FText::Format(LOCTEXT("Summary", "{0} olasi yazim hatasi ({1} acik). Duzeltilen Blueprint'leri kaydetmeyi unutma."),
		FText::AsNumber(Rows.Num()), FText::AsNumber(Open));
}

FReply SNameSpellCheckPanel::OnFix(TSharedPtr<FSpellRow> Row)
{
	FText Error;
	if (!NameSpellCheck::ApplyFix(Row->Issue, Row->NewName, Error))
	{
		FMessageDialog::Open(EAppMsgType::Ok, Error, LOCTEXT("FixFailedTitle", "Duzeltilemedi"));
		return FReply::Handled();
	}

	Row->bClosed = true;
	Row->Status = FText::Format(LOCTEXT("Fixed", "Duzeltildi -> {0}"), FText::FromString(Row->NewName));

	// Other typos inside the same name now point at a name that no longer exists.
	for (const TSharedPtr<FSpellRow>& Other : Rows)
	{
		if (Other != Row && !Other->bClosed && Other->Issue.Kind == Row->Issue.Kind
			&& Other->Issue.AssetPath == Row->Issue.AssetPath && Other->Issue.Name == Row->Issue.Name)
		{
			Other->bClosed = true;
			Other->Status = LOCTEXT("Stale", "Isim degisti, yeniden tara");
		}
	}
	return FReply::Handled();
}

FReply SNameSpellCheckPanel::OnIgnore(TSharedPtr<FSpellRow> Row)
{
	const FString Word = Row->Issue.BadWord;
	NameSpellCheck::AddIgnoredWord(Word);

	for (const TSharedPtr<FSpellRow>& Other : Rows)
	{
		if (!Other->bClosed && Other->Issue.BadWord.Equals(Word, ESearchCase::IgnoreCase))
		{
			Other->bClosed = true;
			Other->Status = LOCTEXT("Ignored", "Yoksayildi");
		}
	}
	return FReply::Handled();
}

FReply SNameSpellCheckPanel::OnOpen(TSharedPtr<FSpellRow> Row)
{
	if (UObject* Object = Row->Issue.AssetPath.TryLoad())
	{
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Object);
	}
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE

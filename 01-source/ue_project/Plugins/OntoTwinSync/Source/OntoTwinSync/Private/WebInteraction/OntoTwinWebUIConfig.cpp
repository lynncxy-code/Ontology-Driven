#include "WebInteraction/OntoTwinWebUIConfig.h"

#include "HAL/FileManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"

namespace OntoTwinWebUIConfig
{
namespace
{
constexpr const TCHAR* WebUISettingsSection = TEXT("/Script/WebUI.WebInterfaceSettings");
constexpr const TCHAR* ForceDisableKey = TEXT("bForceDisableAcceleratedPaint");
constexpr const TCHAR* LicenseKeyName = TEXT("LicenseKey");
}

bool ApplyUnlicensedDefaultToIniText(const FString& InText, FString& OutText)
{
	const FString NewLine = (InText.Contains(TEXT("\r\n")) || InText.IsEmpty())
		? TEXT("\r\n")
		: TEXT("\n");

	FString Normalized = InText;
	Normalized.ReplaceInline(TEXT("\r\n"), TEXT("\n"), ESearchCase::CaseSensitive);

	TArray<FString> Lines;
	if (!Normalized.IsEmpty())
	{
		Normalized.ParseIntoArray(Lines, TEXT("\n"), false);
	}

	bool bInTargetSection = false;
	int32 FirstSectionIndex = INDEX_NONE;

	for (int32 Index = 0; Index < Lines.Num(); ++Index)
	{
		const FString Trimmed = Lines[Index].TrimStartAndEnd();
		if (Trimmed.IsEmpty() || Trimmed.StartsWith(TEXT(";")) || Trimmed.StartsWith(TEXT("#")))
		{
			continue;
		}

		if (Trimmed.StartsWith(TEXT("[")) && Trimmed.EndsWith(TEXT("]")))
		{
			const FString Section = Trimmed.Mid(1, Trimmed.Len() - 2).TrimStartAndEnd();
			bInTargetSection = Section.Equals(WebUISettingsSection, ESearchCase::IgnoreCase);
			if (bInTargetSection && FirstSectionIndex == INDEX_NONE)
			{
				FirstSectionIndex = Index;
			}
			continue;
		}

		int32 EqualsIndex = INDEX_NONE;
		if (bInTargetSection && Trimmed.FindChar(TEXT('='), EqualsIndex))
		{
			const FString Key = Trimmed.Left(EqualsIndex).TrimStartAndEnd();
			FString Value = Trimmed.Mid(EqualsIndex + 1).TrimStartAndEnd();
			Value.TrimQuotesInline();
			Value.TrimStartAndEndInline();

			if (Key.Equals(ForceDisableKey, ESearchCase::IgnoreCase))
			{
				OutText = InText;
				return false;
			}
			if (Key.Equals(LicenseKeyName, ESearchCase::IgnoreCase) && !Value.IsEmpty())
			{
				OutText = InText;
				return false;
			}
		}
	}

	if (FirstSectionIndex != INDEX_NONE)
	{
		Lines.Insert(TEXT("bForceDisableAcceleratedPaint=True"), FirstSectionIndex + 1);
		OutText = FString::Join(Lines, *NewLine);
		return true;
	}

	if (InText.TrimStartAndEnd().IsEmpty())
	{
		OutText = FString::Printf(
			TEXT("[%s]%sbForceDisableAcceleratedPaint=True%s"),
			WebUISettingsSection,
			*NewLine,
			*NewLine);
		return true;
	}

	FString TrimmedRight = InText;
	while (TrimmedRight.EndsWith(TEXT("\r")) || TrimmedRight.EndsWith(TEXT("\n")))
	{
		TrimmedRight.LeftChopInline(1, EAllowShrinking::No);
	}

	OutText = FString::Printf(
		TEXT("%s%s%s[%s]%sbForceDisableAcceleratedPaint=True%s"),
		*TrimmedRight,
		*NewLine,
		*NewLine,
		WebUISettingsSection,
		*NewLine,
		*NewLine);
	return true;
}

#if WITH_EDITOR
bool EnsureProjectDefaultGameIniConfigured()
{
	if (!GConfig || FPaths::ProjectDir().IsEmpty())
	{
		return false;
	}

	FString ActiveLicenseKey;
	GConfig->GetString(WebUISettingsSection, LicenseKeyName, ActiveLicenseKey, GGameIni);
	ActiveLicenseKey.TrimQuotesInline();
	if (!ActiveLicenseKey.TrimStartAndEnd().IsEmpty())
	{
		return false;
	}

	bool bActiveForceDisable = false;
	const bool bHasActiveSetting = GConfig->GetBool(
		WebUISettingsSection, ForceDisableKey, bActiveForceDisable, GGameIni);
	if (bHasActiveSetting && !bActiveForceDisable)
	{
		return false;
	}

	const FString DefaultGameIniPath = FPaths::ProjectConfigDir() / TEXT("DefaultGame.ini");
	FString ExistingIni;
	if (IFileManager::Get().FileExists(*DefaultGameIniPath))
	{
		if (IFileManager::Get().IsReadOnly(*DefaultGameIniPath))
		{
			return false;
		}
		if (!FFileHelper::LoadFileToString(ExistingIni, *DefaultGameIniPath))
		{
			return false;
		}
	}

	FString UpdatedIni;
	const bool bModifiedDiskIni = ApplyUnlicensedDefaultToIniText(ExistingIni, UpdatedIni);
	if (bModifiedDiskIni)
	{
		if (!FFileHelper::SaveStringToFile(
				UpdatedIni,
				*DefaultGameIniPath,
				FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			return false;
		}
	}

	if (!bHasActiveSetting || bModifiedDiskIni)
	{
		GConfig->SetBool(WebUISettingsSection, ForceDisableKey, true, GGameIni);
		if (UClass* SettingsClass = FindObject<UClass>(nullptr, TEXT("/Script/WebUI.WebInterfaceSettings")))
		{
			if (UObject* DefaultSettings = SettingsClass->GetDefaultObject(false))
			{
				DefaultSettings->ReloadConfig();
			}
		}
	}

	if (bModifiedDiskIni)
	{
		UE_LOG(LogTemp, Log,
			TEXT("[OntoTwinWebUI] 已自动写入 WebUI 免授权默认配置 bForceDisableAcceleratedPaint=True (%s)"),
			*DefaultGameIniPath);
	}
	return bModifiedDiskIni;
}
#endif
}

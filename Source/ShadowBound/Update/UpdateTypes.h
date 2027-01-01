#pragma once

#include "CoreMinimal.h"
#include "UpdateTypes.generated.h"

UENUM(BlueprintType)
enum class EUpdateState : uint8
{
	Idle             UMETA(DisplayName = "Idle"),
	Checking         UMETA(DisplayName = "Checking for Updates"),
	UpToDate         UMETA(DisplayName = "Up to Date"),
	UpdateAvailable  UMETA(DisplayName = "Update Available"),
	Downloading      UMETA(DisplayName = "Downloading"),
	Mounting         UMETA(DisplayName = "Installing Patch"),
	ReadyToRestart   UMETA(DisplayName = "Update Ready"),
	Failed           UMETA(DisplayName = "Update Failed")
};

USTRUCT(BlueprintType)
struct SHADOWBOUND_API FUpdateManifestInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString LatestVersion;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString MinSupportedVersion;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString ContentBuildId;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString DeploymentName;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString PlatformOverride;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	TArray<FString> CdnBaseUrls;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	TArray<int32> ChunkIds;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	bool bForceUpdate = false;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	bool bHasPakPatch = false;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	bool bRequiresStoreUpdate = false;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	float DownloadSizeMB = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString StoreUrl;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FString PublishedAt;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FText ReleaseNotes;
};

USTRUCT(BlueprintType)
struct SHADOWBOUND_API FUpdateProgress
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	int64 BytesDownloaded = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	int64 TotalBytes = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	int32 FilesDownloaded = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	int32 TotalFiles = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	int32 ChunksMounted = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	int32 TotalChunks = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	float Percent = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Update")
	FText StatusText;
};

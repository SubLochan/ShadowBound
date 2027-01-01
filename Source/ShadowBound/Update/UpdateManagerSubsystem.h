#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Interfaces/IHttpRequest.h"
#include "Containers/Ticker.h"
#include "UpdateTypes.h"
#include "UpdateManagerSubsystem.generated.h"

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnUpdateStateChanged, EUpdateState, NewState);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnUpdateAvailable, const FUpdateManifestInfo&, Manifest);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnUpdateProgress, const FUpdateProgress&, Progress);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnUpdateError, const FText&, ErrorMessage);

/**
 * Manages remote version checks, in-game pak patch downloads (ChunkDownloader),
 * store-redirect fallback, and update notification state across all maps.
 *
 * Configured under [ShadowBound.Update] in DefaultGame.ini.
 */
UCLASS()
class SHADOWBOUND_API UUpdateManagerSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	// ---- Delegates ----

	UPROPERTY(BlueprintAssignable, Category = "Update|Events")
	FOnUpdateStateChanged OnUpdateStateChanged;

	UPROPERTY(BlueprintAssignable, Category = "Update|Events")
	FOnUpdateAvailable OnUpdateAvailable;

	UPROPERTY(BlueprintAssignable, Category = "Update|Events")
	FOnUpdateProgress OnUpdateProgress;

	UPROPERTY(BlueprintAssignable, Category = "Update|Events")
	FOnUpdateError OnUpdateError;

	// ---- Actions ----

	/** Queries the configured HTTPS JSON manifest endpoint for a newer version or pak patch. */
	UFUNCTION(BlueprintCallable, Category = "Update")
	void CheckForUpdates(bool bManual = false);

	/** Starts downloading & mounting pak chunks (ChunkDownloader), or opens the store URL for binary updates. */
	UFUNCTION(BlueprintCallable, Category = "Update")
	void StartUpdate();

	/** Dismisses the update notification for the current session (ignored if update is mandatory). */
	UFUNCTION(BlueprintCallable, Category = "Update")
	void DismissNotification();

	/** Opens the StoreUrl from the current manifest in the OS browser/store. */
	UFUNCTION(BlueprintCallable, Category = "Update")
	void OpenStoreUrl();

	/** Reloads the entry/current map so newly mounted pak content takes effect. */
	UFUNCTION(BlueprintCallable, Category = "Update")
	void ApplyOrRestartAfterUpdate();

	/** QA / Editor helper: triggers a simulated update notification without a remote server. */
	UFUNCTION(BlueprintCallable, Category = "Update|Debug")
	void SimulateUpdateAvailable(
		const FString& FakeVersion = TEXT("1.6.0.0"),
		bool bForce = false,
		const FString& ReleaseNotes = TEXT("- New Quest 9 content and village encounters\n- Combat responsiveness & mobile HUD polish\n- Bug fixes and performance improvements"),
		float SizeMB = 42.5f);

	/** QA / Editor helper: sets simulated download progress [0..1] (reaches ReadyToRestart at >= 1). */
	UFUNCTION(BlueprintCallable, Category = "Update|Debug")
	void SetSimulatedProgress(float NormalizedPercent);

	/** QA / Editor helper: clears any simulated update state. */
	UFUNCTION(BlueprintCallable, Category = "Update|Debug")
	void ClearSimulatedUpdate();

	// ---- Queries ----

	UFUNCTION(BlueprintPure, Category = "Update")
	EUpdateState GetState() const { return CurrentState; }

	UFUNCTION(BlueprintPure, Category = "Update")
	FString GetCurrentVersion() const { return CurrentVersion; }

	UFUNCTION(BlueprintPure, Category = "Update")
	FString GetVersionDisplayText() const;

	UFUNCTION(BlueprintPure, Category = "Update")
	FString GetAppliedBuildId() const { return AppliedContentBuildId; }

	UFUNCTION(BlueprintPure, Category = "Update")
	FString GetConfiguredManifestUrl() const { return ManifestUrl; }

	UFUNCTION(BlueprintPure, Category = "Update")
	const FUpdateManifestInfo& GetLatestManifest() const { return LatestManifest; }

	UFUNCTION(BlueprintPure, Category = "Update")
	const FUpdateProgress& GetProgress() const { return CurrentProgress; }

	UFUNCTION(BlueprintPure, Category = "Update")
	FText GetLastError() const { return LastError; }

	UFUNCTION(BlueprintPure, Category = "Update")
	bool IsUpdateAvailable() const;

	UFUNCTION(BlueprintPure, Category = "Update")
	bool IsForceUpdate() const { return LatestManifest.bForceUpdate; }

	UFUNCTION(BlueprintPure, Category = "Update")
	bool IsUpdateDismissed() const { return bDismissedForSession && !LatestManifest.bForceUpdate; }

	UFUNCTION(BlueprintPure, Category = "Update")
	bool HasCheckedThisSession() const { return bHasCheckedThisSession; }

	UFUNCTION(BlueprintPure, Category = "Update")
	bool ShouldShowStartupPopup() const;

	UFUNCTION(BlueprintPure, Category = "Update")
	bool ShouldShowHudBanner() const;

	UFUNCTION(BlueprintPure, Category = "Update")
	static int32 CompareVersions(const FString& VersionA, const FString& VersionB);

	UFUNCTION(BlueprintPure, Category = "Update")
	static FString FormatBytesToMB(int64 Bytes);

private:
	void LoadSettingsFromConfig();
	void LoadLocalUpdateState();
	void SaveLocalUpdateState();
	void RegisterConsoleCommands();
	void UnregisterConsoleCommands();

	void SetState(EUpdateState NewState);
	void SetError(const FText& ErrorMsg);

	FString ResolveManifestUrl() const;
	FString GetPlatformTag() const;
	FString GetChunkDownloaderPlatformName() const;
	bool IsUrlAllowed(const FString& Url) const;

	void HandleManifestResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully, bool bManual);
	bool ParseManifestJson(const FString& JsonString, FUpdateManifestInfo& OutManifest, FString& OutError) const;
	void ApplyManifestSection(const TSharedPtr<class FJsonObject>& JsonObj, FUpdateManifestInfo& OutManifest) const;

	void BeginChunkDownloadPatch();
	bool EnsureChunkDownloaderInitialized(const FString& DeploymentName, const FString& PlatformName, const TArray<FString>& CdnUrls);
	bool TickDownloadProgress(float DeltaTime);
	bool TickBackgroundCheck(float DeltaTime);
	bool TickSimulatedDownload(float DeltaTime);

private:
	// Config values from [ShadowBound.Update]
	FString ManifestUrl;
	FString DefaultDeploymentName;
	TArray<FString> DefaultCdnBaseUrls;
	int32 TargetDownloadsInFlight = 2;
	bool bAutoCheckOnStartup = true;
	bool bAllowInsecureHttp = false;
	bool bEnableVerboseLogging = true;
	float BackgroundCheckIntervalSeconds = 1800.0f;

	// Local state
	FString CurrentVersion;
	FString AppliedContentBuildId;
	FString AppliedVersion;
	EUpdateState CurrentState = EUpdateState::Idle;
	FUpdateManifestInfo LatestManifest;
	FUpdateProgress CurrentProgress;
	FText LastError;

	bool bHasCheckedThisSession = false;
	bool bDismissedForSession = false;
	bool bChunkDownloaderInitialized = false;
	bool bIsSimulated = false;
	bool bLastCheckWasManual = false;
	float BackgroundCheckAccumulator = 0.0f;
	float SimulatedElapsed = 0.0f;

	TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> ActiveManifestRequest;
	FTSTicker::FDelegateHandle ProgressTickerHandle;
	FTSTicker::FDelegateHandle BackgroundCheckTickerHandle;
	FTSTicker::FDelegateHandle SimulatedTickerHandle;

	TArray<IConsoleObject*> ConsoleCommands;
};

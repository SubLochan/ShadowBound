#include "UpdateManagerSubsystem.h"

#include "ChunkDownloader.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformProperties.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

DEFINE_LOG_CATEGORY_STATIC(LogShadowBoundUpdate, Log, All);

namespace ShadowBoundUpdateConstants
{
	static const TCHAR* ConfigSection = TEXT("ShadowBound.Update");
	static const TCHAR* ChunkDownloaderSectionPrefix = TEXT("/Script/Plugins.ChunkDownloader ");
	static const TCHAR* LocalStateFileName = TEXT("UpdateState.json");
}

void UUpdateManagerSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	LoadSettingsFromConfig();
	LoadLocalUpdateState();
	RegisterConsoleCommands();

	if (BackgroundCheckIntervalSeconds > 0.0f)
	{
		TWeakObjectPtr<UUpdateManagerSubsystem> WeakThis(this);
		BackgroundCheckTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakThis](float DeltaTime) -> bool
			{
				if (UUpdateManagerSubsystem* Self = WeakThis.Get())
				{
					return Self->TickBackgroundCheck(DeltaTime);
				}
				return false;
			}),
			10.0f);
	}

	if (bEnableVerboseLogging)
	{
		UE_LOG(LogShadowBoundUpdate, Log,
			TEXT("UpdateManager initialized. Version=%s, AppliedBuildId=%s, Platform=%s, ManifestUrl=%s"),
			*CurrentVersion,
			*AppliedContentBuildId,
			*GetPlatformTag(),
			ManifestUrl.IsEmpty() ? TEXT("<not configured>") : *ManifestUrl);
	}

	if (bAutoCheckOnStartup && !ManifestUrl.IsEmpty())
	{
		CheckForUpdates(false);
	}
}

void UUpdateManagerSubsystem::Deinitialize()
{
	UnregisterConsoleCommands();

	if (ActiveManifestRequest.IsValid())
	{
		ActiveManifestRequest->CancelRequest();
		ActiveManifestRequest.Reset();
	}

	if (ProgressTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(ProgressTickerHandle);
		ProgressTickerHandle.Reset();
	}
	if (BackgroundCheckTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(BackgroundCheckTickerHandle);
		BackgroundCheckTickerHandle.Reset();
	}
	if (SimulatedTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(SimulatedTickerHandle);
		SimulatedTickerHandle.Reset();
	}

	if (bChunkDownloaderInitialized)
	{
		FChunkDownloader::Shutdown();
		bChunkDownloaderInitialized = false;
	}

	Super::Deinitialize();
}

void UUpdateManagerSubsystem::LoadSettingsFromConfig()
{
	FString ProjectVersion;
	GConfig->GetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"), ProjectVersion, GGameIni);

	FString VersionOverride;
	GConfig->GetString(ShadowBoundUpdateConstants::ConfigSection, TEXT("CurrentVersionOverride"), VersionOverride, GGameIni);
	CurrentVersion = !VersionOverride.IsEmpty() ? VersionOverride.TrimStartAndEnd() : ProjectVersion.TrimStartAndEnd();
	if (CurrentVersion.IsEmpty())
	{
		CurrentVersion = TEXT("1.0.0.0");
	}

	GConfig->GetString(ShadowBoundUpdateConstants::ConfigSection, TEXT("ManifestUrl"), ManifestUrl, GGameIni);
	ManifestUrl.TrimStartAndEndInline();

	GConfig->GetString(ShadowBoundUpdateConstants::ConfigSection, TEXT("DeploymentName"), DefaultDeploymentName, GGameIni);
	DefaultDeploymentName.TrimStartAndEndInline();
	if (DefaultDeploymentName.IsEmpty())
	{
		DefaultDeploymentName = TEXT("ShadowBoundLive");
	}

	DefaultCdnBaseUrls.Empty();
	GConfig->GetArray(ShadowBoundUpdateConstants::ConfigSection, TEXT("CdnBaseUrls"), DefaultCdnBaseUrls, GGameIni);

	GConfig->GetInt(ShadowBoundUpdateConstants::ConfigSection, TEXT("TargetDownloadsInFlight"), TargetDownloadsInFlight, GGameIni);
	TargetDownloadsInFlight = FMath::Clamp(TargetDownloadsInFlight, 1, 8);

	GConfig->GetBool(ShadowBoundUpdateConstants::ConfigSection, TEXT("bAutoCheckOnStartup"), bAutoCheckOnStartup, GGameIni);
	GConfig->GetBool(ShadowBoundUpdateConstants::ConfigSection, TEXT("bAllowInsecureHttp"), bAllowInsecureHttp, GGameIni);
	GConfig->GetBool(ShadowBoundUpdateConstants::ConfigSection, TEXT("bEnableVerboseLogging"), bEnableVerboseLogging, GGameIni);

	GConfig->GetFloat(ShadowBoundUpdateConstants::ConfigSection, TEXT("BackgroundCheckIntervalSeconds"), BackgroundCheckIntervalSeconds, GGameIni);
	BackgroundCheckIntervalSeconds = FMath::Max(0.0f, BackgroundCheckIntervalSeconds);
}

void UUpdateManagerSubsystem::LoadLocalUpdateState()
{
	const FString StatePath = FPaths::ProjectSavedDir() / ShadowBoundUpdateConstants::LocalStateFileName;
	FString RawJson;
	if (!FFileHelper::LoadFileToString(RawJson, *StatePath))
	{
		return;
	}

	TSharedPtr<FJsonObject> Root;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(RawJson);
	if (FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid())
	{
		Root->TryGetStringField(TEXT("appliedContentBuildId"), AppliedContentBuildId);
		Root->TryGetStringField(TEXT("appliedVersion"), AppliedVersion);
	}
}

void UUpdateManagerSubsystem::SaveLocalUpdateState()
{
	const FString StatePath = FPaths::ProjectSavedDir() / ShadowBoundUpdateConstants::LocalStateFileName;
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("appliedContentBuildId"), AppliedContentBuildId);
	Root->SetStringField(TEXT("appliedVersion"), AppliedVersion);
	Root->SetStringField(TEXT("appVersion"), CurrentVersion);
	Root->SetStringField(TEXT("updatedAt"), FDateTime::UtcNow().ToIso8601());

	FString Output;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Output);
	FJsonSerializer::Serialize(Root, Writer);
	FFileHelper::SaveStringToFile(Output, *StatePath);
}

void UUpdateManagerSubsystem::RegisterConsoleCommands()
{
	UnregisterConsoleCommands();

	IConsoleManager& CM = IConsoleManager::Get();
	ConsoleCommands.Add(CM.RegisterConsoleCommand(
		TEXT("sb.CheckUpdate"),
		TEXT("Manually triggers an in-game update manifest check."),
		FConsoleCommandDelegate::CreateUObject(this, &UUpdateManagerSubsystem::CheckForUpdates, true),
		ECVF_Default));

	ConsoleCommands.Add(CM.RegisterConsoleCommand(
		TEXT("sb.SimulateUpdate"),
		TEXT("Simulates an available update. Usage: sb.SimulateUpdate [Version] [Force=0|1]"),
		FConsoleCommandWithArgsDelegate::CreateWeakLambda(this, [this](const TArray<FString>& Args)
		{
			const FString FakeVer = Args.Num() >= 1 ? Args[0] : TEXT("1.6.0.0");
			const bool bForce = Args.Num() >= 2 ? (FCString::Atoi(*Args[1]) != 0) : false;
			SimulateUpdateAvailable(
				FakeVer,
				bForce,
				TEXT("- New Quest 9 content and village encounters\n- Combat responsiveness & mobile HUD polish\n- Bug fixes and performance improvements"),
				42.5f);
		}),
		ECVF_Default));

	ConsoleCommands.Add(CM.RegisterConsoleCommand(
		TEXT("sb.SimulateProgress"),
		TEXT("Sets simulated download progress [0..1]. Usage: sb.SimulateProgress 0.5"),
		FConsoleCommandWithArgsDelegate::CreateWeakLambda(this, [this](const TArray<FString>& Args)
		{
			const float Pct = Args.Num() >= 1 ? FCString::Atof(*Args[0]) : 0.5f;
			SetSimulatedProgress(Pct);
		}),
		ECVF_Default));

	ConsoleCommands.Add(CM.RegisterConsoleCommand(
		TEXT("sb.ClearUpdateSim"),
		TEXT("Clears any simulated update state."),
		FConsoleCommandDelegate::CreateUObject(this, &UUpdateManagerSubsystem::ClearSimulatedUpdate),
		ECVF_Default));
}

void UUpdateManagerSubsystem::UnregisterConsoleCommands()
{
	IConsoleManager& CM = IConsoleManager::Get();
	for (IConsoleObject* Cmd : ConsoleCommands)
	{
		if (Cmd)
		{
			CM.UnregisterConsoleObject(Cmd);
		}
	}
	ConsoleCommands.Empty();
}

void UUpdateManagerSubsystem::SetState(EUpdateState NewState)
{
	if (CurrentState == NewState)
	{
		return;
	}
	CurrentState = NewState;
	OnUpdateStateChanged.Broadcast(CurrentState);
}

void UUpdateManagerSubsystem::SetError(const FText& ErrorMsg)
{
	LastError = ErrorMsg;
	CurrentProgress.StatusText = ErrorMsg;
	UE_LOG(LogShadowBoundUpdate, Warning, TEXT("Update Error: %s"), *ErrorMsg.ToString());
	SetState(EUpdateState::Failed);
	OnUpdateError.Broadcast(ErrorMsg);
}

FString UUpdateManagerSubsystem::GetVersionDisplayText() const
{
	const FString DisplayVer = !AppliedVersion.IsEmpty() && CompareVersions(AppliedVersion, CurrentVersion) > 0
		? AppliedVersion
		: CurrentVersion;
	return FString::Printf(TEXT("v%s"), *DisplayVer);
}

FString UUpdateManagerSubsystem::GetPlatformTag() const
{
#if PLATFORM_ANDROID
	return TEXT("Android");
#elif PLATFORM_WINDOWS
	return TEXT("Windows");
#elif PLATFORM_IOS
	return TEXT("IOS");
#elif PLATFORM_LINUX
	return TEXT("Linux");
#else
	return FString(ANSI_TO_TCHAR(FPlatformProperties::PlatformName()));
#endif
}

FString UUpdateManagerSubsystem::GetChunkDownloaderPlatformName() const
{
	if (!LatestManifest.PlatformOverride.IsEmpty())
	{
		return LatestManifest.PlatformOverride;
	}
#if PLATFORM_ANDROID
	return TEXT("Android_ETC2");
#else
	return FString(ANSI_TO_TCHAR(FPlatformProperties::PlatformName()));
#endif
}

FString UUpdateManagerSubsystem::ResolveManifestUrl() const
{
	FString Url = ManifestUrl;
	Url.ReplaceInline(TEXT("{platform}"), *GetPlatformTag(), ESearchCase::IgnoreCase);
	Url.ReplaceInline(TEXT("{version}"), *CurrentVersion, ESearchCase::IgnoreCase);
	return Url;
}

bool UUpdateManagerSubsystem::IsUrlAllowed(const FString& Url) const
{
	if (Url.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
	{
		return true;
	}
	if (bAllowInsecureHttp && Url.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase))
	{
		return true;
	}
	return false;
}

void UUpdateManagerSubsystem::CheckForUpdates(bool bManual)
{
	if (CurrentState == EUpdateState::Checking ||
		CurrentState == EUpdateState::Downloading ||
		CurrentState == EUpdateState::Mounting)
	{
		return;
	}

	bLastCheckWasManual = bManual;
	bHasCheckedThisSession = true;
	BackgroundCheckAccumulator = 0.0f;

	if (ManifestUrl.IsEmpty())
	{
		if (bManual)
		{
			bIsSimulated = false;
			LastError = FText::GetEmpty();
			LatestManifest = FUpdateManifestInfo();
			CurrentProgress = FUpdateProgress();
			CurrentProgress.StatusText = FText::FromString(TEXT("You have the Latest Version"));
			UE_LOG(LogShadowBoundUpdate, Log, TEXT("ManifestUrl is empty; reporting game is up to date (%s)."), *CurrentVersion);
			if (CurrentState == EUpdateState::UpToDate)
			{
				OnUpdateStateChanged.Broadcast(CurrentState);
			}
			else
			{
				SetState(EUpdateState::UpToDate);
			}
		}
		else if (bEnableVerboseLogging)
		{
			UE_LOG(LogShadowBoundUpdate, Log, TEXT("Skipping automatic update check: ManifestUrl is empty."));
		}
		return;
	}

	const FString ResolvedUrl = ResolveManifestUrl();
	if (!IsUrlAllowed(ResolvedUrl))
	{
		SetError(FText::FromString(TEXT("Update server URL must use HTTPS (or enable bAllowInsecureHttp for local testing).")));
		return;
	}

	if (ActiveManifestRequest.IsValid())
	{
		ActiveManifestRequest->CancelRequest();
		ActiveManifestRequest.Reset();
	}

	bIsSimulated = false;
	LastError = FText::GetEmpty();
	SetState(EUpdateState::Checking);

	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(ResolvedUrl);
	Request->SetVerb(TEXT("GET"));
	Request->SetHeader(TEXT("Accept"), TEXT("application/json"));
	Request->SetHeader(TEXT("User-Agent"), FString::Printf(TEXT("LegaciesUntold/%s (%s)"), *CurrentVersion, *GetPlatformTag()));
	Request->SetTimeout(15.0f);

	TWeakObjectPtr<UUpdateManagerSubsystem> WeakThis(this);
	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis, bManual](FHttpRequestPtr Req, FHttpResponsePtr Resp, bool bConnected)
		{
			if (UUpdateManagerSubsystem* Self = WeakThis.Get())
			{
				Self->HandleManifestResponse(Req, Resp, bConnected, bManual);
			}
		});

	ActiveManifestRequest = Request;
	if (!Request->ProcessRequest())
	{
		ActiveManifestRequest.Reset();
		SetError(FText::FromString(TEXT("Failed to start update check request.")));
	}
}

void UUpdateManagerSubsystem::HandleManifestResponse(
	FHttpRequestPtr Request,
	FHttpResponsePtr Response,
	bool bConnectedSuccessfully,
	bool bManual)
{
	ActiveManifestRequest.Reset();

	if (!bConnectedSuccessfully || !Response.IsValid())
	{
		if (bManual)
		{
			SetError(FText::FromString(TEXT("Could not reach the update server. Check your internet connection.")));
		}
		else
		{
			UE_LOG(LogShadowBoundUpdate, Warning, TEXT("Background update check failed: unable to connect."));
			SetState(EUpdateState::Idle);
		}
		return;
	}

	const int32 StatusCode = Response->GetResponseCode();
	if (StatusCode < 200 || StatusCode >= 300)
	{
		const FText Msg = FText::FromString(FString::Printf(TEXT("Update server returned HTTP %d."), StatusCode));
		if (bManual)
		{
			SetError(Msg);
		}
		else
		{
			UE_LOG(LogShadowBoundUpdate, Warning, TEXT("%s"), *Msg.ToString());
			SetState(EUpdateState::Idle);
		}
		return;
	}

	FUpdateManifestInfo Parsed;
	FString ParseError;
	if (!ParseManifestJson(Response->GetContentAsString(), Parsed, ParseError))
	{
		SetError(FText::FromString(FString::Printf(TEXT("Invalid update manifest: %s"), *ParseError)));
		return;
	}

	// Effective local version is the higher of the embedded binary version or last applied patch version.
	const FString EffectiveVersion = (!AppliedVersion.IsEmpty() && CompareVersions(AppliedVersion, CurrentVersion) > 0)
		? AppliedVersion
		: CurrentVersion;

	const bool bNewerVersion = !Parsed.LatestVersion.IsEmpty() && CompareVersions(Parsed.LatestVersion, EffectiveVersion) > 0;
	const bool bNewerPatchBuild = Parsed.bHasPakPatch &&
		!Parsed.ContentBuildId.IsEmpty() &&
		Parsed.ContentBuildId != AppliedContentBuildId;

	if (!Parsed.MinSupportedVersion.IsEmpty() && CompareVersions(CurrentVersion, Parsed.MinSupportedVersion) < 0)
	{
		Parsed.bForceUpdate = true;
	}

	if (bNewerVersion || bNewerPatchBuild)
	{
		const bool bVersionChanged = Parsed.LatestVersion != LatestManifest.LatestVersion ||
			Parsed.ContentBuildId != LatestManifest.ContentBuildId;
		if (bVersionChanged)
		{
			bDismissedForSession = false;
		}
		LatestManifest = Parsed;
		CurrentProgress = FUpdateProgress();
		CurrentProgress.TotalBytes = static_cast<int64>(FMath::Max(0.0f, Parsed.DownloadSizeMB) * 1024.0f * 1024.0f);
		CurrentProgress.TotalChunks = Parsed.ChunkIds.Num();
		CurrentProgress.StatusText = FText::FromString(FString::Printf(TEXT("Version %s available"), *Parsed.LatestVersion));

		UE_LOG(LogShadowBoundUpdate, Log,
			TEXT("Update available! Current=%s, Latest=%s, BuildId=%s, Force=%d, HasPakPatch=%d"),
			*EffectiveVersion, *Parsed.LatestVersion, *Parsed.ContentBuildId, Parsed.bForceUpdate ? 1 : 0, Parsed.bHasPakPatch ? 1 : 0);

		SetState(EUpdateState::UpdateAvailable);
		OnUpdateAvailable.Broadcast(LatestManifest);
	}
	else
	{
		LatestManifest = Parsed;
		bDismissedForSession = false;
		LastError = FText::GetEmpty();
		CurrentProgress = FUpdateProgress();
		CurrentProgress.StatusText = FText::FromString(TEXT("You have the Latest Version"));
		UE_LOG(LogShadowBoundUpdate, Log, TEXT("Game is up to date (%s)."), *EffectiveVersion);
		if (CurrentState == EUpdateState::UpToDate)
		{
			OnUpdateStateChanged.Broadcast(CurrentState);
		}
		else
		{
			SetState(EUpdateState::UpToDate);
		}
	}
}

void UUpdateManagerSubsystem::ApplyManifestSection(const TSharedPtr<FJsonObject>& JsonObj, FUpdateManifestInfo& OutManifest) const
{
	if (!JsonObj.IsValid())
	{
		return;
	}

	JsonObj->TryGetStringField(TEXT("latestVersion"), OutManifest.LatestVersion);
	JsonObj->TryGetStringField(TEXT("minSupportedVersion"), OutManifest.MinSupportedVersion);
	JsonObj->TryGetStringField(TEXT("contentBuildId"), OutManifest.ContentBuildId);
	JsonObj->TryGetStringField(TEXT("deploymentName"), OutManifest.DeploymentName);
	JsonObj->TryGetStringField(TEXT("platformName"), OutManifest.PlatformOverride);
	JsonObj->TryGetStringField(TEXT("storeUrl"), OutManifest.StoreUrl);
	JsonObj->TryGetStringField(TEXT("publishedAt"), OutManifest.PublishedAt);
	JsonObj->TryGetBoolField(TEXT("forceUpdate"), OutManifest.bForceUpdate);
	JsonObj->TryGetBoolField(TEXT("requiresStoreUpdate"), OutManifest.bRequiresStoreUpdate);

	double SizeVal = 0.0;
	if (JsonObj->TryGetNumberField(TEXT("downloadSizeMB"), SizeVal))
	{
		OutManifest.DownloadSizeMB = static_cast<float>(SizeVal);
	}

	FString NotesStr;
	if (JsonObj->TryGetStringField(TEXT("releaseNotes"), NotesStr))
	{
		NotesStr.ReplaceInline(TEXT("\\n"), TEXT("\n"));
		OutManifest.ReleaseNotes = FText::FromString(NotesStr);
	}

	const TArray<TSharedPtr<FJsonValue>>* CdnArray = nullptr;
	if (JsonObj->TryGetArrayField(TEXT("cdnBaseUrls"), CdnArray) && CdnArray)
	{
		OutManifest.CdnBaseUrls.Empty();
		for (const TSharedPtr<FJsonValue>& Val : *CdnArray)
		{
			FString Url;
			if (Val.IsValid() && Val->TryGetString(Url) && !Url.IsEmpty())
			{
				OutManifest.CdnBaseUrls.Add(Url);
			}
		}
	}

	FString SingleCdnUrl;
	if (JsonObj->TryGetStringField(TEXT("cdnBaseUrl"), SingleCdnUrl) && !SingleCdnUrl.IsEmpty())
	{
		OutManifest.CdnBaseUrls.Empty();
		OutManifest.CdnBaseUrls.Add(SingleCdnUrl);
	}

	const TArray<TSharedPtr<FJsonValue>>* ChunksArray = nullptr;
	if (JsonObj->TryGetArrayField(TEXT("chunkIds"), ChunksArray) && ChunksArray)
	{
		OutManifest.ChunkIds.Empty();
		for (const TSharedPtr<FJsonValue>& Val : *ChunksArray)
		{
			int32 Id = -1;
			if (Val.IsValid() && Val->TryGetNumber(Id) && Id >= 0)
			{
				OutManifest.ChunkIds.AddUnique(Id);
			}
		}
	}
}

bool UUpdateManagerSubsystem::ParseManifestJson(const FString& JsonString, FUpdateManifestInfo& OutManifest, FString& OutError) const
{
	TSharedPtr<FJsonObject> Root;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		OutError = TEXT("Failed to parse JSON body.");
		return false;
	}

	OutManifest = FUpdateManifestInfo();
	OutManifest.DeploymentName = DefaultDeploymentName;
	OutManifest.CdnBaseUrls = DefaultCdnBaseUrls;

	ApplyManifestSection(Root, OutManifest);

	// Optional per-platform override block: { "platforms": { "Android": { ... }, "Windows": { ... } } }
	const TSharedPtr<FJsonObject>* PlatformsObj = nullptr;
	if (Root->TryGetObjectField(TEXT("platforms"), PlatformsObj) && PlatformsObj && PlatformsObj->IsValid())
	{
		const FString PlatKey = GetPlatformTag();
		const TSharedPtr<FJsonObject>* SpecificObj = nullptr;
		if ((*PlatformsObj)->TryGetObjectField(PlatKey, SpecificObj) && SpecificObj && SpecificObj->IsValid())
		{
			ApplyManifestSection(*SpecificObj, OutManifest);
		}
	}

	OutManifest.bHasPakPatch = !OutManifest.bRequiresStoreUpdate &&
		!OutManifest.ContentBuildId.IsEmpty() &&
		OutManifest.ChunkIds.Num() > 0 &&
		OutManifest.CdnBaseUrls.Num() > 0;

	if (OutManifest.LatestVersion.IsEmpty() && !OutManifest.bHasPakPatch)
	{
		OutError = TEXT("Missing latestVersion (and no pak patch fields provided).");
		return false;
	}

	return true;
}

void UUpdateManagerSubsystem::StartUpdate()
{
	if (CurrentState == EUpdateState::ReadyToRestart)
	{
		ApplyOrRestartAfterUpdate();
		return;
	}

	if (CurrentState != EUpdateState::UpdateAvailable && CurrentState != EUpdateState::Failed)
	{
		return;
	}

	// Simulated update flow for Editor / UI verification
	if (bIsSimulated)
	{
		SimulatedElapsed = 0.0f;
		CurrentProgress = FUpdateProgress();
		CurrentProgress.TotalBytes = static_cast<int64>(FMath::Max(1.0f, LatestManifest.DownloadSizeMB) * 1024.0f * 1024.0f);
		CurrentProgress.TotalFiles = 3;
		CurrentProgress.TotalChunks = FMath::Max(1, LatestManifest.ChunkIds.Num());
		CurrentProgress.StatusText = FText::FromString(TEXT("Starting simulated patch download..."));
		SetState(EUpdateState::Downloading);
		OnUpdateProgress.Broadcast(CurrentProgress);

		if (SimulatedTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(SimulatedTickerHandle);
		}

		TWeakObjectPtr<UUpdateManagerSubsystem> WeakThis(this);
		SimulatedTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakThis](float DeltaTime) -> bool
			{
				if (UUpdateManagerSubsystem* Self = WeakThis.Get())
				{
					return Self->TickSimulatedDownload(DeltaTime);
				}
				return false;
			}),
			0.05f);
		return;
	}

	if (LatestManifest.bHasPakPatch)
	{
		BeginChunkDownloadPatch();
		return;
	}

	if (!LatestManifest.StoreUrl.IsEmpty())
	{
		OpenStoreUrl();
		return;
	}

	SetError(FText::FromString(TEXT("No pak patch or store download URL was provided in the update manifest.")));
}

bool UUpdateManagerSubsystem::EnsureChunkDownloaderInitialized(
	const FString& DeploymentName,
	const FString& PlatformName,
	const TArray<FString>& CdnUrls)
{
	if (CdnUrls.Num() == 0)
	{
		return false;
	}

	// Validate URLs before feeding to ChunkDownloader
	TArray<FString> ValidUrls;
	for (const FString& Url : CdnUrls)
	{
		if (IsUrlAllowed(Url))
		{
			ValidUrls.Add(Url);
		}
	}
	if (ValidUrls.Num() == 0)
	{
		return false;
	}

	const FString SectionName = FString(ShadowBoundUpdateConstants::ChunkDownloaderSectionPrefix) + DeploymentName;
	GConfig->SetArray(*SectionName, TEXT("CdnBaseUrls"), ValidUrls, GGameIni);

	TSharedRef<FChunkDownloader> Downloader = FChunkDownloader::GetOrCreate();
	if (!bChunkDownloaderInitialized)
	{
		Downloader->Initialize(PlatformName, TargetDownloadsInFlight);
		Downloader->LoadCachedBuild(DeploymentName);
		bChunkDownloaderInitialized = true;
	}
	return true;
}

void UUpdateManagerSubsystem::BeginChunkDownloadPatch()
{
	const FString DeploymentName = !LatestManifest.DeploymentName.IsEmpty()
		? LatestManifest.DeploymentName
		: DefaultDeploymentName;
	const FString PlatformName = GetChunkDownloaderPlatformName();

	if (!EnsureChunkDownloaderInitialized(DeploymentName, PlatformName, LatestManifest.CdnBaseUrls))
	{
		SetError(FText::FromString(TEXT("No valid HTTPS CDN URL configured for pak patching.")));
		return;
	}

	LastError = FText::GetEmpty();
	CurrentProgress = FUpdateProgress();
	CurrentProgress.TotalBytes = static_cast<int64>(FMath::Max(0.0f, LatestManifest.DownloadSizeMB) * 1024.0f * 1024.0f);
	CurrentProgress.TotalChunks = LatestManifest.ChunkIds.Num();
	CurrentProgress.StatusText = FText::FromString(TEXT("Fetching patch manifest..."));
	SetState(EUpdateState::Downloading);
	OnUpdateProgress.Broadcast(CurrentProgress);

	TSharedRef<FChunkDownloader> Downloader = FChunkDownloader::GetChecked();
	TWeakObjectPtr<UUpdateManagerSubsystem> WeakThis(this);
	const TArray<int32> TargetChunks = LatestManifest.ChunkIds;
	const FString TargetBuildId = LatestManifest.ContentBuildId;
	const FString TargetVersion = LatestManifest.LatestVersion;

	Downloader->UpdateBuild(DeploymentName, TargetBuildId,
		[WeakThis, TargetChunks, TargetBuildId, TargetVersion](bool bManifestSuccess)
		{
			UUpdateManagerSubsystem* Self = WeakThis.Get();
			if (!Self)
			{
				return;
			}
			if (!bManifestSuccess)
			{
				Self->SetError(FText::FromString(TEXT("Failed to download build patch manifest from CDN.")));
				return;
			}

			TSharedPtr<FChunkDownloader> DL = FChunkDownloader::Get();
			if (!DL.IsValid())
			{
				Self->SetError(FText::FromString(TEXT("ChunkDownloader became unavailable.")));
				return;
			}

			// Start progress polling ticker
			if (Self->ProgressTickerHandle.IsValid())
			{
				FTSTicker::GetCoreTicker().RemoveTicker(Self->ProgressTickerHandle);
			}
			Self->ProgressTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
				FTickerDelegate::CreateLambda([WeakThis](float DeltaTime) -> bool
				{
					if (UUpdateManagerSubsystem* S = WeakThis.Get())
					{
						return S->TickDownloadProgress(DeltaTime);
					}
					return false;
				}),
				0.1f);

			Self->CurrentProgress.StatusText = FText::FromString(TEXT("Downloading patch files..."));
			Self->OnUpdateProgress.Broadcast(Self->CurrentProgress);

			DL->DownloadChunks(TargetChunks, [WeakThis, TargetChunks, TargetBuildId, TargetVersion](bool bDownloadSuccess)
			{
				UUpdateManagerSubsystem* SelfDL = WeakThis.Get();
				if (!SelfDL)
				{
					return;
				}
				if (!bDownloadSuccess)
				{
					if (SelfDL->ProgressTickerHandle.IsValid())
					{
						FTSTicker::GetCoreTicker().RemoveTicker(SelfDL->ProgressTickerHandle);
						SelfDL->ProgressTickerHandle.Reset();
					}
					SelfDL->SetError(FText::FromString(TEXT("Failed to download one or more patch chunks.")));
					return;
				}

				SelfDL->CurrentProgress.Percent = 0.92f;
				SelfDL->CurrentProgress.StatusText = FText::FromString(TEXT("Mounting patch files..."));
				SelfDL->SetState(EUpdateState::Mounting);
				SelfDL->OnUpdateProgress.Broadcast(SelfDL->CurrentProgress);

				if (TSharedPtr<FChunkDownloader> MountDL = FChunkDownloader::Get())
				{
					MountDL->MountChunks(TargetChunks, [WeakThis, TargetBuildId, TargetVersion](bool bMountSuccess)
					{
						UUpdateManagerSubsystem* SelfMount = WeakThis.Get();
						if (!SelfMount)
						{
							return;
						}
						if (SelfMount->ProgressTickerHandle.IsValid())
						{
							FTSTicker::GetCoreTicker().RemoveTicker(SelfMount->ProgressTickerHandle);
							SelfMount->ProgressTickerHandle.Reset();
						}
						if (!bMountSuccess)
						{
							SelfMount->SetError(FText::FromString(TEXT("Failed to mount downloaded patch chunks.")));
							return;
						}

						SelfMount->AppliedContentBuildId = TargetBuildId;
						if (!TargetVersion.IsEmpty())
						{
							SelfMount->AppliedVersion = TargetVersion;
						}
						SelfMount->SaveLocalUpdateState();

						SelfMount->CurrentProgress.Percent = 1.0f;
						SelfMount->CurrentProgress.ChunksMounted = SelfMount->CurrentProgress.TotalChunks;
						SelfMount->CurrentProgress.StatusText = FText::FromString(TEXT("Patch installed! Restart or tap Apply to continue."));
						SelfMount->SetState(EUpdateState::ReadyToRestart);
						SelfMount->OnUpdateProgress.Broadcast(SelfMount->CurrentProgress);
					});
				}
			}, 1);

			DL->BeginLoadingMode([WeakThis](bool bLoadingSuccess)
			{
				if (UUpdateManagerSubsystem* SelfLoad = WeakThis.Get())
				{
					if (!bLoadingSuccess)
					{
						UE_LOG(LogShadowBoundUpdate, Warning, TEXT("ChunkDownloader BeginLoadingMode reported failure."));
					}
				}
			});
		});
}

bool UUpdateManagerSubsystem::TickDownloadProgress(float DeltaTime)
{
	if (CurrentState != EUpdateState::Downloading && CurrentState != EUpdateState::Mounting)
	{
		return false;
	}

	TSharedPtr<FChunkDownloader> DL = FChunkDownloader::Get();
	if (!DL.IsValid())
	{
		return false;
	}

	const FChunkDownloader::FStats& Stats = DL->GetLoadingStats();
	CurrentProgress.BytesDownloaded = static_cast<int64>(Stats.BytesDownloaded);
	if (Stats.TotalBytesToDownload > 0)
	{
		CurrentProgress.TotalBytes = static_cast<int64>(Stats.TotalBytesToDownload);
	}
	CurrentProgress.FilesDownloaded = Stats.FilesDownloaded;
	CurrentProgress.TotalFiles = Stats.TotalFilesToDownload;
	CurrentProgress.ChunksMounted = Stats.ChunksMounted;
	if (Stats.TotalChunksToMount > 0)
	{
		CurrentProgress.TotalChunks = Stats.TotalChunksToMount;
	}

	if (CurrentState == EUpdateState::Downloading)
	{
		float RawPct = 0.0f;
		if (Stats.TotalBytesToDownload > 0)
		{
			RawPct = static_cast<float>(static_cast<double>(Stats.BytesDownloaded) / static_cast<double>(Stats.TotalBytesToDownload));
		}
		else if (Stats.TotalFilesToDownload > 0)
		{
			RawPct = static_cast<float>(Stats.FilesDownloaded) / static_cast<float>(Stats.TotalFilesToDownload);
		}
		CurrentProgress.Percent = FMath::Clamp(RawPct * 0.90f, 0.0f, 0.90f);
		CurrentProgress.StatusText = FText::FromString(FString::Printf(
			TEXT("Downloading... %s / %s (%d/%d files)"),
			*FormatBytesToMB(CurrentProgress.BytesDownloaded),
			*FormatBytesToMB(CurrentProgress.TotalBytes),
			CurrentProgress.FilesDownloaded,
			FMath::Max(1, CurrentProgress.TotalFiles)));
	}
	else if (CurrentState == EUpdateState::Mounting)
	{
		const float MountPct = Stats.TotalChunksToMount > 0
			? static_cast<float>(Stats.ChunksMounted) / static_cast<float>(Stats.TotalChunksToMount)
			: 0.5f;
		CurrentProgress.Percent = FMath::Clamp(0.90f + MountPct * 0.10f, 0.90f, 0.99f);
		CurrentProgress.StatusText = FText::FromString(FString::Printf(
			TEXT("Installing patch... (%d/%d chunks)"),
			Stats.ChunksMounted,
			FMath::Max(1, Stats.TotalChunksToMount)));
	}

	OnUpdateProgress.Broadcast(CurrentProgress);
	return true;
}

bool UUpdateManagerSubsystem::TickBackgroundCheck(float DeltaTime)
{
	if (BackgroundCheckIntervalSeconds <= 0.0f || ManifestUrl.IsEmpty())
	{
		return false;
	}
	BackgroundCheckAccumulator += DeltaTime;
	if (BackgroundCheckAccumulator >= BackgroundCheckIntervalSeconds)
	{
		BackgroundCheckAccumulator = 0.0f;
		if (CurrentState == EUpdateState::Idle || CurrentState == EUpdateState::UpToDate)
		{
			CheckForUpdates(false);
		}
	}
	return true;
}

bool UUpdateManagerSubsystem::TickSimulatedDownload(float DeltaTime)
{
	if (!bIsSimulated || (CurrentState != EUpdateState::Downloading && CurrentState != EUpdateState::Mounting))
	{
		return false;
	}
	SimulatedElapsed += DeltaTime;
	const float Duration = 3.5f;
	const float Pct = FMath::Clamp(SimulatedElapsed / Duration, 0.0f, 1.0f);
	SetSimulatedProgress(Pct);
	return Pct < 1.0f;
}

void UUpdateManagerSubsystem::DismissNotification()
{
	if (LatestManifest.bForceUpdate)
	{
		return;
	}
	bDismissedForSession = true;
	OnUpdateStateChanged.Broadcast(CurrentState);
}

void UUpdateManagerSubsystem::OpenStoreUrl()
{
	if (!LatestManifest.StoreUrl.IsEmpty())
	{
		FPlatformProcess::LaunchURL(*LatestManifest.StoreUrl, nullptr, nullptr);
	}
	else
	{
		SetError(FText::FromString(TEXT("Store URL is not set in the update manifest.")));
	}
}

void UUpdateManagerSubsystem::ApplyOrRestartAfterUpdate()
{
	if (bIsSimulated)
	{
		AppliedVersion = LatestManifest.LatestVersion;
		bIsSimulated = false;
		bDismissedForSession = false;
		CurrentProgress = FUpdateProgress();
		SetState(EUpdateState::UpToDate);
		return;
	}

	if (UWorld* World = GetWorld())
	{
		// Reload MainMenu so newly mounted pak assets load cleanly across the game.
		UGameplayStatics::OpenLevel(World, FName(TEXT("MainMenu")));
	}
}

void UUpdateManagerSubsystem::SimulateUpdateAvailable(
	const FString& FakeVersion,
	bool bForce,
	const FString& ReleaseNotes,
	float SizeMB)
{
	if (SimulatedTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(SimulatedTickerHandle);
		SimulatedTickerHandle.Reset();
	}

	bIsSimulated = true;
	bHasCheckedThisSession = true;
	bDismissedForSession = false;
	LastError = FText::GetEmpty();

	LatestManifest = FUpdateManifestInfo();
	LatestManifest.LatestVersion = FakeVersion;
	LatestManifest.ContentBuildId = FString::Printf(TEXT("sim-%s"), *FakeVersion);
	LatestManifest.DeploymentName = DefaultDeploymentName;
	LatestManifest.bForceUpdate = bForce;
	LatestManifest.bHasPakPatch = true;
	LatestManifest.ChunkIds = { 1001, 1002 };
	LatestManifest.DownloadSizeMB = SizeMB;
	LatestManifest.PublishedAt = TEXT("Today");
	LatestManifest.StoreUrl = TEXT("https://play.google.com/store/apps/details?id=com.Lochan.Legacies_Untold");
	FString Notes = ReleaseNotes;
	Notes.ReplaceInline(TEXT("\\n"), TEXT("\n"));
	LatestManifest.ReleaseNotes = FText::FromString(Notes);

	CurrentProgress = FUpdateProgress();
	CurrentProgress.TotalBytes = static_cast<int64>(SizeMB * 1024.0f * 1024.0f);
	CurrentProgress.TotalFiles = 3;
	CurrentProgress.TotalChunks = 2;
	CurrentProgress.StatusText = FText::FromString(FString::Printf(TEXT("Version %s available"), *FakeVersion));

	SetState(EUpdateState::UpdateAvailable);
	OnUpdateAvailable.Broadcast(LatestManifest);
}

void UUpdateManagerSubsystem::SetSimulatedProgress(float NormalizedPercent)
{
	bIsSimulated = true;
	const float Pct = FMath::Clamp(NormalizedPercent, 0.0f, 1.0f);
	const int64 Total = static_cast<int64>(FMath::Max(1.0f, LatestManifest.DownloadSizeMB) * 1024.0f * 1024.0f);

	CurrentProgress.TotalBytes = Total;
	CurrentProgress.BytesDownloaded = static_cast<int64>(Total * Pct);
	CurrentProgress.TotalFiles = 3;
	CurrentProgress.FilesDownloaded = FMath::Clamp(FMath::RoundToInt(Pct * 3.0f), 0, 3);
	CurrentProgress.TotalChunks = 2;
	CurrentProgress.ChunksMounted = Pct >= 1.0f ? 2 : (Pct >= 0.92f ? 1 : 0);
	CurrentProgress.Percent = Pct;

	if (Pct >= 1.0f)
	{
		CurrentProgress.StatusText = FText::FromString(TEXT("Patch installed! Tap Apply to finish."));
		SetState(EUpdateState::ReadyToRestart);
	}
	else if (Pct >= 0.90f)
	{
		CurrentProgress.StatusText = FText::FromString(TEXT("Installing patch... (1/2 chunks)"));
		SetState(EUpdateState::Mounting);
	}
	else
	{
		CurrentProgress.StatusText = FText::FromString(FString::Printf(
			TEXT("Downloading... %s / %s (%d/3 files)"),
			*FormatBytesToMB(CurrentProgress.BytesDownloaded),
			*FormatBytesToMB(CurrentProgress.TotalBytes),
			CurrentProgress.FilesDownloaded));
		SetState(EUpdateState::Downloading);
	}

	OnUpdateProgress.Broadcast(CurrentProgress);
}

void UUpdateManagerSubsystem::ClearSimulatedUpdate()
{
	if (SimulatedTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(SimulatedTickerHandle);
		SimulatedTickerHandle.Reset();
	}
	bIsSimulated = false;
	bDismissedForSession = false;
	LatestManifest = FUpdateManifestInfo();
	CurrentProgress = FUpdateProgress();
	LastError = FText::GetEmpty();
	SetState(EUpdateState::Idle);
}

bool UUpdateManagerSubsystem::IsUpdateAvailable() const
{
	return CurrentState == EUpdateState::UpdateAvailable ||
		CurrentState == EUpdateState::Downloading ||
		CurrentState == EUpdateState::Mounting ||
		CurrentState == EUpdateState::ReadyToRestart;
}

bool UUpdateManagerSubsystem::ShouldShowStartupPopup() const
{
	if (LatestManifest.bForceUpdate && IsUpdateAvailable())
	{
		return true;
	}
	return IsUpdateAvailable() && !bDismissedForSession;
}

bool UUpdateManagerSubsystem::ShouldShowHudBanner() const
{
	if (CurrentState == EUpdateState::Downloading ||
		CurrentState == EUpdateState::Mounting ||
		CurrentState == EUpdateState::ReadyToRestart)
	{
		return true;
	}
	if (CurrentState == EUpdateState::UpdateAvailable)
	{
		return LatestManifest.bForceUpdate || !bDismissedForSession;
	}
	return false;
}

int32 UUpdateManagerSubsystem::CompareVersions(const FString& VersionA, const FString& VersionB)
{
	auto ParseParts = [](const FString& Ver) -> TArray<int32>
	{
		FString Clean = Ver.TrimStartAndEnd();
		if (Clean.StartsWith(TEXT("v"), ESearchCase::IgnoreCase))
		{
			Clean.RightChopInline(1);
		}
		TArray<FString> Tokens;
		Clean.ParseIntoArray(Tokens, TEXT("."), true);
		TArray<int32> Parts;
		for (const FString& Tok : Tokens)
		{
			Parts.Add(FCString::Atoi(*Tok));
		}
		return Parts;
	};

	const TArray<int32> A = ParseParts(VersionA);
	const TArray<int32> B = ParseParts(VersionB);
	const int32 MaxLen = FMath::Max(A.Num(), B.Num());
	for (int32 i = 0; i < MaxLen; ++i)
	{
		const int32 ValA = A.IsValidIndex(i) ? A[i] : 0;
		const int32 ValB = B.IsValidIndex(i) ? B[i] : 0;
		if (ValA != ValB)
		{
			return ValA > ValB ? 1 : -1;
		}
	}
	return 0;
}

FString UUpdateManagerSubsystem::FormatBytesToMB(int64 Bytes)
{
	const double MB = static_cast<double>(FMath::Max<int64>(0, Bytes)) / (1024.0 * 1024.0);
	return FString::Printf(TEXT("%.1f MB"), MB);
}

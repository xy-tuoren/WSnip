#pragma once

namespace wsnip::win {

enum ControlId {
    Tabs = 90, AppearanceId, LanguageId, SnapId, HintsId, LaunchId, DelayId, FormatId, FolderId, BrowseId, OpenFolderId, WatermarkId,
    ResetId, CloseId, RecordingCursorId, OcrPresentationId, OcrLanguageId, TranslationEnabled, TranslationEndpoint,
    TranslationModel, TranslationKey, SaveTranslation, ClearTranslationKey, TranslationStatus, FullscreenActionId,
    FilenameTemplateId, SaveAt100PercentId, QuickPreviewId, ClipboardPathsId, TranslationProtocolId, TranslationServiceId,
    TranslationName, AddTranslationService, RemoveTranslationService, DefaultTranslationService, TranslationEndpointLabel,
    InputTranslationTarget, SelectionBubbleId, SimpleTexSettings, MathpixSettings, CloudOcrSettings, ImportSettings, ExportSettings, DiagnosticSettings, UpdateSettings, ShelfTriggerId,
    TranslationModelLabel, TranslationRegionLabel, TranslationRegion,
    TranslationKeyLabel, TranslationPrivacy, OfflineSetupHint, TranslationAppIdLabel, TranslationAppId, FetchTranslationModels, PickTranslationModel,
    TranslationTmtRegionLabel, TranslationTmtRegion, ShortcutFirst = 150,
    ShortcutPresetChoice = 180, ApplyShortcutPreset, ShortcutAudit, GlobalShortcutsEnabled,
    SwitchShortcutPage, ResetCanvasShortcuts, CanvasShortcutStatus, PinGlowId, CanvasShortcutFirst = 200,
    WebhookBodyLabel = 260, WebhookBody, WebhookPathLabel, WebhookPath, WebhookPrivacy,
    HistoryLimitId, HistoryLimitStepId, NotificationDurationId, NotificationDurationStepId, TranslationBackupId, TestTranslation,
    OcrAutoLineLimit, OcrAutoCharacterLimit, OcrAutoTable, OcrAutoLargeRegion, DefaultOcrEngine, DefaultFormulaEngine, FormulaWrapId,
    TestOcr, TestFormula, RecognitionTestStatus, ScreenshotTranslationReviewId,
    ShowTrayIconId, TranslateWindowPositionId, SurfaceStyleId, QuickTipsId, CustomizeSelectionActionsId,
    MoveTranslationServiceUp, MoveTranslationServiceDown, RecordingAudioTracksId, SpeechVoiceId,
    LlmPresetMenu, OpenProviderConsole, ShelfIncludesRecentId, TranslationServiceListId,
    HeaderThemeId, HeaderProjectId, HeaderPinId, SelectionHelpId, SelectionShortcutId, OcrCloudNotice, ShortcutHelpId,
};
static_assert(TranslationTmtRegion < ShortcutFirst);

constexpr bool settings_header_item(int id) {
    return id == Tabs || id == UpdateSettings || id == HeaderThemeId || id == HeaderProjectId || id == HeaderPinId;
}

} // namespace wsnip::win

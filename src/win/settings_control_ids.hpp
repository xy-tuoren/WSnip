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
    HistoryLimitId, HistoryIncreaseId, NotificationDurationId, NotificationIncreaseId, TranslationBackupId, TestTranslation,
    OcrAutoLineLimit, OcrAutoCharacterLimit, OcrAutoTable, OcrAutoLargeRegion, DefaultOcrEngine, DefaultFormulaEngine, FormulaWrapId,
    TestOcr, TestFormula, RecognitionTestStatus, ScreenshotTranslationReviewId,
    ShowTrayIconId, TranslateWindowPositionId, SurfaceStyleId, QuickTipsId, CustomizeSelectionActionsId,
    MoveTranslationServiceUp, MoveTranslationServiceDown, RecordingAudioTracksId, SpeechVoiceId,
    LlmPresetMenu, OpenProviderConsole, ShelfIncludesRecentId, TranslationServiceListId,
    HeaderThemeId, HeaderProjectId, HeaderPinId, SelectionHelpId, SelectionShortcutId, OcrCloudNotice, ShortcutHelpId,
    FooterFolderId, CurrentShortcutPage, HotkeyStatusId, SelectionStatusId, ServiceSettingsId, DefaultTargetId,
    SelectionCompactId, SelectionPositionId, SelectionSearchId, FormDetailId, HeaderMinimizeId, HeaderMaximizeId, PageScrollbarId,
    ServiceTemplateFirst, ServiceTemplateLast = ServiceTemplateFirst + 5, CaptureToolId, CaliperShortcutLabel,
    ModelHeadersLabel, ModelHeaders, SelectionActionsSummaryId,
    ModelPresetLabel, ModelAdvanced, TranslationNameLabel, PasteTranslationKey, RevealTranslationKey, TranslationServiceHeading,
    TranslationServiceSubtitle, DelayIncreaseId, DelayDecreaseId, HistoryDecreaseId, NotificationDecreaseId,
    DelayUnitId, HistoryUnitId, NotificationUnitId,
    GifRecordingPresetId, Mp4QualityId, Mp4RateId,
};
static_assert(TranslationTmtRegion < ShortcutFirst);

struct CaptureNumberIds {
    int edit, decrease, increase, unit;
    constexpr int step(int id) const { return id == increase ? 1 : id == decrease ? -1 : 0; }
};

inline constexpr CaptureNumberIds capture_numbers[]{
    {DelayId, DelayDecreaseId, DelayIncreaseId, DelayUnitId},
    {HistoryLimitId, HistoryDecreaseId, HistoryIncreaseId, HistoryUnitId},
    {NotificationDurationId, NotificationDecreaseId, NotificationIncreaseId, NotificationUnitId},
};

constexpr const CaptureNumberIds* capture_number_for(int id) {
    for (const auto& ids : capture_numbers)
        if (id == ids.edit || id == ids.unit || ids.step(id)) return &ids;
    return nullptr;
}

constexpr bool service_template_button(int id) {
    return id >= ServiceTemplateFirst && id <= ServiceTemplateLast;
}

constexpr bool settings_header_item(int id) {
    return id == Tabs || id == UpdateSettings || id == HeaderThemeId || id == HeaderProjectId || id == HeaderPinId ||
           id == HeaderMinimizeId || id == HeaderMaximizeId || id == CloseId;
}

constexpr bool settings_footer_item(int id) {
    return id == QuickTipsId || id == FooterFolderId || id == RecognitionTestStatus;
}

constexpr bool settings_segmented(int id) {
    switch (id) {
    case AppearanceId: case SurfaceStyleId: case SnapId: case FullscreenActionId:
    case GifRecordingPresetId: case Mp4QualityId: case Mp4RateId:
    case QuickPreviewId: case ShelfTriggerId: case ScreenshotTranslationReviewId:
    case TranslateWindowPositionId: case OcrPresentationId: case SelectionPositionId: case SelectionSearchId:
        return true;
    default: return false;
    }
}

} // namespace wsnip::win

cmake_minimum_required(VERSION 3.24)
project(WSnip VERSION 0.2.3 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "WSnip is a Windows desktop application. Build with a Windows SDK or a Windows toolchain.")
endif()

enable_language(RC)
configure_file(resources/wsnip_version.h.in generated/wsnip_version.h @ONLY)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Statically compile the offline readers. Pin and verify the source archive.
include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(ZXING_READERS ON)
set(ZXING_WRITERS OFF)
set(ZXING_C_API OFF)
set(ZXING_ENABLE_MAXICODE OFF)
FetchContent_Declare(ZXing
    URL https://codeload.github.com/zxing-cpp/zxing-cpp/tar.gz/f2eb9fdb58d06d0297f6ef739e24dc6253d34f07
    URL_HASH SHA256=622969d1e5b5fd2ed734535b212a9c8aef70e0ea10476ac88683f6f097b67928
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR core
)
FetchContent_MakeAvailable(ZXing)

# WIC can decode very long PNGs but its encoder rejects an axis over 65535.
set(ZLIB_BUILD_SHARED OFF)
set(ZLIB_BUILD_STATIC ON)
set(ZLIB_BUILD_TESTING OFF)
set(ZLIB_INSTALL OFF)
FetchContent_Declare(zlib
    URL https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz
        https://zlib.net/fossils/zlib-1.4.tar.gz
    URL_HASH SHA256=02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(zlib)

add_library(wsnip_core STATIC
    src/core/annotation_curve.cpp
    src/core/annotation_edit.cpp
    src/core/audio_timeline.cpp
    src/core/backdrop_beautifier.cpp
    src/core/barcode.cpp
    src/core/clip_audio_tempo.cpp
    src/core/clip_crop.cpp
    src/core/clip_timeline.cpp
    src/core/collage.cpp
    src/core/color_text.cpp
    src/core/document.cpp
    src/core/external_copy_guard.cpp
    src/core/formula.cpp
    src/core/hdr_tone_map.cpp
    src/core/hotkey_double_tap.cpp
    src/core/image.cpp
    src/core/image_text.cpp
    src/core/llm_presets.cpp
    src/core/markdown_runs.cpp
    src/core/ocr.cpp
    src/core/ocr_table.cpp
    src/core/gif_writer.cpp
    src/core/pixel_caliper.cpp
    src/core/png_stream.cpp
    src/core/recording.cpp
    src/core/recording_overlay.cpp
    src/core/selection_action_bar.cpp
    src/core/scroll_auto_pilot.cpp
    src/core/scroll_capture_activity.cpp
    src/core/scroll_context.cpp
    src/core/scroll_context_bars.cpp
    src/core/scroll_context_session.cpp
    src/core/scroll_corner.cpp
    src/core/scroll_edges.cpp
    src/core/scroll_rebound.cpp
    src/core/scroll_footer.cpp
    src/core/scroll_fragment.cpp
    src/core/scroll_gutters.cpp
    src/core/scroll_header_shadow.cpp
    src/core/scroll_illustration.cpp
    src/core/scroll_match.cpp
    src/core/scroll_motion.cpp
    src/core/scroll_output.cpp
    src/core/scroll_overlays.cpp
    src/core/scroll_panels.cpp
    src/core/scroll_panel_background.cpp
    src/core/scroll_panel_gradient.cpp
    src/core/scroll_revisit.cpp
    src/core/scroll_sticky_context.cpp
    src/core/scroll_navigation.cpp
    src/core/scroll_stitcher.cpp
    src/core/sensitive_text.cpp
    src/core/snap_glide.cpp
    src/core/translation_text.cpp
    src/core/visual_snap.cpp
    src/core/window_shadow.cpp
)
target_include_directories(wsnip_core PUBLIC src)
target_link_libraries(wsnip_core PRIVATE ZXing::ZXing ZLIB::ZLIBSTATIC)

add_library(wsnip_win STATIC
    src/win/canvas_shortcuts.cpp
    src/win/barcode_actions.cpp
    src/win/capture_history.cpp
    src/win/capture_worker.cpp
    src/win/capture_watermark.cpp
    src/win/collage_decoration.cpp
    src/win/collage_sources.cpp
    src/win/collage_jobs.cpp
    src/win/collage_studio.cpp
    src/win/collage_strip.cpp
    src/win/collage_viewer.cpp
    src/win/color_card.cpp
    src/win/control_probe.cpp
    src/win/graphics.cpp
    src/win/graphics_capture.cpp
    src/win/markdown_richedit.cpp
    src/win/ui_theme.cpp
    src/win/hdr_screen.cpp
    src/win/hdr_recording_capture.cpp
    src/win/formula_preview.cpp
    src/win/formula_service.cpp
    src/win/clip_reader.cpp
    src/win/clip_export.cpp
    src/win/clip_gif_export.cpp
    src/win/desktop_duplication.cpp
    src/win/diagnostic_faults.cpp
    src/win/diagnostic_log.cpp
    src/win/diagnostic_report.cpp
    src/win/file_clipboard.cpp
    src/win/hotkey_settings.cpp
    src/win/image_clipboard.cpp
    src/win/clipboard_target.cpp
    src/win/image_filename.cpp
    src/win/image_io.cpp
    src/win/image_text_scan.cpp
    src/win/launch_command.cpp
    src/win/local_dictionary.cpp
    src/win/long_shot_layout.cpp
    src/win/scroll_export.cpp
    src/win/scroll_input_activity.cpp
    src/win/ocr_engine.cpp
    src/win/ocr_engine_options.cpp
    src/win/ocr_worker.cpp
    src/win/ocr_worker_wire.cpp
    src/win/offline_translation.cpp
    src/win/signed_translation.cpp
    src/win/webhook_translation.cpp
    src/win/web_translation.cpp
    src/win/ocr_service.cpp
    src/win/ocr_service_config.cpp
    src/win/ocr_service_json.cpp
    src/win/mp4_remux.cpp
    src/win/mp4_writer.cpp
    src/win/pin_glow.cpp
    src/win/preferences.cpp
    src/win/preferences_file.cpp
    src/win/preferences_format.cpp
    src/win/save_folders.cpp
    src/win/recording_compositor.cpp
    src/win/audio_capture.cpp
    src/win/recording_worker.cpp
    src/win/recording_session.cpp
    src/win/recording_bar.cpp
    src/win/recording_region.cpp
    src/win/recording_drawing_controls.cpp
    src/win/recording_ink.cpp
    src/win/recording_input.cpp
    src/win/result_editor_font.cpp
    src/win/result_window_frame.cpp
    src/win/release_check.cpp
    src/win/release_install.cpp
    src/win/screen.cpp
    src/win/screenshot_translation.cpp
    src/win/scintilla_selection.cpp
    src/win/selection_app.cpp
    src/win/selection_view.cpp
    src/win/toolbar_glyph.cpp
    src/win/tray_glyph.cpp
    src/win/overlay.cpp
    src/win/overlay_annotation.cpp
    src/win/overlay_barcode.cpp
    src/win/overlay_inspection.cpp
    src/win/overlay_radius.cpp
    src/win/overlay_redaction.cpp
    src/win/overlay_snap.cpp
    src/win/overlay_translation.cpp
    src/win/overlay_viewport.cpp
    src/win/overlay_watermark.cpp
    src/win/overlay_window.cpp
    src/win/service_http.cpp
    src/win/service_json.cpp
    src/win/shelf.cpp
    src/win/shelf_items.cpp
    src/win/shelf_edge.cpp
    src/win/speech_playback.cpp
    src/win/text_note.cpp
    src/win/tencent_cloud.cpp
    src/win/translation_credentials.cpp
    src/win/translation_model_cache.cpp
    src/win/translation_models.cpp
    src/win/translation_profiles.cpp
    src/win/language_picker.cpp
    src/win/translation_direction.cpp
    src/win/translation_history.cpp
    src/win/translation_clipboard.cpp
    src/win/translation_selection_copy.cpp
    src/win/translation_selection.cpp
    src/win/translation_selection_replace.cpp
    src/win/translation_service.cpp
    src/win/vision_service.cpp
    src/win/annotation_view.cpp
    src/win/window_capture.cpp
    src/win/worker_process.cpp
)
target_link_libraries(wsnip_win PUBLIC wsnip_core comctl32 d2d1 dwrite d3d11 dxgi windowscodecs dwmapi uxtheme ole32 shell32 shlwapi shcore user32 gdi32 advapi32 uuid mfplat mfreadwrite mfuuid runtimeobject winhttp bcrypt crypt32 oleaut32 wintrust version wevtapi)
target_include_directories(wsnip_win PRIVATE resources)
target_compile_definitions(wsnip_win PRIVATE WSNIP_VERSION=L"${PROJECT_VERSION}")
target_compile_definitions(wsnip_win PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN WINVER=0x0A00 _WIN32_WINNT=0x0A00)

set(wsnip_settings_sources
    src/win/filename_settings.cpp
    src/win/formula_settings.cpp
    src/win/model_picker.cpp
    src/win/ocr_service_settings.cpp
    src/win/quick_tips.cpp
    src/win/selection_action_settings.cpp
    src/win/settings.cpp
    src/win/settings_canvas_shortcuts.cpp
    src/win/settings_controls.cpp
    src/win/settings_header.cpp
    src/win/settings_help.cpp
    src/win/settings_ocr.cpp
    src/win/settings_pages.cpp
    src/win/settings_segments.cpp
    src/win/settings_recognition_test.cpp
    src/win/settings_shortcuts.cpp
    src/win/settings_tools.cpp
    src/win/settings_translation.cpp
    src/win/settings_viewport.cpp
)

set(wsnip_translation_window_sources
    src/win/selection_prompt.cpp
    src/win/translate_window.cpp
    src/win/translate_window_dictionary.cpp
    src/win/translate_window_history.cpp
    src/win/translate_window_jobs.cpp
    src/win/translate_window_layout.cpp
    src/win/translate_window_replace.cpp
    src/win/translate_window_source.cpp
)
add_executable(WSnip WIN32
    ${wsnip_settings_sources}
    src/win/app.cpp
    src/win/brief_notice.cpp
    src/win/clip_crop_view.cpp
    src/win/clip_editor.cpp
    src/win/clip_output_controls.cpp
    src/win/clip_playback.cpp
    src/win/clip_previews.cpp
    src/win/clip_snapshot.cpp
    src/win/history_menu.cpp
    src/win/history_preview.cpp
    src/win/input_translation.cpp
    src/win/long_shot.cpp
    src/win/long_shot_bar.cpp
    src/win/long_shot_guidance.cpp
    src/win/ocr_window.cpp
    src/win/ocr_window_layout.cpp
    src/win/ocr_window_recognition.cpp
    src/win/ocr_window_translation.cpp
    src/win/result_window_pin.cpp
    src/win/scroll_sampler.cpp
    src/win/recording_process.cpp
    src/win/recording_host.cpp
    src/win/recording_thumbnail.cpp
    src/win/pin.cpp
    src/win/pin_geometry.cpp
    src/win/pin_hover.cpp
    src/win/pin_text.cpp
    src/win/quick_preview.cpp
    src/win/selection_bubble.cpp
    ${wsnip_translation_window_sources}
    src/win/update_checker.cpp
    resources/wsnip.rc
)
target_include_directories(WSnip PRIVATE resources "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(WSnip PRIVATE wsnip_win comctl32 comdlg32 advapi32 imm32 oleacc oleaut32)
if(MINGW)
    target_link_options(WSnip PRIVATE -municode -static)
endif()
if(MSVC)
    # The single embedded manifest handles DPI and the Common Controls v6 opt-in.
    target_link_libraries(WSnip PRIVATE delayimp)
    target_link_options(WSnip PRIVATE /MANIFEST:NO /DELAYLOAD:d3d11.dll /DELAYLOAD:dxgi.dll /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll /DELAYLOAD:wevtapi.dll)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(WSnipCollageTests tests/collage.cpp)
    target_link_libraries(WSnipCollageTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipCollageTests PRIVATE -static)
    endif()
    add_test(NAME WSnipCollageTests COMMAND WSnipCollageTests)
    add_executable(WSnipCollageViewerDesktopTests tests/collage_viewer_desktop.cpp resources/test_search_picker.rc)
    target_link_libraries(WSnipCollageViewerDesktopTests PRIVATE wsnip_win comdlg32 imm32 oleacc)
    if(MINGW)
        target_link_options(WSnipCollageViewerDesktopTests PRIVATE -static)
    endif()
    add_test(NAME WSnipCollageViewerDesktopTests COMMAND WSnipCollageViewerDesktopTests)
    set_tests_properties(WSnipCollageViewerDesktopTests PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipImageExportTests tests/image_export.cpp)
    target_link_libraries(WSnipImageExportTests PRIVATE wsnip_win psapi)
    if(MINGW)
        target_link_options(WSnipImageExportTests PRIVATE -static)
    endif()
    add_test(NAME WSnipImageExportTests COMMAND WSnipImageExportTests)
    add_executable(WSnipAnnotationEditorTests tests/annotation_editor.cpp resources/test_manifest.rc)
    target_include_directories(WSnipAnnotationEditorTests PRIVATE resources)
    target_link_libraries(WSnipAnnotationEditorTests PRIVATE wsnip_win comdlg32 imm32 oleacc ws2_32)
    if(MINGW)
        target_link_options(WSnipAnnotationEditorTests PRIVATE -static)
    elseif(MSVC)
        target_link_options(WSnipAnnotationEditorTests PRIVATE /MANIFEST:NO)
    endif()
    add_test(NAME WSnipAnnotationEditorTests COMMAND WSnipAnnotationEditorTests)
    set_tests_properties(WSnipAnnotationEditorTests PROPERTIES TIMEOUT 25)
    add_test(NAME WSnipCaptureToolsDesktopTests COMMAND WSnipAnnotationEditorTests --capture)
    set_tests_properties(WSnipCaptureToolsDesktopTests PROPERTIES TIMEOUT 35 SKIP_RETURN_CODE 77 LABELS desktop
        RUN_SERIAL TRUE WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_executable(WSnipTests tests/main.cpp)
    target_link_libraries(WSnipTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipTests PRIVATE -static)
    endif()
    add_test(NAME WSnipTests COMMAND WSnipTests)
    add_test(NAME WSnipControlProbeDesktopTests COMMAND WSnipTests --control-probe-desktop)
    set_tests_properties(WSnipControlProbeDesktopTests PROPERTIES TIMEOUT 12 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipScrollTests tests/scroll.cpp tests/scroll_capture_activity.cpp tests/scroll_readback.cpp tests/scroll_centered.cpp tests/scroll_sticky_directory.cpp tests/scroll_navigation.cpp tests/scroll_auto_pilot.cpp tests/scroll_guidance.cpp tests/scroll_gutters.cpp tests/scroll_patterned_window.cpp tests/scroll_expanding_directory.cpp tests/scroll_corner.cpp tests/scroll_banner.cpp tests/scroll_history.cpp tests/scroll_article_edges.cpp tests/scroll_header_shadow.cpp tests/scroll_motion.cpp src/win/long_shot_layout.cpp)
    target_link_libraries(WSnipScrollTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipScrollTests PRIVATE -static)
    endif()
    add_test(NAME WSnipScrollTests COMMAND WSnipScrollTests)
    add_subdirectory(tests/scroll-replay)
    add_executable(WSnipScrollExportTests tests/scroll_export.cpp)
    target_link_libraries(WSnipScrollExportTests PRIVATE wsnip_win psapi)
    if(MINGW)
        target_link_options(WSnipScrollExportTests PRIVATE -static)
    endif()
    add_test(NAME WSnipScrollExportTests COMMAND WSnipScrollExportTests)
    add_executable(WSnipScrollDesktopTests tests/scroll_desktop.cpp src/win/long_shot.cpp src/win/long_shot_bar.cpp
        src/win/long_shot_guidance.cpp src/win/scroll_sampler.cpp)
    target_link_libraries(WSnipScrollDesktopTests PRIVATE wsnip_win)
    target_compile_definitions(WSnipScrollDesktopTests PRIVATE WSNIP_TEST_SCROLL_SAMPLES)
    if(MINGW)
        target_link_options(WSnipScrollDesktopTests PRIVATE -static)
    endif()
    add_test(NAME WSnipScrollDesktopTests COMMAND WSnipScrollDesktopTests)
    set_tests_properties(WSnipScrollDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipIdleRefreshDesktopTests COMMAND WSnipScrollDesktopTests --idle-refresh)
    set_tests_properties(WSnipIdleRefreshDesktopTests PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipFooterDesktopTests COMMAND WSnipScrollDesktopTests --footer)
    set_tests_properties(WSnipFooterDesktopTests PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipWholeEdgeDesktopTests COMMAND WSnipScrollDesktopTests --whole-edge)
    set_tests_properties(WSnipWholeEdgeDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipScrollbarEdgeDesktopTests COMMAND WSnipScrollDesktopTests --scrollbar-edge)
    set_tests_properties(WSnipScrollbarEdgeDesktopTests PROPERTIES TIMEOUT 50 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipStickyDirectoryDesktopTests COMMAND WSnipScrollDesktopTests --late-directory)
    set_tests_properties(WSnipStickyDirectoryDesktopTests PROPERTIES TIMEOUT 35 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipStoppingSidebarDesktopTests COMMAND WSnipScrollDesktopTests --stopping-sidebar)
    set_tests_properties(WSnipStoppingSidebarDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipCenteredMenusDesktopTests COMMAND WSnipScrollDesktopTests --centered-menus)
    set_tests_properties(WSnipCenteredMenusDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipDelayedScanDesktopTests COMMAND WSnipScrollDesktopTests --delayed-scan)
    set_tests_properties(WSnipDelayedScanDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipFoldbackDirectoryDesktopTests COMMAND WSnipScrollDesktopTests --foldback-directory)
    set_tests_properties(WSnipFoldbackDirectoryDesktopTests PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipWiderArticleDesktopTests COMMAND WSnipScrollDesktopTests --wider-article)
    set_tests_properties(WSnipWiderArticleDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipShadedArticleDesktopTests COMMAND WSnipScrollDesktopTests --shaded-article)
    set_tests_properties(WSnipShadedArticleDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipBoundedDirectoryDesktopTests COMMAND WSnipScrollDesktopTests --bounded-directory)
    set_tests_properties(WSnipBoundedDirectoryDesktopTests PROPERTIES TIMEOUT 65 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipExpandingDirectoryDesktopTests COMMAND WSnipScrollDesktopTests --expanding-directory)
    set_tests_properties(WSnipExpandingDirectoryDesktopTests PROPERTIES TIMEOUT 55 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipCornerNoticeDesktopTests COMMAND WSnipScrollDesktopTests --corner-notice)
    set_tests_properties(WSnipCornerNoticeDesktopTests PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipAutoScrollDesktopTests COMMAND WSnipScrollDesktopTests --auto-scroll)
    set_tests_properties(WSnipAutoScrollDesktopTests PROPERTIES TIMEOUT 75 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipWheelTakeoverDesktopTests COMMAND WSnipScrollDesktopTests --wheel-takeover)
    add_test(NAME WSnipWheelDirectionDesktopTests COMMAND WSnipScrollDesktopTests --wheel-direction)
    set_tests_properties(WSnipWheelTakeoverDesktopTests WSnipWheelDirectionDesktopTests
        PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipLateSideDesktopTests COMMAND WSnipScrollDesktopTests --late-side)
    set_tests_properties(WSnipLateSideDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipShortRepaintDesktopTests COMMAND WSnipScrollDesktopTests --short-repaint)
    set_tests_properties(WSnipShortRepaintDesktopTests PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipEdgeFlingDesktopTests COMMAND WSnipScrollDesktopTests --edge-fling)
    set_tests_properties(WSnipEdgeFlingDesktopTests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipSplitPageDesktopTests COMMAND WSnipScrollDesktopTests --split-page)
    set_tests_properties(WSnipSplitPageDesktopTests PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipMultipleGapsDesktopTests COMMAND WSnipScrollDesktopTests --multiple-gaps)
    set_tests_properties(WSnipMultipleGapsDesktopTests PROPERTIES TIMEOUT 65 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipPatternedWindowDesktopTests COMMAND WSnipScrollDesktopTests --patterned-window)
    set_tests_properties(WSnipPatternedWindowDesktopTests PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipColumnEndsDesktopTests COMMAND WSnipScrollDesktopTests --column-ends)
    set_tests_properties(WSnipColumnEndsDesktopTests PROPERTIES TIMEOUT 55 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipInitialEdgeDesktopTests COMMAND WSnipScrollDesktopTests --initial-edge)
    set_tests_properties(WSnipInitialEdgeDesktopTests PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipPageEndsDesktopTests COMMAND WSnipScrollDesktopTests --page-ends)
    set_tests_properties(WSnipPageEndsDesktopTests PROPERTIES TIMEOUT 100 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipScrollGuidanceDesktopTests COMMAND WSnipScrollDesktopTests --pause-guidance)
    set_tests_properties(WSnipScrollGuidanceDesktopTests PROPERTIES TIMEOUT 50 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_executable(WSnipRecordingAreaDesktopTests tests/recording_area_desktop.cpp)
    target_link_libraries(WSnipRecordingAreaDesktopTests PRIVATE wsnip_win comdlg32 oleacc imm32)
    if(MINGW)
        target_link_options(WSnipRecordingAreaDesktopTests PRIVATE -static)
    endif()
    add_test(NAME WSnipRecordingAreaDesktopTests COMMAND WSnipRecordingAreaDesktopTests)
    set_tests_properties(WSnipRecordingAreaDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipRecordingTests tests/recording.cpp)
    target_link_libraries(WSnipRecordingTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipRecordingTests PRIVATE -static)
    endif()
    add_test(NAME WSnipRecordingTests COMMAND WSnipRecordingTests)
    # The synthetic devices and diagnostic sink never access the user's hardware or logs.
    add_executable(WSnipAudioCaptureTests tests/audio_capture.cpp src/win/audio_capture.cpp)
    target_compile_definitions(WSnipAudioCaptureTests PRIVATE $<TARGET_PROPERTY:wsnip_win,INTERFACE_COMPILE_DEFINITIONS>)
    target_link_libraries(WSnipAudioCaptureTests PRIVATE wsnip_core ole32 uuid)
    if(MINGW)
        target_link_options(WSnipAudioCaptureTests PRIVATE -static)
    endif()
    add_test(NAME WSnipAudioCaptureTests COMMAND WSnipAudioCaptureTests)
    add_executable(WSnipMp4Tests tests/mp4.cpp)
    target_link_libraries(WSnipMp4Tests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipMp4Tests PRIVATE -static)
    endif()
    add_test(NAME WSnipMp4Tests COMMAND WSnipMp4Tests)
    set_tests_properties(WSnipMp4Tests PROPERTIES TIMEOUT 45)
    add_executable(WSnipOcrTests tests/ocr.cpp)
    target_link_libraries(WSnipOcrTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipOcrTests PRIVATE -municode -static)
    endif()
    add_test(NAME WSnipOcrTests COMMAND WSnipOcrTests)
    set_tests_properties(WSnipOcrTests PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_executable(WSnipTextTaskTests tests/text_tasks.cpp)
    target_link_libraries(WSnipTextTaskTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipTextTaskTests PRIVATE -static)
    endif()
    add_test(NAME WSnipTextTaskTests COMMAND WSnipTextTaskTests)
    add_executable(WSnipSelectionActionBarTests tests/selection_action_bar.cpp)
    target_link_libraries(WSnipSelectionActionBarTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipSelectionActionBarTests PRIVATE -static)
    endif()
    add_test(NAME WSnipSelectionActionBarTests COMMAND WSnipSelectionActionBarTests)
    add_executable(WSnipMarkdownRunsTests tests/markdown_runs.cpp)
    target_link_libraries(WSnipMarkdownRunsTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipMarkdownRunsTests PRIVATE -static)
    endif()
    add_test(NAME WSnipMarkdownRunsTests COMMAND WSnipMarkdownRunsTests)
    add_executable(WSnipParityCoreWaveTests tests/parity_core_wave.cpp)
    target_link_libraries(WSnipParityCoreWaveTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipParityCoreWaveTests PRIVATE -static)
    endif()
    add_test(NAME WSnipParityCoreWaveTests COMMAND WSnipParityCoreWaveTests)
    add_executable(WSnipTranslationTests tests/translation.cpp tests/signed_translation.cpp tests/caiyun_translation.cpp
        tests/niutrans_translation.cpp tests/webhook_translation.cpp tests/web_translation.cpp tests/translation_models.cpp)
    target_link_libraries(WSnipTranslationTests PRIVATE wsnip_win ws2_32)
    if(MINGW)
        target_link_options(WSnipTranslationTests PRIVATE -static)
    endif()
    add_test(NAME WSnipTranslationTests COMMAND WSnipTranslationTests)
    set_tests_properties(WSnipTranslationTests PROPERTIES TIMEOUT 20)
    add_executable(WSnipCloudOcrTests tests/cloud_ocr.cpp)
    target_link_libraries(WSnipCloudOcrTests PRIVATE wsnip_win ws2_32)
    if(MINGW)
        target_link_options(WSnipCloudOcrTests PRIVATE -static)
    endif()
    add_test(NAME WSnipCloudOcrTests COMMAND WSnipCloudOcrTests)
    set_tests_properties(WSnipCloudOcrTests PROPERTIES TIMEOUT 20)
    add_executable(WSnipReleaseCheckTests tests/release_check.cpp)
    target_link_libraries(WSnipReleaseCheckTests PRIVATE wsnip_win ws2_32)
    if(MINGW)
        target_link_options(WSnipReleaseCheckTests PRIVATE -static)
    endif()
    add_test(NAME WSnipReleaseCheckTests COMMAND WSnipReleaseCheckTests)
    set_tests_properties(WSnipReleaseCheckTests PROPERTIES TIMEOUT 20)
    add_executable(WSnipDiagnosticTests tests/diagnostics.cpp src/win/settings_tools.cpp resources/diagnostic_dialog.rc)
    target_link_libraries(WSnipDiagnosticTests PRIVATE wsnip_win oleacc)
    target_include_directories(WSnipDiagnosticTests PRIVATE resources)
    if(MINGW)
        target_link_options(WSnipDiagnosticTests PRIVATE -static)
    endif()
    add_test(NAME WSnipDiagnosticTests COMMAND WSnipDiagnosticTests)
    add_test(NAME WSnipDiagnosticDesktopTests COMMAND WSnipDiagnosticTests --keyboard)
    set_tests_properties(WSnipDiagnosticTests PROPERTIES TIMEOUT 15)
    set_tests_properties(WSnipDiagnosticDesktopTests PROPERTIES TIMEOUT 15 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_executable(WSnipPreferencesTests tests/preferences.cpp tests/selection_prompt.cpp src/win/selection_prompt.cpp)
    target_link_libraries(WSnipPreferencesTests PRIVATE wsnip_win oleacc)
    if(MINGW)
        target_link_options(WSnipPreferencesTests PRIVATE -static)
    endif()
    add_test(NAME WSnipPreferencesTests COMMAND WSnipPreferencesTests)
    add_executable(WSnipDictionaryTests tests/dictionary.cpp)
    target_link_libraries(WSnipDictionaryTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipDictionaryTests PRIVATE -static)
    endif()
    add_test(NAME WSnipDictionaryTests COMMAND WSnipDictionaryTests)
    add_executable(WSnipBarcodeTests tests/barcode.cpp)
    target_link_libraries(WSnipBarcodeTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipBarcodeTests PRIVATE -static)
    endif()
    add_test(NAME WSnipBarcodeTests COMMAND WSnipBarcodeTests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/barcodes.png")
    add_executable(WSnipVisualSnapTests tests/visual_snap.cpp)
    target_link_libraries(WSnipVisualSnapTests PRIVATE wsnip_core)
    if(MINGW)
        target_link_options(WSnipVisualSnapTests PRIVATE -static)
    endif()
    add_test(NAME WSnipVisualSnapTests COMMAND WSnipVisualSnapTests)
    add_executable(WSnipHdrTests tests/hdr.cpp)
    target_link_libraries(WSnipHdrTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipHdrTests PRIVATE -municode -static)
    endif()
    add_test(NAME WSnipHdrTests COMMAND WSnipHdrTests)
    add_test(NAME WSnipHdrDesktopTests COMMAND WSnipHdrTests --desktop)
    set_tests_properties(WSnipHdrDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipWindowCaptureTests tests/window_capture.cpp)
    target_link_libraries(WSnipWindowCaptureTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipWindowCaptureTests PRIVATE -municode -static)
    endif()
    add_test(NAME WSnipWindowCaptureTests COMMAND WSnipWindowCaptureTests)
    set_tests_properties(WSnipWindowCaptureTests PROPERTIES TIMEOUT 75 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipRegionWithoutPointerTests COMMAND WSnipWindowCaptureTests --without-pointer)
    set_tests_properties(WSnipRegionWithoutPointerTests PROPERTIES TIMEOUT 15 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_executable(WSnipLiveTextTests tests/live_text_desktop.cpp tests/capture_startup_desktop.cpp
        tests/pin_view_desktop.cpp tests/pin_annotation_desktop.cpp resources/test_search_picker.rc src/win/pin.cpp src/win/pin_geometry.cpp src/win/pin_hover.cpp src/win/pin_text.cpp src/win/history_preview.cpp)
    target_link_libraries(WSnipLiveTextTests PRIVATE wsnip_win comctl32 comdlg32 oleacc imm32)
    if(MINGW)
        target_link_options(WSnipLiveTextTests PRIVATE -municode -static)
    endif()
    add_test(NAME WSnipLiveTextTests COMMAND WSnipLiveTextTests)
    set_tests_properties(WSnipLiveTextTests PROPERTIES TIMEOUT 50 SKIP_RETURN_CODE 77 LABELS desktop)
    add_test(NAME WSnipCaptureStartupDesktopTests COMMAND WSnipLiveTextTests --capture-startup)
    set_tests_properties(WSnipCaptureStartupDesktopTests PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE LABELS desktop)
    add_test(NAME WSnipPinViewDesktopTests COMMAND WSnipLiveTextTests --pin-view)
    set_tests_properties(WSnipPinViewDesktopTests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipClipboardTests tests/clipboard_desktop.cpp)
    target_link_libraries(WSnipClipboardTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipClipboardTests PRIVATE -static)
    endif()
    add_test(NAME WSnipClipboardTests COMMAND WSnipClipboardTests)
    set_tests_properties(WSnipClipboardTests PROPERTIES TIMEOUT 25 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipOcrReviewTests tests/ocr_review_desktop.cpp resources/test_search_picker.rc src/win/ocr_window.cpp src/win/ocr_window_layout.cpp
        src/win/ocr_window_recognition.cpp src/win/ocr_window_translation.cpp src/win/brief_notice.cpp src/win/result_window_pin.cpp)
    target_link_libraries(WSnipOcrReviewTests PRIVATE wsnip_win comctl32 oleacc ws2_32)
    if(MINGW)
        target_link_options(WSnipOcrReviewTests PRIVATE -municode -static)
    endif()
    add_test(NAME WSnipOcrReviewTests COMMAND WSnipOcrReviewTests)
    set_tests_properties(WSnipOcrReviewTests PROPERTIES TIMEOUT 55 SKIP_RETURN_CODE 77 LABELS desktop)
    add_test(NAME WSnipOcrReviewMessageTests COMMAND WSnipOcrReviewTests --messages-only)
    set_tests_properties(WSnipOcrReviewMessageTests PROPERTIES TIMEOUT 55)
    add_executable(WSnipSelectionCopyTests tests/translation_selection_desktop.cpp)
    target_link_libraries(WSnipSelectionCopyTests PRIVATE wsnip_win)
    if(MINGW)
        target_link_options(WSnipSelectionCopyTests PRIVATE -static)
    endif()
    add_test(NAME WSnipSelectionCopyTests COMMAND WSnipSelectionCopyTests)
    add_test(NAME WSnipSelectionMenuTests COMMAND WSnipSelectionCopyTests --menu-only)
    set_tests_properties(WSnipSelectionMenuTests PROPERTIES TIMEOUT 25)
    set_tests_properties(WSnipSelectionCopyTests PROPERTIES TIMEOUT 25 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipTextFormatTests tests/translation_source_window.cpp tests/translation_richedit.cpp tests/translation_window_layout.cpp
        resources/test_search_picker.rc ${wsnip_translation_window_sources}
        src/win/result_window_pin.cpp src/win/brief_notice.cpp)
    target_link_libraries(WSnipTextFormatTests PRIVATE wsnip_win comctl32 comdlg32 oleacc ws2_32)
    if(MINGW)
        target_link_options(WSnipTextFormatTests PRIVATE -static)
    endif()
    add_test(NAME WSnipTextFormatTests COMMAND WSnipTextFormatTests)
    add_test(NAME WSnipTranslationLayoutTests COMMAND WSnipTextFormatTests --layout-only)
    add_test(NAME WSnipTextFormatDesktopTests COMMAND WSnipTextFormatTests --keyboard)
    set_tests_properties(WSnipTextFormatTests PROPERTIES TIMEOUT 45)
    # The layout matrix performs 256 native window resizes, including DPI and focus changes.
    set_tests_properties(WSnipTranslationLayoutTests PROPERTIES TIMEOUT 120)
    set_tests_properties(WSnipTextFormatDesktopTests PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 LABELS desktop)
    add_executable(WSnipSettingsTests tests/settings.cpp tests/settings_layout.cpp tests/settings_views.cpp tests/tray_glyph.cpp resources/test_search_picker.rc ${wsnip_settings_sources})
    target_link_libraries(WSnipSettingsTests PRIVATE wsnip_win comctl32 comdlg32 imm32 oleacc ws2_32)
    if(MINGW)
        target_link_options(WSnipSettingsTests PRIVATE -municode -static)
    endif()
    # The header test already checks every settings page in both languages.
    add_test(NAME WSnipSettingsTests COMMAND WSnipSettingsTests --services-only)
    add_test(NAME WSnipSettingsHeaderTests COMMAND WSnipSettingsTests --header-only)
    add_test(NAME WSnipSettingsLayoutTests COMMAND WSnipSettingsTests --layout-only)
    set_tests_properties(WSnipSettingsHeaderTests WSnipSettingsLayoutTests PROPERTIES TIMEOUT 30)
    set_tests_properties(WSnipSettingsTests PROPERTIES TIMEOUT 35)
    if(MINGW)
        foreach(target WSnipTests WSnipPreferencesTests WSnipDiagnosticTests)
            target_sources(${target} PRIVATE resources/test_manifest.rc)
            target_include_directories(${target} PRIVATE resources)
        endforeach()
    endif()
    # Use the same DPI awareness and Common Controls v6 as the shipped capture panels on both toolchains.
    foreach(target WSnipRecordingAreaDesktopTests WSnipScrollDesktopTests)
        target_sources(${target} PRIVATE resources/test_manifest.rc)
    endforeach()
    foreach(target WSnipTextFormatTests WSnipOcrReviewTests WSnipSettingsTests WSnipCollageViewerDesktopTests WSnipLiveTextTests WSnipRecordingAreaDesktopTests WSnipScrollDesktopTests)
        target_include_directories(${target} PRIVATE resources)
        if(MSVC)
            target_link_options(${target} PRIVATE /MANIFEST:NO)
        endif()
    endforeach()
endif()

foreach(target wsnip_core wsnip_win WSnip WSnipTests WSnipAnnotationEditorTests WSnipImageExportTests WSnipScrollTests WSnipScrollExportTests WSnipScrollDesktopTests WSnipRecordingTests WSnipRecordingAreaDesktopTests WSnipAudioCaptureTests WSnipMp4Tests WSnipCollageTests WSnipCollageViewerDesktopTests WSnipOcrTests WSnipBarcodeTests WSnipTextTaskTests WSnipSelectionActionBarTests WSnipMarkdownRunsTests WSnipParityCoreWaveTests WSnipTranslationTests WSnipCloudOcrTests WSnipReleaseCheckTests WSnipDiagnosticTests WSnipPreferencesTests WSnipDictionaryTests WSnipVisualSnapTests WSnipHdrTests WSnipWindowCaptureTests WSnipLiveTextTests WSnipClipboardTests WSnipOcrReviewTests WSnipSettingsTests WSnipTextFormatTests WSnipSelectionCopyTests)
    if(TARGET ${target})
        if(MSVC)
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/permissive-;/EHsc>")
        else()
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>")
        endif()
    endif()
endforeach()

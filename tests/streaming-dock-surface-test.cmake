foreach(required
    MAIN_DOCK_CPP
    MAIN_DOCK_HPP
    STREAM_CONTROLS_CPP
    STREAM_CONTROLS_HPP
    STREAM_CONTROL_ASSETS_HPP
    STREAM_CONTROL_VISUALS_HPP)
  if(NOT DEFINED ${required} OR NOT EXISTS "${${required}}")
    message(FATAL_ERROR "${required} must point to an existing source file")
  endif()
endforeach()

file(READ "${MAIN_DOCK_CPP}" main_dock_cpp)
file(READ "${MAIN_DOCK_HPP}" main_dock_hpp)
file(READ "${STREAM_CONTROLS_CPP}" controls_cpp)
file(READ "${STREAM_CONTROLS_HPP}" controls_hpp)
file(READ "${STREAM_CONTROL_ASSETS_HPP}" assets_hpp)
file(READ "${STREAM_CONTROL_VISUALS_HPP}" visuals_hpp)

if(NOT main_dock_cpp MATCHES "dskStreamingToolbar" OR
   NOT main_dock_cpp MATCHES "dskStreamingPageLabel" OR
   NOT main_dock_cpp MATCHES "toolbarLayout->addWidget\\(menuButton_\\)" OR
   NOT main_dock_cpp MATCHES "toolbarLayout->addWidget\\(streamControls_->allToggleButton\\(\\)\\)")
  message(FATAL_ERROR "Settings, the page label, and Start/Stop All must share the compact control bar")
endif()
string(FIND "${main_dock_cpp}" "layout->addWidget(pages_, 1);" pages_layout_position)
string(FIND "${main_dock_cpp}" "layout->addWidget(toolbarHost);" toolbar_layout_position)
if(pages_layout_position EQUAL -1 OR toolbar_layout_position EQUAL -1 OR
   toolbar_layout_position LESS pages_layout_position)
  message(FATAL_ERROR "The Controls and Start/Stop All bar must sit below the streaming target cards")
endif()
if(NOT main_dock_cpp MATCHES "localizedText\\(\"DSKMultistream.Dock\", \"DSK Streaming\"\\)" OR
   NOT main_dock_cpp MATCHES "dock->setWindowTitle\\(dockTitle\\)")
  message(FATAL_ERROR "The actual OBS dock must retain the same localized title on every page")
endif()
foreach(required_legal_url
    "https://dsk.dasoku.org/privacy"
    "https://dsk.dasoku.org/terms"
    "https://security.google.com/settings/security/permissions"
    "https://www.twitch.tv/p/terms-of-service#simulcasting")
  string(FIND "${main_dock_cpp}" "${required_legal_url}" legal_url_position)
  if(legal_url_position EQUAL -1)
    message(FATAL_ERROR "The settings menu must keep the legal/support URL available: ${required_legal_url}")
  endif()
endforeach()
if(NOT controls_cpp MATCHES "widgets.details->setAccessibleDescription\\(detail\\)" OR
   NOT controls_cpp MATCHES "detail.toHtmlEscaped\\(\\)")
  message(FATAL_ERROR "Clipped stream status text must remain available in a plain text tooltip and accessible description")
endif()
if(controls_cpp MATCHES "stopAll_" OR controls_hpp MATCHES "stopAll_")
  message(FATAL_ERROR "Start All and Stop All must be one state-dependent control")
endif()
if(NOT controls_cpp MATCHES "allToggle_->setText" OR NOT controls_hpp MATCHES "allToggle_")
  message(FATAL_ERROR "The all-stream control must update its label from current state")
endif()
if(NOT controls_cpp MATCHES "setFixedSize\\(42, 30\\)" OR
   controls_cpp MATCHES "setMinimumSize\\(164, 84\\)")
  message(FATAL_ERROR "Per-stream action controls must use the compact icon-button footprint")
endif()
if(NOT controls_cpp MATCHES "name->setMinimumWidth\\(0\\)" OR
   NOT controls_cpp MATCHES "details->setSizePolicy\\(QSizePolicy::Ignored" OR
   NOT controls_cpp MATCHES "statusLine->setSizePolicy\\(QSizePolicy::Ignored" OR
   NOT controls_cpp MATCHES "actionBar->setFixedWidth\\(80\\)" OR
   NOT controls_cpp MATCHES "actionBar->setSizePolicy\\(QSizePolicy::Fixed")
  message(FATAL_ERROR "Narrow docks must reserve the action controls while allowing status text to shrink")
endif()
if(controls_cpp MATCHES "dskTargetOverflow" OR controls_hpp MATCHES "QToolButton \\*menu")
  message(FATAL_ERROR "The new card design must consolidate actions into the chevron menu")
endif()

foreach(required_surface
    dskStreamingControlSurface
    dskStreamingRowsViewport
    dskTargetPrimaryAction
    dskTargetActionMenu
    dskTargetName
    dskTargetState)
  if(NOT controls_cpp MATCHES "${required_surface}")
    message(FATAL_ERROR "Reference streaming design is missing ${required_surface}")
  endif()
endforeach()
if(NOT controls_cpp MATCHES "QScrollArea" OR
   NOT controls_cpp MATCHES "setWidgetResizable\\(true\\)")
  message(FATAL_ERROR "The compact card stack must remain usable when the target count exceeds the dock height")
endif()
if(NOT controls_cpp MATCHES "#2ed47a" OR
   NOT controls_cpp MATCHES "Bahnschrift")
  message(FATAL_ERROR "The reference green status accent and display typography must be present")
endif()
if(main_dock_cpp MATCHES "StreamingDockTitleBar" OR
   main_dock_cpp MATCHES "dskStreamingTitleBar" OR
   main_dock_cpp MATCHES "dock-menu-button.png" OR
   main_dock_cpp MATCHES "Float dock" OR
   main_dock_cpp MATCHES "Hide dock")
  message(FATAL_ERROR "OBS already supplies the dock title and float menu, so the streaming surface must not duplicate them")
endif()
if(controls_cpp MATCHES "PerforatedRail" OR
   controls_cpp MATCHES "dskTargetCyanDivider" OR
   NOT controls_cpp MATCHES "setMinimumHeight\\(50\\)" OR
   NOT controls_cpp MATCHES "details->setWordWrap\\(true\\)" OR
   controls_cpp MATCHES "setMinimumHeight\\(254\\)")
  message(FATAL_ERROR "Target rows must use the compact rounded cards with a 50px minimum height, wrapping status text, and no rail or divider")
endif()
if(NOT main_dock_cpp MATCHES "layout->setContentsMargins\\(0, 0, 0, 0\\)" OR
   NOT main_dock_cpp MATCHES "MainDock [{] background-color: #080c0f; border: 0; [}]" OR
   NOT main_dock_cpp MATCHES "dskStreamingToolbarHost" OR
   NOT main_dock_cpp MATCHES "toolbarHost->setFixedHeight\\(60\\)" OR
   NOT main_dock_cpp MATCHES "toolbarHostLayout->setContentsMargins\\(5, 5, 5, 5\\)" OR
   NOT main_dock_cpp MATCHES "QWidget#dskStreamingToolbarHost \\{ background-color: #080c0f; border: 0; \\}" OR
   NOT main_dock_cpp MATCHES "toolbarLayout->setContentsMargins\\(6, 4, 8, 4\\)" OR
   NOT main_dock_cpp MATCHES "setFixedSize\\(22, 22\\)" OR
   NOT main_dock_cpp MATCHES "toolbar->setFixedHeight\\(50\\)" OR
   NOT controls_cpp MATCHES "setFixedSize\\(90, 28\\)" OR
   NOT controls_cpp MATCHES "layout->setContentsMargins\\(10, 4, 10, 4\\)" OR
   NOT controls_cpp MATCHES "layout->setHorizontalSpacing\\(8\\)" OR
   NOT controls_cpp MATCHES "actionLayout->setSpacing\\(6\\)")
  message(FATAL_ERROR "Card gutters must not be confused with dock or card-content padding")
endif()
if(NOT controls_cpp MATCHES "buttons_->setContentsMargins\\(5, 5, 5, 0\\)" OR
   NOT controls_cpp MATCHES "buttons_->setSpacing\\(5\\)")
  message(FATAL_ERROR "Target-card horizontal gutters must equal their 5px vertical spacing")
endif()
if(NOT main_dock_cpp MATCHES "stop:0 #1a202b, stop:0.5 #141a24, stop:1 #1b212c" OR
   NOT main_dock_cpp MATCHES "border: 1px solid #2d3541" OR
   NOT main_dock_cpp MATCHES "border-radius: 9px")
  message(FATAL_ERROR "The Controls bar must use the same framed card surface as each target")
endif()
if(NOT main_dock_cpp MATCHES "Bahnschrift[^']*Condensed" OR
   NOT controls_cpp MATCHES "Bahnschrift[^']*Condensed")
  message(FATAL_ERROR "The reference design requires the narrower condensed display face")
endif()

get_filename_component(source_ui_dir "${STREAM_CONTROLS_CPP}" DIRECTORY)
get_filename_component(source_dir "${source_ui_dir}" DIRECTORY)
get_filename_component(repo_dir "${source_dir}" DIRECTORY)
foreach(asset
    settings-button.png
    youtube-icons-2x.png
    twitch-glitch-purple.png
    kick-icon-green.png)
  if(NOT EXISTS "${repo_dir}/data/ui/${asset}")
    message(FATAL_ERROR "Reference button asset is missing: ${asset}")
  endif()
endforeach()
file(SHA256 "${repo_dir}/data/ui/kick-icon-green.png" kick_icon_sha256)
if(NOT kick_icon_sha256 STREQUAL "c69a9134c1dab882b09ec0d37ec8b0c27ce0060c49958584a2a3e976e0bb5a10")
  message(FATAL_ERROR "The official Kick icon must remain byte-for-byte identical to the Brand Hub asset")
endif()
if(NOT visuals_hpp MATCHES "youtube-icons-2x.png" OR
   NOT visuals_hpp MATCHES "twitch-glitch-purple.png" OR
   NOT visuals_hpp MATCHES "kick-icon-green.png" OR
   NOT visuals_hpp MATCHES "kickOfficialIcon" OR
   NOT visuals_hpp MATCHES "QImageReader" OR
   NOT visuals_hpp MATCHES "setScaledSize" OR
   NOT visuals_hpp MATCHES "drawNeutralKickGlyph" OR
   NOT visuals_hpp MATCHES "drawNeutralBadgeFrame\\(painter\\)" OR
   NOT visuals_hpp MATCHES "drawNeutralMonogram\\(painter, QStringLiteral\\(\"K\"\\)\\)" OR
   NOT visuals_hpp MATCHES "tiktok-personal.png" OR
   NOT visuals_hpp MATCHES "normalizedPlatformId" OR
   NOT visuals_hpp MATCHES "drawNeutralTikTokGlyph" OR
   NOT visuals_hpp MATCHES "QDesktopServices::openUrl" OR
   NOT visuals_hpp MATCHES "Qt::KeepAspectRatio" OR
   visuals_hpp MATCHES "#ff2028" OR
   visuals_hpp MATCHES "#9146ff" OR
   visuals_hpp MATCHES "#25f4ee")
  message(FATAL_ERROR
    "Platform badges must use first-party YouTube/Twitch/Kick assets and an aligned neutral public TikTok glyph")
endif()
string(FIND "${controls_cpp}" "StreamControlsDock::RowWidgets StreamControlsDock::createObsNativeRow()" native_row_start)
if(native_row_start EQUAL -1)
  message(FATAL_ERROR "OBS native stream creation is missing")
endif()
string(SUBSTRING "${controls_cpp}" ${native_row_start} -1 native_controls)
string(FIND "${native_controls}" "void StreamControlsDock::updateObsNativeRow(" native_row_end)
if(native_row_end EQUAL -1)
  message(FATAL_ERROR "OBS native stream update is missing")
endif()
string(SUBSTRING "${native_controls}" 0 ${native_row_end} native_create)
if(NOT native_create MATCHES "widgets.actionMenu->setMenu" OR
   native_create MATCHES "widgets.actionMenu->hide" OR
   NOT native_create MATCHES "Controls.ObsSettingsHelp")
  message(FATAL_ERROR "The OBS native stream must keep the shared action layout and show where to edit its settings")
endif()
foreach(asset_reference
    settings-button.png)
  if(NOT main_dock_cpp MATCHES "${asset_reference}")
    message(FATAL_ERROR "Main dock must render the generated asset: ${asset_reference}")
  endif()
endforeach()
if(NOT controls_cpp MATCHES "new ReferenceAllButton" OR
   NOT controls_cpp MATCHES "new ReferenceActionButton" OR
   NOT controls_cpp MATCHES "new ReferenceMenuButton" OR
   NOT controls_cpp MATCHES "actionLayout->addWidget\\(actionMenu\\).*actionLayout->addWidget\\(button" OR
   NOT controls_cpp MATCHES "addWidget\\(badge, 0, 1, 2, 1, Qt::AlignCenter\\)" OR
   NOT assets_hpp MATCHES "class ReferenceAllButton" OR
   NOT assets_hpp MATCHES "class ReferenceActionButton" OR
   NOT assets_hpp MATCHES "class ReferenceMenuButton")
  message(FATAL_ERROR "The new reference requires centered icons, a chevron-first action group, and custom painted controls")
endif()
message(STATUS "Streaming dock uses the reference state-dependent control surface")

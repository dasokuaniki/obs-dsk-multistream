# Changelog

All notable user-facing changes are documented in this file.

## [0.5.6] - Public beta - 2026-12-27

[Windows x64 installer](https://dsk.dasoku.org/releases/DSK-Multistream-0.5.6-Windows-x64-Setup.exe) |
[Source used for this build](https://github.com/dasokuaniki/obs-dsk-multistream/tree/v0.5.6)

Installer SHA-256 `499c4c2d3f8ec5ac5a643565cad6d25255f0b9e56981e4fce8840d8798bfb511`

- Share the running OBS stream's video encoder with matching OBS Main outputs. Start OBS first or include it in Start All with stream delay off. Separate scenes, vertical video, audio and upload bandwidth have their own costs.

- Accept custom server URLs with a `?key=...` part, such as the ones TwitCasting issues. That part is saved with the stream key in Windows Credential Manager, not in the profile, and is hidden when the destination is edited again and in the connection lines OBS writes to its log. If the saved part is missing, DSK asks for the full URL instead of connecting without it.
- Keep the saved stream key when the same server URL is pasted again, and say so clearly when a different server needs its own key.
- Show which destinations use the DSK Horizontal scenes, and add a whole OBS scene to them from the source list.
- Change the title and categories together on one screen. Picking a category selects its destination.
- Change titles and categories with the accounts connected in destination settings. The title window no longer has its own login. Reconnect existing Twitch and Kick destinations once to grant title permission.
- Leave OBS out of Start All from the menu on the OBS row, for streaming only through DSK destinations. The choice is saved per OBS profile.
- Hide the OBS stream from Controls with a checkbox under the destination list, so the same service is not listed twice. A running OBS stream is always shown.
- Report a Kick title or category change as updated once Kick accepts it, because Kick can keep returning the old values.
- Use the same output names for YouTube as for the other destinations.
- Review the YouTube broadcast before the OBS stream starts when OBS is set to Custom with the same key as one enabled YouTube login destination. Otherwise OBS and the other destinations start as before, and a destination with the same key as OBS is left out.
- Change a broadcast's visibility and Auto-start in the broadcast picker, and add a thumbnail when preparing a YouTube reservation.
- Keep logins and stream keys when an OBS profile is renamed or duplicated.
- Keep the start buttons level with the menu button and stop OBS themes from clipping their lower edge.
- Renew an expired connection during a title change and confirm the result on the service before reporting it.
- Start a sole, verified private broadcast prepared by Comment Viewer without opening the broadcast picker. Public and unlisted broadcasts still require review.
- Avoid duplicate start notifications when reconnecting to the same YouTube broadcast.
- Restore preview resizing in maximized and full-screen OBS and open the reusable stream key picker after a manual refresh.

## [0.5.5] - Public beta - 2026-12-10

- Schedule a YouTube broadcast from the last completed broadcast that used the selected horizontal key. Review the copied settings and schedule before creating it. For dual output, check the vertical key in YouTube Studio before sending.
- Detect conflicting Auto-start reservations and recover a partly configured reservation after an interruption without submitting another creation request.
- Reload saved YouTube stream choices when editing a connected destination and clarify how Studio Auto-start works for horizontal and vertical output.

## [0.5.4] - Public beta - 2026-12-10

- Use one YouTube login destination for horizontal only, vertical only, or both. Dual output sends separate OBS scenes to two keys assigned to the same event in YouTube Studio.
- Automatically crop inherited landscape padding when fitting a portrait composition from a separate OBS scene into the vertical canvas. The original scene keeps its OBS dimensions.
- Keep paired YouTube destinations in preview until the broadcaster starts the event in YouTube Studio.

## [0.5.3] - Public beta - 2026-12-06

- Keep the DSK Streaming controls, including START ALL, visible when maximizing OBS with the horizontal and vertical docks stacked.
- Resize both previews after reopening the docks and keep the OBS menu and dock layout stable on Windows.
- Preserve manual dock sizing when restoring OBS from a maximized or full-screen window.

## [0.5.2] - Public beta - 2026-12-04

The signed Windows installer and corresponding source are available from [DSK LABS](https://dsk.dasoku.org/releases).

### Added

- Horizontal and vertical source flips in the DSK Horizontal and Vertical docks.
- Japanese labels and a source context menu for transform controls.
- A notice in the DSK Streaming dock while delayed streams finish sending buffered video.

### Fixed

- Delayed DSK stops wait for the active stream delay before applying the normal stop timeout.
- OBS 33 can reconfigure an idle DSK canvas without replacing it while another canvas is streaming.

## [0.5.1] - Public beta - 2026-10-17

### Fixed

- Opening Transform or OBS Link in DSK Vertical/Horizontal no longer increases
  the dock's minimum width. The controls wrap inside bounded scroll areas,
  including with long scene names and larger fonts.
- OBS Link status displays scene names as plain text and keeps the full text in
  a tooltip without forcing the surrounding OBS layout wider.

### Release identity

- This candidate includes the Horizontal functionality from the unreleased
  0.5.0 candidate. The earlier 0.5.0 signing input and tag remain unchanged;
  they do not contain this correction.

## [0.5.0] - Beta candidate - Unreleased

### Added

- DSK Horizontal: an independent 1920x1080 scene canvas and preview dock, in
  addition to OBS Main and DSK Vertical. Destinations can select any of the
  three outputs. Horizontal scenes, transforms, ordering and OBS links are
  separate from Vertical; audio continues to use the existing OBS mix.

### Fixed

- DSK dock placement, floating geometry and visibility are restored with OBS
  on startup. Only lightweight shells are registered early; canvas and browser
  contents still wait for OBS to finish loading.
- Clearing source selection in a canvas preview now stays cleared when OBS
  scene/source notifications refresh the editor, instead of selecting the
  first source again.
- The shared canvas toolbar measures the actual theme/font before switching
  between compact and wide layouts and repaints after its initial dock show.

### Compatibility

- Settings schema 2 preserves independent horizontal layouts. Back up the
  pre-upgrade DSK settings before upgrading. A rollback to 0.4.1 also requires
  restoring that backup; do not change only the schema number or output ID.
- OBS-native Twitch Dual Format still uses the existing Twitch control and
  the persistent DSK Vertical canvas. Horizontal does not create a second
  OBS-native Twitch connection.

## [0.4.1] - Beta - 2026-09-06

### Changed

- Release packaging now requires publisher-managed YouTube OAuth credentials and an explicitly pinned release signer.

## [0.4.0] - Beta - 2026-09-01

### Added

- DSK Vertical can now be selected as OBS's Additional Canvas for Twitch Dual
  Format with Enhanced Broadcasting.

### Changed

- The existing OBS-native Twitch row remains the single Twitch start/stop
  control in Dual Format mode. Independent DSK Twitch starts are suppressed to
  prevent a duplicate Twitch RTMP connection, while an already-running legacy
  connection can still be stopped safely.

## [0.3.8] - Beta

### Fixed

- Windows release builds now Authenticode-sign and timestamp the generated
  uninstaller with the same publisher certificate as the plugin DLL and setup
  executable.
- Release and installer E2E checks now reject a missing, unsigned, differently
  signed, or untimestamped generated uninstaller.

### Changed

- Release signing supports Inno Setup's external two-pass signed-uninstaller
  workflow so the plugin DLL, generated uninstaller, and final setup can all be
  signed on the private SSL.com signing host without depending on Windows CKA.

## [0.3.7] - Beta

### Fixed

- YouTube now resolves the selected broadcast and its bound stream key before
  RTMP starts. A single ready broadcast is used automatically, while multiple
  broadcasts require an explicit choice.
- When no ready broadcast exists, YouTube can create a new broadcast from the
  most recent compatible reusable completed broadcast without sending video to
  an unconfirmed key.
- The DSK Comments dock shell is registered before background Viewer discovery,
  preventing reconnect timing from changing the OBS dock layout or preview fit.
- Standard and Twitch-focused Comment Viewer installations keep their fixed,
  isolated loopback ports throughout each probe.

### Changed

- Account setup uses one `Connect` / `Disconnect` button and keeps YouTube data
  use and policy links visible without a redundant local consent checkbox.
- The public beta guide now reflects the approved Google OAuth application,
  current signing gate, and complete-removal behavior.

## [0.3.6] - Beta

### Fixed

- YouTube now imports a broadcast just created by DSK Comment Viewer before
  RTMP transmission while preserving manual selection and same-key Auto-start
  conflict protection.
- YouTube no longer shows a false selected-broadcast warning while the API is
  still propagating the stream from ready to active immediately after RTMP connects.
- The Vertical dock toolbar now compacts at narrow widths instead of forcing the
  main OBS preview to shrink excessively.

## [0.3.5] - Beta

### Fixed

- YouTube no longer shows a false selected-broadcast warning while the API is
  still propagating the stream from ready to active immediately after RTMP connects.
  The confirmed selection is retried for a bounded 10-second window before the
  existing safe warning is shown.

### Changed

- The Kick destination badge now uses Kick's unmodified official Green Icon from
  the first-party KICK Brand Hub. The bundled notice identifies the icon as a
  Kick-owned trademark asset outside the project's GPL license.

## [0.3.4] - Beta

### Fixed

- Google and Twitch login now keep the local OAuth callback listener available
  for 15 minutes, allowing manual verification screens to complete safely.
- Package validation now follows the public four-preset policy and can verify
  a safely named development-slot DLL without mistaking it for the release DLL.

### Changed

- The neutral public Kick badge now uses the same frame, spacing, and centered
  monochrome typography as the other fallback badges, without a trademark image
  or brand-color imitation.

## [0.3.3] - Beta

### Fixed

- YouTube now confirms the selected broadcast and checks conflicting Auto-start
  broadcasts before RTMP transmission, preventing another broadcast that shares
  the reusable stream key from starting first.
- YouTube account connection cannot begin until the user reviews the data-use
  links and explicitly allows DSK to access YouTube Live data.

### Changed

- The settings menu now links directly to DSK privacy and terms, Google access
  revocation, and Twitch simulcasting terms.
- The public Kick destination badge is a neutral DSK-drawn glyph instead of a
  trademark image copied from a third-party repository.
- The installer now includes the GPL license, privacy policy, simulcast guidance,
  third-party notices, limited-beta safety guide, and a guarded user-data removal tool.

### Security

- Normal uninstall keeps current-user settings and credentials for reinstall;
  an explicit complete-removal choice deletes only DSK Multistream profile files,
  module settings, and `DSK Multistream/` Credential Manager entries.
- Complete-removal path and credential allowlists reject non-standard locations,
  other-product prefixes, and reparse-point traversal.

## [0.3.2] - Beta

### Fixed

- The YouTube `Split archives every 11 h 30 min` mode now persists after saving and reopening a target.
- Comment Viewer is notified only after YouTube confirms the selected broadcast is live, and receives that broadcast ID so comments follow the selected or newly rotated frame.
- A newly rotated archive no longer risks immediately splitting again when YouTube temporarily omits its actual start time.
- A failed next-archive start now stops at a bounded attention state after the current archive is confirmed complete instead of repeatedly retrying forever.

### Changed

- YouTube login now uses the dedicated DSK Multistream desktop OAuth application owned by the DSKC Google Cloud project.
- Release builds accept both the publisher OAuth configuration format and Google's downloaded Desktop client JSON format.

### Security

- Comment Viewer OAuth credentials are no longer candidates for Multistream release builds; each product keeps separate Google OAuth ownership and credentials.

## [0.3.1] - Beta

### Fixed

- Hiding or rearranging the Vertical Layout dock now suspends its preview without repeatedly destroying the private OBS video canvas, preventing a preview-lifecycle crash during dock visibility changes.
- Final plugin unload still releases the private preview canvas in the required remove-then-release order.

## [0.3.0] - Beta

### Changed

- The plugin, Windows installer, package manifest, and download filename now identify this release as 0.3.0 instead of reusing the 0.2.0 version.
- This release is the uniquely versioned distribution of the beta that includes YouTube archive switching every 11 hours 30 minutes.

### Security

- Twitch and Kick login now use the permanent `auth.dasoku.org` relay and the dedicated Multistream OAuth applications instead of the retired shared relay registration.

## [0.2.0] - Beta

### Added

- YouTube reusable stream discovery after login, with a named stream selector that fills the ingest server and stream key.
- Optional YouTube archive rotation mode that moves a continuous RTMP upload to a new broadcast before the 12-hour archive boundary.
- Automatic DSK Comment Viewer detection and OBS Comments Dock integration when the viewer is installed.

### Changed

- YouTube stream lookup failures no longer block login or manual stream-key entry.
- Existing manually entered YouTube stream keys are preserved when they do not match a returned reusable stream.

### Security

- YouTube API stream metadata is bounded and validated before use, and stream keys are excluded from selector labels and logs.

## [0.1.0] - Beta

### Added

- Independent horizontal and vertical multistream outputs for OBS Studio 32.x.
- Twitch and Kick publisher login, YouTube OAuth support, and manual RTMP targets.
- Built-in 9:16 vertical layout editor and preview dock.
- Drag-and-drop ordering for Vertical Scenes and Sources, with OBS source-type icons.
- Windows installer with in-place updates and complete plugin uninstallation.
- Windows Credential Manager storage for stream keys and OAuth credentials.

### Security

- Release workflow prepared for origin-verified Authenticode signing of both the plugin DLL and installer.

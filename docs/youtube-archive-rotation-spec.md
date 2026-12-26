# YouTube archive rotation mode

## Goal

Add an opt-in YouTube delivery mode that keeps one RTMP upload running while DSK moves it to a new YouTube broadcast before a 12-hour archive boundary.

## User-visible behavior

- YouTube targets offer two delivery modes: `Normal` and `Split archives every 11 h 30 min`.
- `Normal` remains the default for existing and newly created targets.
- Archive rotation is available only with `Login with YouTube`; manual RTMP cannot call the required YouTube APIs.
- At 11 h 30 min from the YouTube broadcast's actual start time, DSK creates the next broadcast, binds it to the same YouTube stream, completes the current broadcast, and transitions the next broadcast to live.
- OBS output and the RTMP connection remain running during the frame change.
- After YouTube confirms the new frame is live, DSK asks a running Comment Viewer on its fixed loopback API to recheck the active YouTube chat.
- The next title uses the current title followed by `(Part N)` and copies the description, privacy setting, audience setting, DVR/recording setting, and latency preference where available.
- The mode repeats for each subsequent 11 h 30 min interval and recovers its schedule from YouTube's actual start time after a plugin or OBS restart.

## Safety and failure behavior

- DSK never completes the current broadcast until the next broadcast has been created and bound successfully.
- DSK reads the live event before creating its successor and verifies both event IDs, stream bindings, visibility and readiness again before closing the current event.
- Before insertion, a failure can retry up to three times at five-minute intervals. A local marker named with a hash of the current event ID prevents duplicate inserts after a restart. DSK removes it after confirming the next event is live.
- If insertion or binding is uncertain, check Studio. DSK leaves the current event running and retains the marker. Automatic splitting for that event remains paused. A new live event has its own marker.
- A confirmed API rejection of creation releases the marker. Splitting can be attempted again in a fresh OBS session after resolving the rejection.
- DSK waits for YouTube to confirm that the current broadcast is complete and reads the next broadcast again before each transition attempt. A change to its visibility, stream binding or automatic start settings stops the attempt.
- If creation is still unconfirmed, keep the marker until the current event and possible successor have been reviewed in Studio. If support confirms that the original event can safely retry, close OBS and have support clear only that event's marker. Its name is `split-<SHA-256 of the current broadcast ID>.pending` in the DSK `youtube-reservations` directory.
- If YouTube temporarily omits the new broadcast's actual start time, DSK uses the confirmed switch time rather than the original RTMP session start, preventing an immediate second split.
- Once the current archive is confirmed complete, a non-recoverable next-frame start failure enters a bounded attention state instead of repeating indefinitely.
- DSK does not stop the Viewer or OBS output and does not depend on Live Redirect.
- OAuth tokens and stream keys are never written to logs.

## Compatibility

- Older settings without a mode default to `Normal`. Unrecognized persisted modes disable the affected destination for review.
- The setting is ignored/rejected when the target is not a YouTube OAuth target.
- Existing targets retain their current single-broadcast behavior.

## Acceptance criteria

1. Mode selection round-trips through settings and the target editor.
2. Normal mode behavior is unchanged.
3. Rotation time and next-title logic have deterministic unit tests.
4. API errors before current-frame completion cannot end the current broadcast.
5. A successful cycle creates, binds, completes, starts, confirms, and schedules the next cycle without restarting RTMP.
6. Focused tests, the full test suite, and a plugin build pass.

## Virtual verification

The no-OBS `dsk-youtube-archive-rotation-simulation-tests` target advances a deterministic clock across five consecutive archive splits. It verifies the exact 11 h 30 min boundary, generated broadcast metadata, restart recovery, missing `actualStartTime` fallback, and bounded handling for failures before and after the current archive completes.

# Screen recording specification

## Goal

Add manual, compressed recording of student screens to Veyon Master on Windows.
The teacher can start one session for all computers currently displayed and save
the recordings to a local folder or network share.

## Scope

- The recording feature runs on **Windows Master**. Student computers may use
  any platform and an existing Veyon release, provided Master can already
  monitor them. No student-side installation or protocol changes are required.
- A session includes the displayed computers at the moment recording starts,
  regardless of individual selection. The participant list remains fixed for
  the session, even if the display or filter changes.
- Record each computer separately. Record screen images only; audio is out of
  scope.
- The teacher stops the session manually. Two hours is the expected maximum
  duration, not an automatic stop or hard limit.
- Target up to 25 computers simultaneously.
- The teacher chooses an existing local folder or accessible network share
  before starting. Output must be playable outside Veyon.

## User experience

1. The teacher selects **Start recording** and chooses a destination folder.
2. Master verifies that the folder is writable, snapshots the displayed
   computer list, and starts the session. If the list is empty or the
   destination cannot be used, it explains the problem and does not start.
3. Master clearly indicates that recording is active and identifies computers
   that are recording, waiting for a connection, or have failed.
4. The teacher selects **Stop recording**. Master finalizes the files, reports
   any failures, and identifies the destination. It must not report completion
   while files are still being finalized.

The start and stop controls must operate on the session, not implicitly
change its participants based on the current selection.

## Recording behavior

- Capture the full framebuffer received by Master, not the scaled monitoring
  thumbnail. Preserve the source aspect ratio and use timestamps that reflect
  elapsed time; unchanged screens must not cause playback to run faster.
- Start an output segment when a valid framebuffer is available. Computers
  initially offline remain in the session and start recording if they connect.
- A disconnect shorter than 30 seconds may remain in the current segment, with
  the last valid frame held to preserve elapsed-time playback. If the computer
  remains disconnected for 30 seconds, finalize its current segment. On
  reconnection after finalization, start a new segment. Record disconnect
  intervals in session metadata; a held frame must not be presented as newly
  captured activity.
- Include computer identity and segment start time in filenames, with
  collision-safe naming. Store session metadata sufficient to associate files
  with computers and identify disconnect gaps and recording errors, including
  end times. Do not rely on an unsanitized hostname as a path.
- Handle resolution changes by starting a new segment or another approach that
  preserves normal playback; never silently stretch or corrupt the recording.
- Continue recording other computers if one computer fails. Surface failures
  during the session and in the final summary.
- If the destination becomes unavailable or full, stop affected recordings,
  report the error, and retain successfully finalized segments. Do not claim
  incomplete files are successful recordings.
- On normal application shutdown, stop and finalize the session. Warn if
  finalization fails. A crash or sudden power loss may leave the active segment
  incomplete; previously finalized segments should remain playable.

## Compression and performance

- All video output must be compressed, not raw frames or a sequence of
  uncompressed images. H.264 in MP4 is the proposed baseline for broad playback
  compatibility, subject to encoder availability, distribution licensing and
  codec patent review.
- Optimize for readable desktop activity and low storage use rather than smooth
  animation. An initial target of approximately one frame per second is
  proposed, subject to representative readability and performance testing.
- The recording cannot reproduce actions that occurred between updates or
  while the client was disconnected. Monitoring quality and update interval
  affect the source material, independently of video compression.
- Perform encoding and file I/O without blocking the Master UI. Bound memory
  and work queues so slow encoders or storage cannot accumulate unlimited
  frames. Report sustained overload and dropped frames rather than silently
  presenting the result as complete.
- Test 25 concurrent computers for two hours on representative Windows
  hardware, including a network share. Measure CPU, memory, storage throughput,
  file size, readability and UI responsiveness. Hardware, bitrate and
  acceptance thresholds must be agreed after a baseline measurement; no
  specific storage size is guaranteed.

## Design constraints

- Reuse existing VNC framebuffer updates and authentication. The existing
  screenshot feature demonstrates Master-side framebuffer access; it does not
  itself provide video encoding.
- The existing monitoring connection defaults to a one-second update interval
  and medium image quality. Assess whether those settings provide sufficient
  readability before changing them; changing them can increase network and
  client load.
- Ensure frames handed to an encoder are stable snapshots: monitoring-mode
  framebuffer storage can be updated while recording is in progress. Do not
  block the VNC receive path or UI while encoding.
- Maintain the fixed session participant list independently of view selection
  and model reloads. If a view change stops an existing monitoring connection,
  preserve or re-establish recording for that participant using compatible
  existing client behavior.
- Package or otherwise supply the chosen encoder for Windows and clearly
  handle a missing or unusable encoder. Do not require installing an encoder on
  student computers.
- Store output using the teacher's permissions and the destination's access
  controls. Recording privacy, retention and network-share permissions are
  deployment responsibilities; do not imply that recordings are encrypted.

## Acceptance criteria

1. A Windows Master starts recording all displayed computers, even when only
   some are selected. Later filter or selection changes do not add or remove
   session participants.
2. Existing compatible student installations require no update; verify against
   the actual deployed release versions on each intended student platform.
3. Each connected computer produces a compressed, independently playable
   standard video file containing its own full screen and no audio.
4. An initially offline computer begins recording after connecting. A
   disconnect shorter than 30 seconds may hold the last frame in the current
   segment, with the interval documented as a gap. At 30 seconds disconnected,
   the segment is finalized; a later reconnection produces a new segment with
   a distinguishable start time and documented gap.
5. Normal stop and application shutdown finalize recordings and report errors.
   One computer's failure does not stop successful recordings of the others.
6. Invalid destinations, full or disconnected storage, encoder failures,
   screen-size changes and name collisions are handled visibly without silent
   data loss or overwriting another recording.
7. Local and network destinations work using the teacher's permissions. A
   two-hour, 25-computer run is assessed against agreed performance and
   readability thresholds.
8. Playback timing matches the recorded session, including static-screen
   periods; each finalized segment opens in standard Windows video software.

## Open decisions

- Exact deployed student versions and platforms to certify.
- Encoder choice, redistribution terms and H.264 patent considerations.
- Recording quality, frame rate, bitrate, and measurable hardware-specific
  performance and storage targets.
- Whether the pointer must appear in recordings, and how to handle
  multi-monitor desktops when the existing client exposes only part of one.
- Whether to segment long uninterrupted recordings periodically to limit data
  lost during a crash, and the desired segment duration.
- Retention, access policy and any recording notification requirements.

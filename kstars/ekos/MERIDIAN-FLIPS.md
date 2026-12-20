# Meridian flips in Ekos

Mount decides when a flip is due and commands the slew. Capture decides
when the camera can yield and when the next light frame can start. They
share `MeridianFlipState`, which tracks both the mount state
(`MOUNT_FLIP_*`) and Capture's progress (`MF_*`).

## 1. Request the flip and wait for Capture

With flips enabled and a valid target, Mount uses the hour angle, pier
side when available, configured offset and any retry delay. Once the
threshold is reached while tracking, Mount enters `MOUNT_FLIP_PLANNED`.

Capture records whether guiding should resume and sets `MF_REQUESTED`.
Mount normally enters `MOUNT_FLIP_WAITING` while the current exposure
finishes. Capture checks pending tasks before the next light frame.
Signalling `MF_READY` moves Mount to `MOUNT_FLIP_ACCEPTED`. Capture can
remain at `MF_REQUESTED` until motion starts.

An idle, paused, completed or aborted Capture can acknowledge immediately.
Without a Capture interface, Mount can proceed on its own.

## 2. Slew to the current target

Mount checks that the target is still valid and the telescope is tracking.
It enters `MOUNT_FLIP_RUNNING` and requests a slew to the saved target.
Normally the mount chooses the pier side. If forced flip is enabled and
the driver supports it, Ekos requests `FLIP` through INDI's `ON_COORD_SET`.
Capture enters `CAPTURE_MERIDIAN_FLIP` and waits.

Once tracking resumes and the minimum flip duration has elapsed, Ekos
checks the pier side. A change confirms success and clears the retry
delay. If the side is unknown, Ekos logs that it assumes success.

An unchanged side indicates failure. If the current retry delay is at
most one hour, Ekos schedules another attempt in four minutes. Otherwise
it logs that the delay is too long. All three outcomes can reach
`MOUNT_FLIP_COMPLETED`, which ends the attempt without proving success.

## 3. Recover and resume

At `MF_COMPLETED`, Capture resets the applicable HFR and dither counters
and records any configured post-flip refocus request. It waits for dome
motion to finish, realigns if required, restores guiding if it was active
and checks configured guide deviation limits. The normal pending-task
checks handle refocusing before another light frame starts.

## Source guide

- [MeridianFlipState](manager/meridianflipstate.cpp) — planning, handover,
  execution and completion.
- [Mount](mount/mount.cpp) — telescope updates and slew requests.
- [CameraState](capture/camerastate.cpp) — `updateMFMountState`,
  `checkMeridianFlipReady` and `checkPostMeridianFlipActions`.
- [Capture workflow](capture/cameraprocess.h) and
  [CameraProcess](capture/cameraprocess.cpp) — `checkLightFramePendingTasks`.
- [RefocusState](capture/refocusstate.cpp) — refocus reasons.

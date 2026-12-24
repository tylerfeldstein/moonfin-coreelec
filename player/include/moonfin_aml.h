/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * moonfin_aml.h - C API of libmoonfin_aml, the native player of Moonfin on the
 * Ugoos AM9 Pro (CoreELEC, Amlogic S6). The shell plugin and
 * amlplay use the player only through the functions below.
 *
 * Threads. Every function may be called from any thread. Calls are
 * asynchronous unless noted: they queue a command for the player's control
 * thread and return at once with MAML_OK, or with a negative MAML_ERR_* code
 * when the arguments or the state make the command impossible. Results arrive
 * as events.
 *
 * Events. The callback given to maml_create receives one JSON object per call,
 * always on the player's own event thread (never inside an API call), in the
 * order the player produced them. The string is valid only during the call.
 * The callback must not call maml_stop or maml_destroy on the same player; any
 * other call is allowed. Each object has a "type" key:
 *
 *   state            {"state": "opening"|"buffering"|"playing"|"paused"|"ended"|"error",
 *                     "reason": "eof"|"stopped"|"probed" (with "ended" only)}
 *   position         {"ms", "buffered_ms"}; at least 4 per second while playing, one
 *                     after each seek and pause
 *   duration         {"ms"}; -1 when unknown (live)
 *   tracks           {"video": [...], "audio": [...], "subtitle": [...],
 *                     "selected": {"video", "audio", "subtitle"}} (-1 = none)
 *                     each track: {"index" (demuxer stream index, the value the
 *                     set_*_track calls take), "codec", "profile", "language",
 *                     "title", "channels", "channel_layout", "sample_rate",
 *                     "width", "height", "bitmap" (subtitles), "default",
 *                     "forced", "hearing_impaired", "visual_impaired",
 *                     "commentary", "original", "dub"}
 *   video            {"stream", "codec", "profile", "width", "height", "bit_depth",
 *                     "frame_rate" (double), "frame_rate_num", "frame_rate_den",
 *                     "dv_profile" (0 = none), "dv_level", "rpu_present",
 *                     "el_present", "bl_compat_id", "fel" (bool), "fel_source"
 *                     ("config": from the container record; "rpu": from the
 *                     first RPU, which supersedes it), "hdr_type" ("sdr", "hdr10",
 *                     "hdr10plus", "hlg", "dolby_vision"), "color_trc",
 *                     "color_primaries"}. Sent once after open; sent again when
 *                     the video output learns more (for example FEL vs MEL).
 *   output           the output record, merged from the video, display, audio
 *                     and sync parts, for example {"display_mode", "dv_inst_status",
 *                     "hdmi_hdr_status", "audio_format", "audio_device",
 *                     "passthrough", "frames_released", "frames_dropped",
 *                     "av_drift_ms"}. Sent when a key changes, at most twice
 *                     per second.
 *   subtitle_text    {"stream", "start_ms", "end_ms" (-1 = until the next cue),
 *                     "text", "ass" (bool: text is an ASS dialogue line)}; once
 *                     per selected ASS/SSA track: {"stream", "header": script header}
 *   subtitle_bitmap  {"stream", "start_ms", "end_ms", "x", "y", "width", "height",
 *                     "canvas_width", "canvas_height", "part", "parts", "buffer"}.
 *                     "buffer" is a maml_rgba_buffer pointer as an integer; the
 *                     receiver owns it and frees it with maml_free. The "parts"
 *                     events with one start_ms (part 0..parts-1) together replace
 *                     whatever the stream showed. parts 0, width 0 and buffer 0
 *                     clear it.
 *   error            {"code" (MAML_ERR_*), "message", "recoverable" (bool)}
 *
 * Times in events are milliseconds of media time from the start of the title.
 * Logs go to stderr; MAML_LOG=error|warn|info|debug sets the level (default
 * info). URLs and headers are logged with every token redacted.
 */
#ifndef MOONFIN_AML_H
#define MOONFIN_AML_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__)
#define MAML_API __attribute__((visibility("default")))
#else
#define MAML_API
#endif

/* Return codes and the "code" of error events. */
#define MAML_OK 0
#define MAML_ERR_INVALID (-1)     /* bad argument */
#define MAML_ERR_STATE (-2)       /* not possible in the current state */
#define MAML_ERR_IO (-3)          /* open, read or network failure */
#define MAML_ERR_UNSUPPORTED (-4) /* codec, container or request not supported */
#define MAML_ERR_NOMEM (-5)
#define MAML_ERR_TIMEOUT (-6)
#define MAML_ERR_DEVICE (-7) /* decoder, DRM, sysfs or ALSA failure */
#define MAML_ERR_INTERNAL (-8)

/* Layout of the buffer a subtitle_bitmap event points to: one allocation,
 * freed by the receiver with maml_free. Pixels are R, G, B, A bytes, straight
 * (not premultiplied) alpha, rows of stride bytes. */
typedef struct maml_rgba_buffer {
  int32_t width;
  int32_t height;
  int32_t stride;
  int32_t reserved;
  uint8_t data[];
} maml_rgba_buffer;

typedef struct maml_player maml_player;
typedef void (*maml_event_cb)(void *user, const char *event_json); /* any thread */

/* Creates a player. drm_fd: the DRM master fd of the meson device (card0) the
 * player uses for the Dolby Vision CRTC properties and mode sets; flutter-pi's
 * own fd inside the shell, or a fd amlplay opened. -1 means no DRM: the
 * display and Dolby Vision parts are skipped (for tests and track dumps). The
 * player never closes drm_fd. Returns NULL on failure. */
MAML_API maml_player *maml_create(int drm_fd, maml_event_cb cb, void *user);

/* Opens a title. url: an absolute path (NFS mounts are paths), file:, http:
 * or https: (Jellyfin's static stream URL). headers_json: NULL or a JSON
 * object of string values sent with every HTTP request, for example
 * {"X-Emby-Token": "..."}. start_ms: where to start (0 = beginning).
 * options_json: NULL or an object; keys (all optional):
 *   "audio": stream index (-1 = default track), "subtitle": stream index
 *   (-1 = off, the default), "autoplay": bool (default true; false stops in
 *   "paused" after buffering), "passthrough": array of codec names sent as
 *   bitstream ("ac3", "eac3", "truehd", "dts", "dtshd"; default all),
 *   "dv": "auto" | "fel" | "mel" | "off" (default "auto"), "menu_mode":
 *   display mode restored on stop (default "2160p60hz"), "match_refresh":
 *   bool (default true), "audio_device": ALSA name overriding the route,
 *   "user_agent", "network_timeout_ms" (default 15000), "preroll_ms"
 *   (default 1000), "max_ahead_ms" (default 8000), "max_queue_mb" (default 96),
 *   "standalone": bool (default false; true only when no shell draws, as in
 *   amlplay: the player may then take the primary plane off the CRTC),
 *   "probe_only": bool (default false; report duration, tracks and video,
 *   then end with reason "probed" without opening any output).
 * A player that is open is stopped first. Progress is reported by events:
 * state opening, duration, tracks, video, state buffering, then playing (or
 * paused). Failure: an error event and state error. */
MAML_API int maml_open(maml_player *, const char *url, const char *headers_json, int64_t start_ms,
                       const char *options_json);
MAML_API int maml_play(maml_player *);
MAML_API int maml_pause(maml_player *);
/* Seeks on the video stream's index to the key frame at or before position_ms. */
MAML_API int maml_seek(maml_player *, int64_t position_ms);
/* Synchronous: returns after every output is closed and every sysfs value,
 * DRM property and the display mode the player changed is put back. Emits
 * state ended with reason "stopped". */
MAML_API int maml_stop(maml_player *);
MAML_API int maml_set_audio_track(maml_player *, int stream_index);
MAML_API int maml_set_subtitle_track(maml_player *, int stream_index); /* -1 = off */
MAML_API int maml_set_video_rect(maml_player *, int x, int y, int w, int h); /* in output pixels */
MAML_API int maml_set_speed(maml_player *, double speed);
MAML_API int maml_set_audio_delay_ms(maml_player *, int ms); /* positive: audio later */
/* Whether the UI draws its own controls over the video (0 or 1; starts at 0
 * and is kept across opens). Under Dolby Vision the box then gives the UI its
 * own brightness; without it the TV dims the UI together with a dark scene. */
MAML_API int maml_set_ui_visible(maml_player *, int visible);
/* Snapshot of the player as a JSON object: state, position_ms, duration_ms,
 * buffered_ms, url (redacted), selected streams, speed, audio_delay_ms, rect,
 * the last video and output records. Caller frees it with maml_free. */
MAML_API char *maml_get_state_json(maml_player *);
MAML_API void maml_free(void *);
/* Stops (as maml_stop), joins every thread and frees the player. */
MAML_API void maml_destroy(maml_player *);

#ifdef __cplusplus
}
#endif

#endif /* MOONFIN_AML_H */

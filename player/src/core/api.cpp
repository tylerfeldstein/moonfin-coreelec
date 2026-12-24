// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C API of moonfin_aml.h over maml::Player.
#include <cstdlib>
#include <cstring>
#include <new>

#include "hw.h"
#include "log.h"
#include "moonfin_aml.h"
#include "player.h"

struct maml_player {
  maml::Player *impl;
};

extern "C" {

maml_player *maml_create(int drm_fd, maml_event_cb cb, void *user)
{
  maml::log_init();
  auto *p = new (std::nothrow) maml_player;
  if (!p)
    return nullptr;
  p->impl = new (std::nothrow) maml::Player(drm_fd, cb, user);
  if (!p->impl) {
    delete p;
    return nullptr;
  }
  MAML_LOGI("api", "player created (drm fd %d)", drm_fd);
  return p;
}

int maml_open(maml_player *p, const char *url, const char *headers_json, int64_t start_ms, const char *options_json)
{
  return p ? p->impl->open(url, headers_json, start_ms, options_json) : MAML_ERR_INVALID;
}

int maml_play(maml_player *p)
{
  return p ? p->impl->play() : MAML_ERR_INVALID;
}

int maml_pause(maml_player *p)
{
  return p ? p->impl->pause() : MAML_ERR_INVALID;
}

int maml_seek(maml_player *p, int64_t position_ms)
{
  return p ? p->impl->seek(position_ms) : MAML_ERR_INVALID;
}

int maml_stop(maml_player *p)
{
  return p ? p->impl->stop() : MAML_ERR_INVALID;
}

int maml_set_audio_track(maml_player *p, int stream_index)
{
  return p ? p->impl->set_audio_track(stream_index) : MAML_ERR_INVALID;
}

int maml_set_subtitle_track(maml_player *p, int stream_index)
{
  return p ? p->impl->set_subtitle_track(stream_index) : MAML_ERR_INVALID;
}

int maml_set_video_rect(maml_player *p, int x, int y, int w, int h)
{
  return p ? p->impl->set_video_rect(x, y, w, h) : MAML_ERR_INVALID;
}

int maml_set_speed(maml_player *p, double speed)
{
  return p ? p->impl->set_speed(speed) : MAML_ERR_INVALID;
}

int maml_set_audio_delay_ms(maml_player *p, int ms)
{
  return p ? p->impl->set_audio_delay_ms(ms) : MAML_ERR_INVALID;
}

int maml_set_ui_visible(maml_player *p, int visible)
{
  return p ? p->impl->set_ui_visible(visible != 0) : MAML_ERR_INVALID;
}

char *maml_get_state_json(maml_player *p)
{
  if (!p)
    return nullptr;
  std::string s = p->impl->state_json();
  char *out = static_cast<char *>(malloc(s.size() + 1));
  if (out)
    memcpy(out, s.c_str(), s.size() + 1);
  return out;
}

void maml_free(void *ptr)
{
  free(ptr);
}

void maml_destroy(maml_player *p)
{
  if (!p)
    return;
  delete p->impl;
  delete p;
  // Under MAML_FAKE_HW=1: the state the fakes were left in (hw.h).
  maml::hw::fake_dump_final();
}

}  // extern "C"

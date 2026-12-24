// SPDX-License-Identifier: GPL-2.0-or-later
//
// The player state machine, kept apart from the threads so it can be tested
// on its own. The core's control thread is the only writer.
//
//   idle --open--> opening --header read--> buffering --preroll--> playing | paused
//   playing <--pause/play--> paused
//   playing --underrun--> buffering --refilled--> playing
//   playing | paused | ended --seek--> buffering
//   playing --all outputs drained--> ended (reason eof)
//   any open state --stop--> ended (reason stopped) --> idle
//   any open state --fatal error--> error --stop--> idle
//
// "idle" is internal (no event): before the first open and after a stop.
#pragma once

namespace maml {

enum class State { Idle, Opening, Buffering, Playing, Paused, Ended, Error };
const char *state_name(State s);

enum class Command { Open, Play, Pause, Seek, Stop, SetAudio, SetSubtitle, SetRect, SetSpeed, SetDelay };

class StateMachine {
 public:
  State state() const { return state_; }
  // Whether the user wants playback running (play) or held (pause). Kept
  // across buffering and seeks; decides where buffering ends.
  bool want_play() const { return want_play_; }
  void set_want_play(bool v) { want_play_ = v; }

  // Moves to `to` when the transition is allowed by the diagram above.
  // Returns false and stays when it is not, or when already in `to`.
  bool go(State to);
  // Where buffering ends: playing or paused.
  State resume_target() const { return want_play_ ? State::Playing : State::Paused; }

  // Whether an API command makes sense now. SetRect, SetDelay, SetSpeed and
  // Stop are accepted in every state (they are stored for later); Open is
  // always accepted (it stops first).
  static bool accepts(Command c, State s);
  static bool allowed(State from, State to);

 private:
  State state_ = State::Idle;
  bool want_play_ = true;
};

}  // namespace maml

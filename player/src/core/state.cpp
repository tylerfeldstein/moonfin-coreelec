// SPDX-License-Identifier: GPL-2.0-or-later
#include "state.h"

namespace maml {

const char *state_name(State s)
{
  switch (s) {
  case State::Idle: return "idle";
  case State::Opening: return "opening";
  case State::Buffering: return "buffering";
  case State::Playing: return "playing";
  case State::Paused: return "paused";
  case State::Ended: return "ended";
  case State::Error: return "error";
  }
  return "?";
}

bool StateMachine::allowed(State from, State to)
{
  if (from == to)
    return false;
  if (to == State::Idle)
    return true;  // after a stop, from anywhere
  switch (from) {
  case State::Idle:
    return to == State::Opening;
  case State::Opening:
    return to == State::Buffering || to == State::Error || to == State::Ended;
  case State::Buffering:
    return to == State::Playing || to == State::Paused || to == State::Error || to == State::Ended;
  case State::Playing:
    return to == State::Paused || to == State::Buffering || to == State::Ended || to == State::Error;
  case State::Paused:
    return to == State::Playing || to == State::Buffering || to == State::Ended || to == State::Error;
  case State::Ended:
    // seek or play after the end; a stop after eof reports ended again
    // through the core, not through a transition.
    return to == State::Buffering || to == State::Opening || to == State::Error;
  case State::Error:
    return to == State::Opening || to == State::Ended;
  }
  return false;
}

bool StateMachine::go(State to)
{
  if (!allowed(state_, to))
    return false;
  state_ = to;
  return true;
}

bool StateMachine::accepts(Command c, State s)
{
  switch (c) {
  case Command::Open:
  case Command::Stop:
  case Command::SetRect:
  case Command::SetSpeed:
  case Command::SetDelay:
    return true;
  case Command::Play:
  case Command::Pause:
  case Command::Seek:
  case Command::SetAudio:
  case Command::SetSubtitle:
    return s == State::Opening || s == State::Buffering || s == State::Playing || s == State::Paused ||
           s == State::Ended;
  }
  return false;
}

}  // namespace maml

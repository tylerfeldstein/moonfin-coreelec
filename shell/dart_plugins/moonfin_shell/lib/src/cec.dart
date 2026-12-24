import 'dart:convert';

import 'package:flutter/services.dart';

/// HDMI-CEC in the shell (method channel "moonfin/cec", event channel "moonfin/cec/events"). The shell already routes
/// the remote's Power, Volume and Mute keys to CEC and the TV remote's keys into the normal key events; use this
/// for app actions (a power menu) and for the events.
class MoonfinCec {
  MoonfinCec({MethodChannel? method, EventChannel? events})
      : _method = method ?? const MethodChannel('moonfin/cec'),
        _events = events ?? const EventChannel('moonfin/cec/events');

  final MethodChannel _method;
  final EventChannel _events;
  Stream<Map<String, Object?>>? _stream;

  /// {"type": "ready" (adapter open), "closed" (could not open, with "error"), "key" (code, down), "standby" (the TV
  /// went to standby: Kodi stopped playback here), "source" (this box became or stopped being the active source),
  /// "routing", "action" (a CEC action ran, with libcec's results), "alert"}.
  Stream<Map<String, Object?>> get events => _stream ??= _events
      .receiveBroadcastStream()
      .map((e) => (jsonDecode(e as String) as Map).cast<String, Object?>())
      .asBroadcastStream();

  /// Each returns false when the adapter is not open.
  Future<bool> activateSource() async => await _method.invokeMethod<bool>('activateSource') ?? false;
  Future<bool> standby() async => await _method.invokeMethod<bool>('standby') ?? false;
  Future<bool> volumeUp() async => await _method.invokeMethod<bool>('volumeUp') ?? false;
  Future<bool> volumeDown() async => await _method.invokeMethod<bool>('volumeDown') ?? false;
  Future<bool> toggleMute() async => await _method.invokeMethod<bool>('toggleMute') ?? false;

  /// {open, port, error, physicalAddress, keysIn, actionsDone, activeSource, testMode}
  Future<Map<String, Object?>> getState() async {
    final s = await _method.invokeMethod<String>('getState');
    return (jsonDecode(s ?? '{}') as Map).cast<String, Object?>();
  }

  /// Test only (MOONFIN_CEC_TEST=1): feeds a CEC user control code into the handler libcec's key callback uses.
  Future<void> injectKey(int code, {required bool down}) =>
      _method.invokeMethod<bool>('injectKey', {'code': code, 'down': down});
}

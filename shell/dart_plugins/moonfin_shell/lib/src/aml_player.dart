import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';

/// A MAML_* return code other than MAML_OK (moonfin_aml.h).
class AmlPlayerException implements Exception {
  AmlPlayerException(this.method, this.code);

  final String method;
  final int code;

  static const names = {
    -1: 'MAML_ERR_INVALID',
    -2: 'MAML_ERR_STATE',
    -3: 'MAML_ERR_IO',
    -4: 'MAML_ERR_UNSUPPORTED',
    -5: 'MAML_ERR_NOMEM',
    -6: 'MAML_ERR_TIMEOUT',
    -7: 'MAML_ERR_DEVICE',
    -8: 'MAML_ERR_INTERNAL',
  };

  @override
  String toString() => 'AmlPlayerException($method: ${names[code] ?? code})';
}

/// The libmoonfin_aml player in the shell (method channel "moonfin/aml_player", event channel
/// "moonfin/aml_player/events"). One player per process; the shell creates it on the first call.
///
/// Every method maps to one C call of moonfin_aml.h and throws [AmlPlayerException] when the call returns a
/// negative MAML_* code, or a PlatformException "no_player" when the shell could not load libmoonfin_aml.so.
/// Results of open, seek and the rest arrive as [events].
class AmlPlayerChannel {
  AmlPlayerChannel({MethodChannel? method, EventChannel? events})
      : _method = method ?? const MethodChannel('moonfin/aml_player'),
        _events = events ?? const EventChannel('moonfin/aml_player/events');

  final MethodChannel _method;
  final EventChannel _events;
  Stream<Map<String, Object?>>? _stream;

  /// The player's events, decoded from the JSON the player emitted (moonfin_aml.h lists every type). The
  /// subtitle_bitmap event carries "textureId" (a Flutter texture id for the Texture widget) instead of "buffer".
  /// Broadcast; the shell starts forwarding when the first listener subscribes and drops events while none does.
  Stream<Map<String, Object?>> get events => _stream ??= _events
      .receiveBroadcastStream()
      .map((e) => (jsonDecode(e as String) as Map).cast<String, Object?>())
      .asBroadcastStream();

  Future<int> _call(String method, [Map<String, Object?>? args]) async {
    final rc = await _method.invokeMethod<int>(method, args) ?? 0;
    if (rc < 0) throw AmlPlayerException(method, rc);
    return rc;
  }

  /// [headers] are sent with every HTTP request (e.g. {'X-Emby-Token': ...}); [options] as moonfin_aml.h documents
  /// (audio, subtitle, autoplay, passthrough, dv, menu_mode, ...).
  Future<void> open(String url, {Map<String, String>? headers, int startMs = 0, Map<String, Object?>? options}) =>
      _call('open', {'url': url, 'headers': headers, 'startMs': startMs, 'options': options});

  Future<void> play() => _call('play');
  Future<void> pause() => _call('pause');
  Future<void> stop() => _call('stop');
  Future<void> seek(int ms) => _call('seek', {'ms': ms});
  Future<void> setAudioTrack(int streamIndex) => _call('setAudioTrack', {'index': streamIndex});

  /// -1 turns subtitles off.
  Future<void> setSubtitleTrack(int streamIndex) => _call('setSubtitleTrack', {'index': streamIndex});

  /// [rect] in output pixels (see ShellOutput.toOutputPixels).
  Future<void> setVideoRect(Rect rect) => _call('setVideoRect', {
        'x': rect.left.round(),
        'y': rect.top.round(),
        'w': rect.width.round(),
        'h': rect.height.round(),
      });

  Future<void> setSpeed(double speed) => _call('setSpeed', {'speed': speed});

  /// Positive: audio later.
  Future<void> setAudioDelay(int ms) => _call('setAudioDelay', {'ms': ms});

  /// Whether the UI draws controls over the video; under Dolby Vision the player then keeps them bright.
  Future<void> setUiVisible(bool visible) => _call('setUiVisible', {'visible': visible ? 1 : 0});

  /// The player's state (maml_get_state_json) plus the shell's: outputWidth, outputHeight (the live mode),
  /// menuOutputWidth/Height, menuRefreshHz, subtitleTextureId, playerLoaded, playerLib, droppedEvents.
  Future<Map<String, Object?>> getState() async {
    final s = await _method.invokeMethod<String>('getState');
    return (jsonDecode(s ?? '{}') as Map).cast<String, Object?>();
  }

  /// Destroys the native player (maml_destroy: stops and restores the box). The next call creates a new one.
  Future<void> dispose() => _call('dispose');
}

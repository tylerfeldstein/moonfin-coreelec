// Tests of the Dart side of the shell's channels against mock handlers (the native side is tested by
// shell/test/unit/test_aml_player.c and test_input_cec.c).
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:moonfin_shell/moonfin_shell.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final messenger = TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;

  group('AmlPlayerChannel', () {
    const method = MethodChannel('moonfin/aml_player');
    final calls = <MethodCall>[];
    setUp(() {
      calls.clear();
      messenger.setMockMethodCallHandler(method, (call) async {
        calls.add(call);
        switch (call.method) {
          case 'getState':
            return jsonEncode({'state': 'playing', 'outputWidth': 3840, 'subtitleTextureId': 7});
          case 'seek':
            return (call.arguments as Map)['ms'] as int < 0 ? -1 : 0;
          default:
            return 0;
        }
      });
    });
    tearDown(() => messenger.setMockMethodCallHandler(method, null));

    test('method names and argument maps match the shell', () async {
      final p = AmlPlayerChannel();
      await p.open('http://h/stream', headers: {'X-Emby-Token': 't'}, startMs: 1500, options: {'subtitle': 3});
      await p.play();
      await p.pause();
      await p.seek(42000);
      await p.setAudioTrack(2);
      await p.setSubtitleTrack(-1);
      await p.setVideoRect(const Rect.fromLTWH(1120.4, 359.6, 1920, 1080));
      await p.setSpeed(1.25);
      await p.setAudioDelay(-80);
      await p.setUiVisible(true);
      await p.stop();
      await p.dispose();
      expect(calls.map((c) => c.method).toList(), [
        'open', 'play', 'pause', 'seek', 'setAudioTrack', 'setSubtitleTrack', 'setVideoRect', 'setSpeed',
        'setAudioDelay', 'setUiVisible', 'stop', 'dispose',
      ]);
      expect(calls[0].arguments, {
        'url': 'http://h/stream',
        'headers': {'X-Emby-Token': 't'},
        'startMs': 1500,
        'options': {'subtitle': 3},
      });
      expect(calls[3].arguments, {'ms': 42000});
      expect(calls[4].arguments, {'index': 2});
      expect(calls[5].arguments, {'index': -1});
      expect(calls[6].arguments, {'x': 1120, 'y': 360, 'w': 1920, 'h': 1080});
      expect(calls[7].arguments, {'speed': 1.25});
      expect(calls[8].arguments, {'ms': -80});
    });

    test('a negative MAML code throws AmlPlayerException', () async {
      final p = AmlPlayerChannel();
      expect(() => p.seek(-5), throwsA(isA<AmlPlayerException>().having((e) => e.code, 'code', -1)));
    });

    test('getState decodes the JSON string', () async {
      final s = await AmlPlayerChannel().getState();
      expect(s['state'], 'playing');
      expect(s['outputWidth'], 3840);
      expect(s['subtitleTextureId'], 7);
    });

    test('events decode the JSON strings the shell sends', () async {
      const events = 'moonfin/aml_player/events';
      const codec = StandardMethodCodec();
      messenger.setMockMethodCallHandler(const MethodChannel(events), (call) async => null);
      final p = AmlPlayerChannel();
      final got = <Map<String, Object?>>[];
      final sub = p.events.listen(got.add);
      await Future<void>.delayed(Duration.zero);
      for (final e in [
        '{"type":"state","state":"playing"}',
        '{"type":"subtitle_bitmap","stream":3,"width":640,"height":96,"textureId":1000}',
      ]) {
        await messenger.handlePlatformMessage(events, codec.encodeSuccessEnvelope(e), (_) {});
      }
      await Future<void>.delayed(Duration.zero);
      expect(got.length, 2);
      expect(got[0]['state'], 'playing');
      expect(got[1]['textureId'], 1000);
      await sub.cancel();
      messenger.setMockMethodCallHandler(const MethodChannel(events), null);
    });
  });

  group('MoonfinCec', () {
    const method = MethodChannel('moonfin/cec');
    final calls = <MethodCall>[];
    setUp(() {
      calls.clear();
      messenger.setMockMethodCallHandler(method, (call) async {
        calls.add(call);
        if (call.method == 'getState') return '{"open":true,"physicalAddress":"2100"}';
        return true;
      });
    });
    tearDown(() => messenger.setMockMethodCallHandler(method, null));

    test('methods', () async {
      final c = MoonfinCec();
      expect(await c.activateSource(), isTrue);
      expect(await c.standby(), isTrue);
      expect(await c.volumeUp(), isTrue);
      expect(await c.volumeDown(), isTrue);
      expect(await c.toggleMute(), isTrue);
      await c.injectKey(0, down: true);
      expect((await c.getState())['physicalAddress'], '2100');
      expect(calls.map((c) => c.method).toList(),
          ['activateSource', 'standby', 'volumeUp', 'volumeDown', 'toggleMute', 'injectKey', 'getState']);
      expect(calls[5].arguments, {'code': 0, 'down': true});
    });
  });

  group('ShellOutput.toOutputPixels', () {
    testWidgets('render 1920x1080 at dpr 1 onto a 3840x2160 output doubles the rectangle', (tester) async {
      tester.view.physicalSize = const Size(1920, 1080);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);
      final r = ShellOutput.toOutputPixels(const Rect.fromLTWH(560, 180, 960, 540), tester.view,
          output: const Size(3840, 2160));
      expect(r, const Rect.fromLTWH(1120, 360, 1920, 1080));
    });

    testWidgets('fractional edges round outwards; dpr counts', (tester) async {
      tester.view.physicalSize = const Size(1920, 1080);
      tester.view.devicePixelRatio = 1.5;
      addTearDown(tester.view.reset);
      final r = ShellOutput.toOutputPixels(const Rect.fromLTRB(10.1, 20.2, 100.3, 200.4), tester.view,
          output: const Size(3840, 2160));
      // scale = 1.5 * 2 = 3
      expect(r, Rect.fromLTRB((10.1 * 3).floorToDouble(), (20.2 * 3).floorToDouble(), (100.3 * 3).ceilToDouble(),
          (200.4 * 3).ceilToDouble()));
    });

    testWidgets('without an output size the render size is used (no scaling)', (tester) async {
      tester.view.physicalSize = const Size(1920, 1080);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);
      expect(ShellOutput.outputSize, isNull); // MOONFIN_OUTPUT_SIZE is not set in the test
      final r = ShellOutput.toOutputPixels(const Rect.fromLTWH(0, 0, 1920, 1080), tester.view);
      expect(r, const Rect.fromLTWH(0, 0, 1920, 1080));
    });
  });
}

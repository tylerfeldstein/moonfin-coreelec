// Tests of the CoreELEC platform plugin replacements on a temporary data directory and a fake sysfs.
import 'dart:convert';
import 'dart:io';

import 'package:connectivity_plus_platform_interface/connectivity_plus_platform_interface.dart';
import 'package:flutter_secure_storage_platform_interface/flutter_secure_storage_platform_interface.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:moonfin_coreelec_platform/moonfin_coreelec_platform.dart';
import 'package:moonfin_coreelec_platform/src/connectivity.dart';
import 'package:moonfin_coreelec_platform/src/package_info.dart';
import 'package:moonfin_coreelec_platform/src/paths.dart';
import 'package:moonfin_coreelec_platform/src/secure_storage.dart';
import 'package:moonfin_coreelec_platform/src/shared_preferences.dart';
import 'package:moonfin_coreelec_platform/src/url_launcher.dart';
import 'package:moonfin_coreelec_platform/src/wakelock.dart';
import 'package:path_provider_platform_interface/path_provider_platform_interface.dart';
import 'package:shared_preferences_platform_interface/shared_preferences_async_platform_interface.dart';
import 'package:shared_preferences_platform_interface/shared_preferences_platform_interface.dart';
import 'package:shared_preferences_platform_interface/types.dart';
import 'package:url_launcher_platform_interface/url_launcher_platform_interface.dart';
import 'package:wakelock_plus_platform_interface/wakelock_plus_platform_interface.dart';

void main() {
  late Directory tmp;
  setUp(() => tmp = Directory.systemTemp.createTempSync('moonfin_platform_test'));
  tearDown(() => tmp.deleteSync(recursive: true));

  test('paths live under the data directory and are created', () async {
    final p = CoreElecPathProvider(CoreElecPaths('${tmp.path}/data'));
    expect(await p.getApplicationSupportPath(), '${tmp.path}/data/support');
    expect(await p.getApplicationDocumentsPath(), '${tmp.path}/data/documents');
    expect(await p.getApplicationCachePath(), '${tmp.path}/data/cache');
    expect(Directory('${tmp.path}/data/support').existsSync(), isTrue);
    expect(await p.getExternalStoragePath(), isNull);
  });

  test('legacy shared_preferences: types survive a reload from disk; prefix filters', () async {
    final f = File('${tmp.path}/prefs.json');
    final a = FileSharedPreferencesStore(f);
    await a.setValue('String', 'flutter.s', 'x');
    await a.setValue('Int', 'flutter.i', 1 << 40);
    await a.setValue('Double', 'flutter.d', 2.5);
    await a.setValue('Bool', 'flutter.b', true);
    await a.setValue('StringList', 'flutter.l', ['a', 'b']);
    await a.setValue('String', 'other.k', 'y');
    final b = FileSharedPreferencesStore(f); // a new instance reads the file
    final all = await b.getAll();
    expect(all, {'flutter.s': 'x', 'flutter.i': 1 << 40, 'flutter.d': 2.5, 'flutter.b': true, 'flutter.l': ['a', 'b']});
    expect(all['flutter.l'], isA<List<String>>());
    expect(await b.getAllWithPrefix('other.'), {'other.k': 'y'});
    await b.clear();
    expect(await FileSharedPreferencesStore(f).getAllWithPrefix(''), {'other.k': 'y'});
  });

  test('async shared_preferences: get, keys, allow list, clear', () async {
    final f = File('${tmp.path}/async.json');
    const o = SharedPreferencesOptions();
    final a = FileSharedPreferencesAsync(f);
    await a.setString('s', 'v', o);
    await a.setInt('i', 3, o);
    await a.setDouble('d', 2.0, o);
    await a.setStringList('l', ['x'], o);
    final b = FileSharedPreferencesAsync(f);
    expect(await b.getString('s', o), 'v');
    expect(await b.getInt('i', o), 3);
    expect(await b.getDouble('d', o), 2.0);
    expect(await b.getStringList('l', o), ['x']);
    expect(await b.getBool('s', o), isNull); // wrong type reads as null
    expect(await b.getKeys(const GetPreferencesParameters(filter: PreferencesFilters(allowList: {'s', 'i'})), o), {'s', 'i'});
    await b.clear(const ClearPreferencesParameters(filter: PreferencesFilters(allowList: {'s'})), o);
    expect(await FileSharedPreferencesAsync(f).getPreferences(const GetPreferencesParameters(filter: PreferencesFilters()), o),
        {'i': 3, 'd': 2.0, 'l': ['x']});
  });

  test('a damaged preferences file is kept aside, not silently overwritten', () async {
    final f = File('${tmp.path}/bad.json')..writeAsStringSync('{not json');
    final s = FileSharedPreferencesStore(f);
    expect(await s.getAll(), isEmpty);
    expect(File('${tmp.path}/bad.json.damaged').readAsStringSync(), '{not json');
    await s.setValue('String', 'flutter.k', 'v');
    expect(jsonDecode(f.readAsStringSync()), {'flutter.k': 'v'});
  });

  test('secure storage: 0600 file in a 0700 directory, round trip, delete', () async {
    final paths = CoreElecPaths('${tmp.path}/data');
    final s = FileSecureStorage(paths.secureFile);
    await s.write(key: 'token', value: 'abc', options: const {});
    await s.write(key: 'user', value: 'u', options: const {});
    expect(await FileSecureStorage(paths.secureFile).read(key: 'token', options: const {}), 'abc');
    final mode = Process.runSync('stat', ['-c', '%a', '${tmp.path}/data/secure', '${tmp.path}/data/secure/secure_storage.json']);
    expect((mode.stdout as String).trim().split('\n'), ['700', '600']);
    expect(await s.readAll(options: const {}), {'token': 'abc', 'user': 'u'});
    await s.delete(key: 'token', options: const {});
    expect(await s.containsKey(key: 'token', options: const {}), isFalse);
    await s.deleteAll(options: const {});
    expect(await s.readAll(options: const {}), isEmpty);
  });

  test('connectivity from a fake /sys/class/net', () async {
    final net = Directory('${tmp.path}/net')..createSync();
    void iface(String name, String state, {String carrier = '1', bool wireless = false}) {
      final d = Directory('${net.path}/$name')..createSync();
      File('${d.path}/operstate').writeAsStringSync('$state\n');
      File('${d.path}/carrier').writeAsStringSync('$carrier\n');
      if (wireless) Directory('${d.path}/wireless').createSync();
    }

    iface('lo', 'unknown');
    expect(await SysfsConnectivity(root: net.path).checkConnectivity(), [ConnectivityResult.none]);
    iface('eth0', 'up');
    iface('wlan0', 'down', wireless: true);
    expect(await SysfsConnectivity(root: net.path).checkConnectivity(), [ConnectivityResult.ethernet]);
    iface('wg0', 'unknown');
    expect(await SysfsConnectivity(root: net.path).checkConnectivity(),
        [ConnectivityResult.ethernet, ConnectivityResult.vpn]);
    expect(await SysfsConnectivity(root: '${tmp.path}/missing').checkConnectivity(), [ConnectivityResult.none]);
  });

  test('connectivity stream reports changes', () async {
    final net = Directory('${tmp.path}/net2')..createSync();
    final eth = Directory('${net.path}/eth0')..createSync();
    File('${eth.path}/operstate').writeAsStringSync('down\n');
    final c = SysfsConnectivity(root: net.path, interval: const Duration(milliseconds: 20));
    final got = <List<ConnectivityResult>>[];
    final sub = c.onConnectivityChanged.listen(got.add);
    await Future<void>.delayed(const Duration(milliseconds: 50));
    File('${eth.path}/operstate').writeAsStringSync('up\n');
    await Future<void>.delayed(const Duration(milliseconds: 80));
    await sub.cancel();
    expect(got.first, [ConnectivityResult.none]);
    expect(got.last, [ConnectivityResult.ethernet]);
  });

  test('package info from explicit values', () async {
    final info = await FixedPackageInfo.fromEnvironment(version: '3.1.1', buildNumber: '42').getAll();
    expect(info.version, '3.1.1');
    expect(info.buildNumber, '42');
    expect(info.appName, isNotEmpty);
  });

  test('url_launcher never launches; wakelock records', () async {
    final u = NoOpUrlLauncher();
    expect(await u.canLaunch('https://jellyfin.org'), isFalse);
    expect(await u.launchUrl('https://jellyfin.org', const LaunchOptions()), isFalse);
    final w = NoOpWakelock();
    await w.toggle(enable: true);
    expect(await w.enabled, isTrue);
  });

  test('registerCoreElecPlatform installs every implementation', () async {
    registerCoreElecPlatform(dataDir: '${tmp.path}/reg', version: '1.0.0');
    expect(PathProviderPlatform.instance, isA<CoreElecPathProvider>());
    expect(SharedPreferencesStorePlatform.instance, isA<FileSharedPreferencesStore>());
    expect(SharedPreferencesAsyncPlatform.instance, isA<FileSharedPreferencesAsync>());
    expect(FlutterSecureStoragePlatform.instance, isA<FileSecureStorage>());
    expect(ConnectivityPlatform.instance, isA<SysfsConnectivity>());
    expect(UrlLauncherPlatform.instance, isA<NoOpUrlLauncher>());
    expect(WakelockPlusPlatformInterface.instance, isA<NoOpWakelock>());
    expect(await PathProviderPlatform.instance.getApplicationSupportPath(), '${tmp.path}/reg/support');
  });
}

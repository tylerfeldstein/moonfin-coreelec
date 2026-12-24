/// Dart implementations of the platform plugins Moonfin uses, for CoreELEC under flutter-pi, where none of the
/// plugins' Linux implementations work (no GTK, no D-Bus session, no libsecret, no NetworkManager) and the
/// manual AOT build has no generated plugin registrant. Call [registerCoreElecPlatform] once at start-up, before
/// any of these plugins is used, when the app runs on CoreELEC (MOONFIN_PLATFORM=coreelec).
///
/// What each plugin gets:
///   path_provider            fixed directories under the data directory
///   shared_preferences       JSON files (legacy and async APIs)
///   flutter_secure_storage   a JSON file, mode 0600, in a 0700 directory under the data directory
///   connectivity_plus        /sys/class/net, polled every 5 s for the change stream
///   package_info_plus        values given here, else MOONFIN_VERSION_FILE / MOONFIN_APP_VERSION
///   device_info_plus         its own pure-Dart Linux implementation (/etc/os-release, /etc/machine-id)
///   url_launcher             no-op: nothing can be opened on the box; every call answers false
///   wakelock_plus            no-op: flutter-pi has no screen saver and the box never sleeps
///   audio_service            nothing to do: its platform interface already uses NoOpAudioService on Linux
library;

import 'dart:io';

import 'package:connectivity_plus_platform_interface/connectivity_plus_platform_interface.dart';
import 'package:device_info_plus/device_info_plus.dart';
import 'package:flutter_secure_storage_platform_interface/flutter_secure_storage_platform_interface.dart';
import 'package:package_info_plus_platform_interface/package_info_platform_interface.dart';
import 'package:path_provider_platform_interface/path_provider_platform_interface.dart';
import 'package:shared_preferences_platform_interface/shared_preferences_async_platform_interface.dart';
import 'package:shared_preferences_platform_interface/shared_preferences_platform_interface.dart';
import 'package:url_launcher_platform_interface/url_launcher_platform_interface.dart';
import 'package:wakelock_plus_platform_interface/wakelock_plus_platform_interface.dart';

import 'src/connectivity.dart';
import 'src/package_info.dart';
import 'src/paths.dart';
import 'src/secure_storage.dart';
import 'src/shared_preferences.dart';
import 'src/url_launcher.dart';
import 'src/wakelock.dart';

export 'src/paths.dart' show CoreElecPaths;

/// The data directory: MOONFIN_DATA_DIR, else /storage/.moonfin (outside the bundle, so installs and rollbacks of
/// /storage/moonfin keep it).
String coreElecDataDir() {
  final env = Platform.environment['MOONFIN_DATA_DIR'];
  return (env != null && env.isNotEmpty) ? env : '/storage/.moonfin';
}

bool _registered = false;

/// Installs every implementation. [dataDir] defaults to [coreElecDataDir]. The package_info values default to
/// MOONFIN_VERSION_FILE (a JSON object with appName, packageName, version, buildNumber) or the variables
/// MOONFIN_APP_NAME, MOONFIN_APP_ID, MOONFIN_APP_VERSION and MOONFIN_APP_BUILD.
void registerCoreElecPlatform({
  String? dataDir,
  String? appName,
  String? packageName,
  String? version,
  String? buildNumber,
}) {
  if (_registered) return;
  _registered = true;
  final paths = CoreElecPaths(dataDir ?? coreElecDataDir());
  PathProviderPlatform.instance = CoreElecPathProvider(paths);
  SharedPreferencesStorePlatform.instance = FileSharedPreferencesStore(paths.file('support', 'shared_preferences.json'));
  SharedPreferencesAsyncPlatform.instance = FileSharedPreferencesAsync(paths.file('support', 'shared_preferences_async.json'));
  FlutterSecureStoragePlatform.instance = FileSecureStorage(paths.secureFile);
  ConnectivityPlatform.instance = SysfsConnectivity();
  PackageInfoPlatform.instance = FixedPackageInfo.fromEnvironment(
    appName: appName,
    packageName: packageName,
    version: version,
    buildNumber: buildNumber,
  );
  DeviceInfoPlusLinuxPlugin.registerWith();
  UrlLauncherPlatform.instance = NoOpUrlLauncher();
  WakelockPlusPlatformInterface.instance = NoOpWakelock();
}

import 'dart:convert';
import 'dart:io';

import 'package:package_info_plus_platform_interface/package_info_data.dart';
import 'package:package_info_plus_platform_interface/package_info_platform_interface.dart';

/// package_info_plus with fixed values. package_info_plus's Linux code reads data/flutter_assets/version.json next to
/// the executable, which is not the flutter-pi bundle layout.
class FixedPackageInfo extends PackageInfoPlatform {
  FixedPackageInfo(this.data);

  factory FixedPackageInfo.fromEnvironment({String? appName, String? packageName, String? version, String? buildNumber}) {
    final env = Platform.environment;
    Map<String, Object?> file = const {};
    final path = env['MOONFIN_VERSION_FILE'];
    if (path != null && path.isNotEmpty) {
      try {
        final decoded = jsonDecode(File(path).readAsStringSync());
        if (decoded is Map<String, Object?>) file = decoded;
      } on Object {
        // fall through to the variables
      }
    }
    String pick(String? given, String key, String envName, String fallback) =>
        given ?? (file[key] as String?) ?? env[envName] ?? fallback;
    return FixedPackageInfo(PackageInfoData(
      appName: pick(appName, 'appName', 'MOONFIN_APP_NAME', 'Moonfin'),
      packageName: pick(packageName, 'packageName', 'MOONFIN_APP_ID', 'org.moonfin.coreelec'),
      version: pick(version, 'version', 'MOONFIN_APP_VERSION', '0.0.0'),
      buildNumber: pick(buildNumber, 'buildNumber', 'MOONFIN_APP_BUILD', '0'),
      buildSignature: '',
    ));
  }

  final PackageInfoData data;

  @override
  Future<PackageInfoData> getAll({String? baseUrl}) async => data;
}

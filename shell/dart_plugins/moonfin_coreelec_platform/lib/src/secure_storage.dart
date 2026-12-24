import 'dart:io';

import 'package:flutter_secure_storage_platform_interface/flutter_secure_storage_platform_interface.dart';

import 'json_file.dart';

/// flutter_secure_storage for the box: a JSON file, mode 0600, in a 0700 directory under the data directory on
/// /storage. The box has no keyring (libsecret's Linux backend needs a D-Bus session and a secret service, neither
/// of which CoreELEC runs). Anyone with root on the box can read it, as they can read Kodi's own tokens today
/// (addon_data/plugin.video.jellyfin/data.json). The options are ignored: there is one store.
class FileSecureStorage extends FlutterSecureStoragePlatform {
  FileSecureStorage(File file) : _file = JsonFile(file, mode: '600');

  final JsonFile _file;

  @override
  Future<void> write({required String key, required String value, required Map<String, String> options}) async {
    _file.read()[key] = value;
    await _file.write();
  }

  @override
  Future<String?> read({required String key, required Map<String, String> options}) async {
    final v = _file.read()[key];
    return v is String ? v : null;
  }

  @override
  Future<bool> containsKey({required String key, required Map<String, String> options}) async =>
      _file.read()[key] is String;

  @override
  Future<void> delete({required String key, required Map<String, String> options}) async {
    if (_file.read().remove(key) != null) {
      await _file.write();
    }
  }

  @override
  Future<Map<String, String>> readAll({required Map<String, String> options}) async => {
        for (final e in _file.read().entries)
          if (e.value is String) e.key: e.value as String,
      };

  @override
  Future<void> deleteAll({required Map<String, String> options}) async {
    _file.read().clear();
    await _file.write();
  }
}

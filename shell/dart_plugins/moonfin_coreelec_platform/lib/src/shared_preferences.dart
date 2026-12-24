import 'dart:io';

import 'package:shared_preferences_platform_interface/shared_preferences_async_platform_interface.dart';
import 'package:shared_preferences_platform_interface/shared_preferences_platform_interface.dart';
import 'package:shared_preferences_platform_interface/types.dart';

import 'json_file.dart';

/// The legacy SharedPreferences store. Keys arrive with their prefix ("flutter."), as on every platform.
class FileSharedPreferencesStore extends SharedPreferencesStorePlatform {
  FileSharedPreferencesStore(File file) : _file = JsonFile(file);

  final JsonFile _file;

  @override
  Future<bool> remove(String key) async {
    _file.read().remove(key);
    await _file.write();
    return true;
  }

  @override
  Future<bool> setValue(String valueType, String key, Object value) async {
    _file.read()[key] = value;
    await _file.write();
    return true;
  }

  @override
  Future<bool> clear() => clearWithParameters(ClearParameters(filter: PreferencesFilter(prefix: 'flutter.')));

  @override
  Future<bool> clearWithPrefix(String prefix) => clearWithParameters(ClearParameters(filter: PreferencesFilter(prefix: prefix)));

  @override
  Future<bool> clearWithParameters(ClearParameters parameters) async {
    final filter = parameters.filter;
    _file.read().removeWhere((key, _) =>
        key.startsWith(filter.prefix) && (filter.allowList == null || filter.allowList!.contains(key)));
    await _file.write();
    return true;
  }

  @override
  Future<Map<String, Object>> getAll() => getAllWithParameters(GetAllParameters(filter: PreferencesFilter(prefix: 'flutter.')));

  @override
  Future<Map<String, Object>> getAllWithPrefix(String prefix) =>
      getAllWithParameters(GetAllParameters(filter: PreferencesFilter(prefix: prefix)));

  @override
  Future<Map<String, Object>> getAllWithParameters(GetAllParameters parameters) async {
    final filter = parameters.filter;
    final out = <String, Object>{};
    _file.read().forEach((key, value) {
      if (value == null || !key.startsWith(filter.prefix)) return;
      if (filter.allowList != null && !filter.allowList!.contains(key)) return;
      out[key] = value is List ? value.cast<String>().toList() : value;
    });
    return out;
  }
}

/// The SharedPreferencesAsync / WithCache store (shared_preferences 2.3+). Keys have no prefix.
base class FileSharedPreferencesAsync extends SharedPreferencesAsyncPlatform {
  FileSharedPreferencesAsync(File file) : _file = JsonFile(file);

  final JsonFile _file;

  Future<void> _set(String key, Object value) async {
    _file.read()[key] = value;
    await _file.write();
  }

  T? _get<T>(String key) {
    final v = _file.read()[key];
    return v is T ? v : null;
  }

  @override
  Future<void> setString(String key, String value, SharedPreferencesOptions options) => _set(key, value);

  @override
  Future<void> setBool(String key, bool value, SharedPreferencesOptions options) => _set(key, value);

  @override
  Future<void> setDouble(String key, double value, SharedPreferencesOptions options) => _set(key, value);

  @override
  Future<void> setInt(String key, int value, SharedPreferencesOptions options) => _set(key, value);

  @override
  Future<void> setStringList(String key, List<String> value, SharedPreferencesOptions options) => _set(key, value);

  @override
  Future<String?> getString(String key, SharedPreferencesOptions options) async => _get<String>(key);

  @override
  Future<bool?> getBool(String key, SharedPreferencesOptions options) async => _get<bool>(key);

  @override
  Future<double?> getDouble(String key, SharedPreferencesOptions options) async {
    final v = _file.read()[key];
    // JSON writes 2.0 as 2.0, but a value set by hand may read back as an int.
    return v is num ? v.toDouble() : null;
  }

  @override
  Future<int?> getInt(String key, SharedPreferencesOptions options) async => _get<int>(key);

  @override
  Future<List<String>?> getStringList(String key, SharedPreferencesOptions options) async {
    final v = _file.read()[key];
    return v is List ? v.cast<String>().toList() : null;
  }

  @override
  Future<void> clear(ClearPreferencesParameters parameters, SharedPreferencesOptions options) async {
    final allow = parameters.filter.allowList;
    if (allow == null) {
      _file.read().clear();
    } else {
      _file.read().removeWhere((key, _) => allow.contains(key));
    }
    await _file.write();
  }

  @override
  Future<Map<String, Object>> getPreferences(GetPreferencesParameters parameters, SharedPreferencesOptions options) async {
    final allow = parameters.filter.allowList;
    final out = <String, Object>{};
    _file.read().forEach((key, value) {
      if (value == null || (allow != null && !allow.contains(key))) return;
      out[key] = value is List ? value.cast<String>().toList() : value;
    });
    return out;
  }

  @override
  Future<Set<String>> getKeys(GetPreferencesParameters parameters, SharedPreferencesOptions options) async {
    final allow = parameters.filter.allowList;
    return _file.read().keys.where((k) => allow == null || allow.contains(k)).toSet();
  }
}

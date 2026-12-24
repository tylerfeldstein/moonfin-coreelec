import 'dart:convert';
import 'dart:io';

/// A JSON object kept in one file. Every write goes to a temporary file that is flushed and renamed over the old
/// one, so a power cut leaves either the old or the new contents.
class JsonFile {
  JsonFile(this.file, {this.mode});

  final File file;

  /// Octal file mode for chmod after each write (for example '600'), or null.
  final String? mode;

  Map<String, Object?>? _cache;
  Future<void> _tail = Future<void>.value();

  Map<String, Object?> read() {
    if (_cache != null) return _cache!;
    try {
      final text = file.readAsStringSync();
      final decoded = jsonDecode(text);
      _cache = decoded is Map<String, Object?> ? decoded : <String, Object?>{};
    } on FileSystemException {
      _cache = <String, Object?>{};
    } on FormatException {
      // A damaged file is kept aside, not overwritten silently.
      try {
        file.renameSync('${file.path}.damaged');
      } on FileSystemException {
        // nothing to keep
      }
      _cache = <String, Object?>{};
    }
    return _cache!;
  }

  /// Serialises writes, so two updates never interleave.
  Future<void> write() {
    final data = jsonEncode(read());
    _tail = _tail.then((_) async {
      final tmp = File('${file.path}.tmp');
      final raf = await tmp.open(mode: FileMode.write);
      try {
        await raf.writeString(data);
        await raf.flush();
      } finally {
        await raf.close();
      }
      if (mode != null) {
        await Process.run('chmod', [mode!, tmp.path]);
      }
      await tmp.rename(file.path);
    });
    return _tail;
  }
}

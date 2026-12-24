import 'dart:io';

import 'package:path_provider_platform_interface/path_provider_platform_interface.dart';

/// The directory layout under the data directory. Directories are created on first use.
class CoreElecPaths {
  CoreElecPaths(this.root);

  final String root;

  String dir(String name) {
    final d = Directory('$root/$name');
    if (!d.existsSync()) d.createSync(recursive: true);
    return d.path;
  }

  File file(String dirName, String fileName) => File('${dir(dirName)}/$fileName');

  /// The secure store: a 0700 directory holding one 0600 file.
  File get secureFile {
    final d = Directory('$root/secure');
    if (!d.existsSync()) {
      d.createSync(recursive: true);
    }
    // dart:io has no chmod; the box has busybox chmod. Done on every start, so a copied tree is fixed too.
    Process.runSync('chmod', ['700', d.path]);
    return File('${d.path}/secure_storage.json');
  }

  /// Temporary files: the system temp directory (tmpfs /tmp on CoreELEC), in a subdirectory.
  String get temp {
    final d = Directory('${Directory.systemTemp.path}/moonfin');
    if (!d.existsSync()) d.createSync(recursive: true);
    return d.path;
  }
}

class CoreElecPathProvider extends PathProviderPlatform {
  CoreElecPathProvider(this.paths);

  final CoreElecPaths paths;

  @override
  Future<String?> getTemporaryPath() async => paths.temp;

  @override
  Future<String?> getApplicationSupportPath() async => paths.dir('support');

  @override
  Future<String?> getLibraryPath() async => paths.dir('library');

  @override
  Future<String?> getApplicationDocumentsPath() async => paths.dir('documents');

  @override
  Future<String?> getApplicationCachePath() async => paths.dir('cache');

  @override
  Future<String?> getExternalStoragePath() async => null;

  @override
  Future<List<String>?> getExternalCachePaths() async => null;

  @override
  Future<List<String>?> getExternalStoragePaths({StorageDirectory? type}) async => null;

  @override
  Future<String?> getDownloadsPath() async => paths.dir('downloads');
}

import 'dart:async';
import 'dart:io';

import 'package:connectivity_plus_platform_interface/connectivity_plus_platform_interface.dart';

/// connectivity_plus from /sys/class/net: an interface whose operstate is "up" (or "unknown" with carrier 1) counts;
/// one with a wireless/ directory is Wi-Fi, any other non-loopback one Ethernet. The box is on Ethernet. The change
/// stream polls every 5 s while someone listens.
class SysfsConnectivity extends ConnectivityPlatform {
  SysfsConnectivity({this.root = '/sys/class/net', this.interval = const Duration(seconds: 5)});

  final String root;
  final Duration interval;
  StreamController<List<ConnectivityResult>>? _controller;
  Timer? _timer;
  List<ConnectivityResult>? _last;

  List<ConnectivityResult> _read() {
    final results = <ConnectivityResult>{};
    try {
      for (final entry in Directory(root).listSync()) {
        final name = entry.uri.pathSegments.where((s) => s.isNotEmpty).last;
        if (name == 'lo') continue;
        String read(String f) {
          try {
            return File('${entry.path}/$f').readAsStringSync().trim();
          } on FileSystemException {
            return '';
          }
        }

        final state = read('operstate');
        final up = state == 'up' || (state == 'unknown' && read('carrier') == '1');
        if (!up) continue;
        if (Directory('${entry.path}/wireless').existsSync()) {
          results.add(ConnectivityResult.wifi);
        } else if (name.startsWith('tun') || name.startsWith('wg') || name.startsWith('tap')) {
          results.add(ConnectivityResult.vpn);
        } else {
          results.add(ConnectivityResult.ethernet);
        }
      }
    } on FileSystemException {
      // no sysfs: report nothing
    }
    final list = results.toList()..sort((a, b) => a.index.compareTo(b.index));
    return list.isEmpty ? [ConnectivityResult.none] : list;
  }

  @override
  Future<List<ConnectivityResult>> checkConnectivity() async => _read();

  @override
  Stream<List<ConnectivityResult>> get onConnectivityChanged {
    _controller ??= StreamController<List<ConnectivityResult>>.broadcast(
      onListen: () {
        _last = _read();
        _controller!.add(_last!);
        _timer = Timer.periodic(interval, (_) {
          final now = _read();
          if (_last == null || now.length != _last!.length || !now.every(_last!.contains)) {
            _last = now;
            _controller!.add(now);
          }
        });
      },
      onCancel: () {
        _timer?.cancel();
        _timer = null;
      },
    );
    return _controller!.stream;
  }
}

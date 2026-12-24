import 'package:wakelock_plus_platform_interface/wakelock_plus_platform_interface.dart';

/// wakelock_plus on the box: flutter-pi never blanks the screen and the box never sleeps,
/// so the lock only records what was asked.
class NoOpWakelock extends WakelockPlusPlatformInterface {
  bool _enabled = false;

  @override
  Future<void> toggle({required bool enable}) async {
    _enabled = enable;
  }

  @override
  Future<bool> get enabled async => _enabled;
}

import 'dart:io';
import 'dart:ui';

/// The output the shell scans out to, and the conversion of a UI rectangle to the output pixels
/// maml_set_video_rect takes (rect x devicePixelRatio x (output size / render size)).
class ShellOutput {
  ShellOutput._();

  /// MOONFIN_OUTPUT_SIZE as the shell exported it (the KMS mode flutter-pi selected, e.g. 3840x2160), or null when
  /// not running under the Moonfin shell.
  static Size? get outputSize {
    final v = Platform.environment['MOONFIN_OUTPUT_SIZE'];
    if (v == null) return null;
    final m = RegExp(r'^(\d+)x(\d+)$').firstMatch(v.trim());
    if (m == null) return null;
    return Size(double.parse(m.group(1)!), double.parse(m.group(2)!));
  }

  /// [logicalRect] is the widget's global rectangle in logical pixels (e.g. from
  /// RenderBox.localToGlobal / paintBounds). [view] gives the device pixel ratio and the render size (its
  /// physicalSize, FLUTTERPI_RENDER_SIZE: 1920x1080). [output] defaults to [outputSize], else the render size.
  /// The result is rounded outwards to whole output pixels.
  static Rect toOutputPixels(Rect logicalRect, FlutterView view, {Size? output}) {
    final render = view.physicalSize;
    final out = output ?? outputSize ?? render;
    final sx = view.devicePixelRatio * out.width / render.width;
    final sy = view.devicePixelRatio * out.height / render.height;
    final l = (logicalRect.left * sx).floorToDouble();
    final t = (logicalRect.top * sy).floorToDouble();
    final r = (logicalRect.right * sx).ceilToDouble();
    final b = (logicalRect.bottom * sy).ceilToDouble();
    return Rect.fromLTRB(l, t, r, b);
  }
}

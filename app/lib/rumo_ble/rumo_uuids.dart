// RUMO BLE protocol v1 - UUIDs (PROTOCOLO_BLE.md, section 1).
// Same values as firmware/components/rumo_ble/include/rumo_protocol.h.
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

class RumoUuids {
  RumoUuids._();

  static Guid _uuid(int nn) =>
      Guid('b0eb${nn.toRadixString(16).padLeft(4, '0')}-0c18-4514-99cd-d3f76b34718f');

  /// Primary service. The cane advertises it, the app scans for it.
  static final Guid service = _uuid(0x0000);

  /// Read, Notify - 4 bytes: battery %, flags, state, link quality.
  static final Guid status = _uuid(0x0001);

  /// Indicate - events (SOS, fall, dropped, button requests...).
  static final Guid events = _uuid(0x0002);

  /// Read, Write - 16 bytes of configuration.
  static final Guid config = _uuid(0x0003);

  /// Write with response - commands (ACK, siren, cancel...).
  static final Guid commands = _uuid(0x0004);

  /// Read - text "RUMO-XXXX;fw=1.0.0;proto=1;sn=...".
  static final Guid deviceInfo = _uuid(0x0005);

  /// Notify (only while subscribed) - distances at 4 Hz.
  static final Guid sensor = _uuid(0x0006);
}

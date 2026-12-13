// RUMO BLE protocol v1 - byte formats (PROTOCOLO_BLE.md, sections 2-7).
// Same values as firmware/components/rumo_ble/include/rumo_protocol.h.
// Change the .md first, then BOTH files.
//
// Pure Dart: no Flutter or BLE imports, so it can be unit-tested with
// `dart test` (see test/rumo_protocol_test.dart).
import 'dart:typed_data';

const int rumoProtocolVersion = 1;

// ---------------------------------------------------------------------------
// Status (4 bytes)

enum CaneState {
  active(0),
  compassLock(1),
  sleep(2),
  charging(3),
  dropped(4),
  possibleFall(5),
  sos(6),
  shutdown(7),
  unknown(255);

  const CaneState(this.code);
  final int code;

  static CaneState fromCode(int c) =>
      CaneState.values.firstWhere((s) => s.code == c, orElse: () => CaneState.unknown);
}

class CaneStatus {
  CaneStatus({
    required this.batteryPct,
    required this.charging,
    required this.sirenOn,
    required this.pairingWindowOpen,
    required this.state,
    required this.linkQuality,
  });

  final int batteryPct; // 0..100
  final bool charging;
  final bool sirenOn;
  final bool pairingWindowOpen;
  final CaneState state;
  final int linkQuality; // 0..100 (from the RSSI the cane measures)

  static const int flagCharging = 0x01;
  static const int flagSiren = 0x02;
  static const int flagPairing = 0x04;

  static CaneStatus? parse(List<int> b) {
    if (b.length < 4) return null;
    return CaneStatus(
      batteryPct: b[0],
      charging: b[1] & flagCharging != 0,
      sirenOn: b[1] & flagSiren != 0,
      pairingWindowOpen: b[1] & flagPairing != 0,
      state: CaneState.fromCode(b[2]),
      linkQuality: b[3],
    );
  }

  @override
  String toString() =>
      'CaneStatus($batteryPct%, ${state.name}${charging ? ', charging' : ''}'
      '${sirenOn ? ', siren' : ''}${pairingWindowOpen ? ', pairing' : ''}, link $linkQuality)';
}

// ---------------------------------------------------------------------------
// Events (indications): [code, seq, age lo, age hi, payload...]

enum CaneEventType {
  sos(0x01),
  sosCancelled(0x02),
  caneDropped(0x03),
  canePickedUp(0x04),
  possibleFall(0x05),
  userOk(0x06),
  sceneRequest(0x07),
  batteryRequest(0x08),
  lowBattery(0x09),
  sensorFailure(0x0A),
  magneticDisturbance(0x0B),
  unknown(0xFF);

  const CaneEventType(this.code);
  final int code;

  static CaneEventType fromCode(int c) =>
      CaneEventType.values.firstWhere((e) => e.code == c, orElse: () => CaneEventType.unknown);

  /// The app must answer these with [RumoCommand.ackEvent] once it has
  /// handled them (alert written to Firestore, or SMS sent).
  bool get needsAck => this == sos || this == possibleFall;
}

/// Origin of an SOS (payload byte of the SOS event).
enum SosOrigin {
  button(0),
  fallNoAnswer(1),
  fallConfirmedInApp(2),
  unknown(255);

  const SosOrigin(this.code);
  final int code;

  static SosOrigin fromCode(int c) =>
      SosOrigin.values.firstWhere((o) => o.code == c, orElse: () => SosOrigin.unknown);
}

class CaneEvent {
  CaneEvent({required this.type, required this.seq, required this.ageS, required this.payload});

  final CaneEventType type;
  final int seq; // 1..255, used by the ACK and to detect repeated events
  final int? ageS; // seconds since it happened on the cane; null = unknown
  final Uint8List payload;

  static const int headerLen = 4;
  static const int ageUnknown = 0xFFFF;

  /// When it happened (approximately), for the alert record.
  DateTime get happenedAt => DateTime.now().subtract(Duration(seconds: ageS ?? 0));

  /// SOS: who triggered it.
  SosOrigin? get sosOrigin =>
      type == CaneEventType.sos && payload.isNotEmpty ? SosOrigin.fromCode(payload[0]) : null;

  /// BATTERY_REQUEST and LOW_BATTERY: battery %.
  int? get batteryPct =>
      (type == CaneEventType.batteryRequest || type == CaneEventType.lowBattery) &&
              payload.isNotEmpty
          ? payload[0]
          : null;

  /// SENSOR_FAILURE: 0 = front sensor, 1 = top (head-height) sensor.
  int? get failedSensor =>
      type == CaneEventType.sensorFailure && payload.isNotEmpty ? payload[0] : null;

  static CaneEvent? parse(List<int> b) {
    if (b.length < headerLen) return null;
    final age = b[2] | (b[3] << 8);
    return CaneEvent(
      type: CaneEventType.fromCode(b[0]),
      seq: b[1],
      ageS: age == ageUnknown ? null : age,
      payload: Uint8List.fromList(b.sublist(headerLen)),
    );
  }

  @override
  String toString() => 'CaneEvent(${type.name}, seq $seq, age ${ageS ?? '?'} s, payload $payload)';
}

// ---------------------------------------------------------------------------
// Commands (write with response)

class RumoCommand {
  RumoCommand._(this.bytes);
  final List<int> bytes;

  static const int _ack = 0x01;

  /// Acknowledge an SOS / POSSIBLE_FALL. For an SOS, [deadlineS] > 0 asks the
  /// cane to sound the siren if [helpOnTheWay] is not sent within that time
  /// (suggested 120 s; 0 = no deadline).
  static RumoCommand ackEvent(int seq, {int deadlineS = 0}) =>
      RumoCommand._([_ack, seq & 0xFF, deadlineS & 0xFF, (deadlineS >> 8) & 0xFF]);

  static final RumoCommand sirenOn = RumoCommand._([0x02]);
  static final RumoCommand sirenOff = RumoCommand._([0x03]);

  /// The user cancelled the SOS in the app.
  static final RumoCommand cancelSos = RumoCommand._([0x04]);

  /// A caregiver answered the alert: stops the siren deadline.
  static final RumoCommand helpOnTheWay = RumoCommand._([0x05]);

  /// "Are you OK?" answered "I need help" in the app -> the cane sends SOS.
  static final RumoCommand fallConfirm = RumoCommand._([0x06]);

  /// "Are you OK?" answered "I'm fine" in the app.
  static final RumoCommand fallCancel = RumoCommand._([0x07]);
}

// ---------------------------------------------------------------------------
// Configuration (16 bytes, little-endian)

class CaneConfig {
  CaneConfig({
    this.motorIntensityPct = 80,
    this.frontAlertCm = 250,
    this.topAlertCm = 150,
    this.idleTimeoutS = 300,
    this.fallTimeoutS = 45,
    this.fallAnswerS = 30,
    this.compassIntensityPct = 40,
    this.compassLimitMin = 3,
    this.doublePressScene = true,
    this.longPressCompass = true,
  });

  static const int version = 1;
  static const int length = 16;

  int motorIntensityPct; // 10..100
  int frontAlertCm; // 20..450
  int topAlertCm; // 20..450
  int idleTimeoutS; // 30..3600
  int fallTimeoutS; // 10..300
  int fallAnswerS; // 10..120
  int compassIntensityPct; // 10..100
  int compassLimitMin; // 1..10
  bool doublePressScene;
  bool longPressCompass;

  /// null if all values are inside the ranges the cane accepts; otherwise
  /// the name of the first bad field (the cane would answer error 0x13).
  String? validate() {
    bool r(int v, int lo, int hi) => v >= lo && v <= hi;
    if (!r(motorIntensityPct, 10, 100)) return 'motorIntensityPct';
    if (!r(frontAlertCm, 20, 450)) return 'frontAlertCm';
    if (!r(topAlertCm, 20, 450)) return 'topAlertCm';
    if (!r(idleTimeoutS, 30, 3600)) return 'idleTimeoutS';
    if (!r(fallTimeoutS, 10, 300)) return 'fallTimeoutS';
    if (!r(fallAnswerS, 10, 120)) return 'fallAnswerS';
    if (!r(compassIntensityPct, 10, 100)) return 'compassIntensityPct';
    if (!r(compassLimitMin, 1, 10)) return 'compassLimitMin';
    return null;
  }

  Uint8List encode() {
    final d = ByteData(length);
    d.setUint8(0, version);
    d.setUint8(1, motorIntensityPct);
    d.setUint16(2, frontAlertCm, Endian.little);
    d.setUint16(4, topAlertCm, Endian.little);
    d.setUint16(6, idleTimeoutS, Endian.little);
    d.setUint16(8, fallTimeoutS, Endian.little);
    d.setUint16(10, fallAnswerS, Endian.little);
    d.setUint8(12, compassIntensityPct);
    d.setUint8(13, compassLimitMin);
    d.setUint8(14, (doublePressScene ? 0x01 : 0) | (longPressCompass ? 0x02 : 0));
    d.setUint8(15, 0); // reserved
    return d.buffer.asUint8List();
  }

  static CaneConfig? parse(List<int> b) {
    if (b.length != length || b[0] != version) return null;
    final d = ByteData.sublistView(Uint8List.fromList(b));
    return CaneConfig(
      motorIntensityPct: d.getUint8(1),
      frontAlertCm: d.getUint16(2, Endian.little),
      topAlertCm: d.getUint16(4, Endian.little),
      idleTimeoutS: d.getUint16(6, Endian.little),
      fallTimeoutS: d.getUint16(8, Endian.little),
      fallAnswerS: d.getUint16(10, Endian.little),
      compassIntensityPct: d.getUint8(12),
      compassLimitMin: d.getUint8(13),
      doublePressScene: d.getUint8(14) & 0x01 != 0,
      longPressCompass: d.getUint8(14) & 0x02 != 0,
    );
  }
}

// ---------------------------------------------------------------------------
// Sensor data (4 bytes, notify at 4 Hz while subscribed)

class SensorData {
  SensorData(this.frontCm, this.topCm);

  /// null = no valid reading (0xFFFF from the cane).
  final int? frontCm;
  final int? topCm;

  static const int noReading = 0xFFFF;

  static SensorData? parse(List<int> b) {
    if (b.length < 4) return null;
    final f = b[0] | (b[1] << 8);
    final t = b[2] | (b[3] << 8);
    return SensorData(f == noReading ? null : f, t == noReading ? null : t);
  }

  @override
  String toString() => 'SensorData(front ${frontCm ?? '-'} cm, top ${topCm ?? '-'} cm)';
}

// ---------------------------------------------------------------------------
// Device information: "RUMO-A1B2;fw=1.0.0;proto=1;sn=..."

class CaneInfo {
  CaneInfo(this.name, this.firmware, this.protocol, this.serial);

  final String name;
  final String firmware;
  final int protocol;
  final String serial;

  bool get compatible => protocol == rumoProtocolVersion;

  static CaneInfo parse(String s) {
    final parts = s.split(';');
    final kv = <String, String>{};
    for (final p in parts.skip(1)) {
      final i = p.indexOf('=');
      if (i > 0) kv[p.substring(0, i)] = p.substring(i + 1);
    }
    return CaneInfo(parts.first, kv['fw'] ?? '?', int.tryParse(kv['proto'] ?? '') ?? 0, kv['sn'] ?? '');
  }

  @override
  String toString() => '$name (fw $firmware, protocol $protocol)';
}

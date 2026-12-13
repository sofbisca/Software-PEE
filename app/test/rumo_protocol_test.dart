// Byte-format tests (no phone or cane needed): `flutter test`.
// The expected bytes are the examples of PROTOCOLO_BLE.md.
import 'package:flutter_test/flutter_test.dart';

import '../lib/rumo_ble/rumo_protocol.dart';
import '../lib/rumo_ble/rumo_uuids.dart';

void main() {
  test('UUIDs', () {
    expect(RumoUuids.service.toString(), 'b0eb0000-0c18-4514-99cd-d3f76b34718f');
    expect(RumoUuids.sensor.toString(), 'b0eb0006-0c18-4514-99cd-d3f76b34718f');
  });

  test('status', () {
    final s = CaneStatus.parse([72, 0x03, 6, 85])!;
    expect(s.batteryPct, 72);
    expect(s.charging, isTrue);
    expect(s.sirenOn, isTrue);
    expect(s.pairingWindowOpen, isFalse);
    expect(s.state, CaneState.sos);
    expect(s.linkQuality, 85);
  });

  test('SOS event with age and origin', () {
    final e = CaneEvent.parse([0x01, 17, 0x2C, 0x01, 1])!;   // age 300 s
    expect(e.type, CaneEventType.sos);
    expect(e.seq, 17);
    expect(e.ageS, 300);
    expect(e.sosOrigin, SosOrigin.fallNoAnswer);
    expect(e.type.needsAck, isTrue);
  });

  test('event restored after a reboot has unknown age', () {
    final e = CaneEvent.parse([0x08, 3, 0xFF, 0xFF, 64])!;
    expect(e.ageS, isNull);
    expect(e.batteryPct, 64);
    expect(e.type.needsAck, isFalse);
  });

  test('ACK command', () {
    expect(RumoCommand.ackEvent(17, deadlineS: 120).bytes, [0x01, 17, 120, 0]);
    expect(RumoCommand.ackEvent(200, deadlineS: 300).bytes, [0x01, 200, 0x2C, 0x01]);
  });

  test('default configuration bytes', () {
    expect(CaneConfig().encode(),
        [1, 80, 250, 0, 150, 0, 0x2C, 0x01, 45, 0, 30, 0, 40, 3, 0x03, 0]);
  });

  test('configuration round trip and validation', () {
    final c = CaneConfig(frontAlertCm: 400, idleTimeoutS: 600, longPressCompass: false);
    final back = CaneConfig.parse(c.encode())!;
    expect(back.frontAlertCm, 400);
    expect(back.idleTimeoutS, 600);
    expect(back.longPressCompass, isFalse);
    expect(back.doublePressScene, isTrue);
    expect(CaneConfig(compassLimitMin: 0).validate(), 'compassLimitMin');
    expect(CaneConfig().validate(), isNull);
  });

  test('sensor data', () {
    final s = SensorData.parse([0x2C, 0x01, 0xFF, 0xFF])!;
    expect(s.frontCm, 300);
    expect(s.topCm, isNull);
  });

  test('device info', () {
    final i = CaneInfo.parse('RUMO-A1B2;fw=1.0.0;proto=1;sn=F412FA001122');
    expect(i.name, 'RUMO-A1B2');
    expect(i.firmware, '1.0.0');
    expect(i.compatible, isTrue);
  });
}

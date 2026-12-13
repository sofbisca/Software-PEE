// RUMO cane <-> phone BLE link, app side (flutter_blue_plus 1.3x).
//
// One object for the whole app. The app does three things with it:
//   1. first time: scanForCanes() + pair(device) while the cane's 60 s pairing
//      window is open; store link.deviceId (e.g. shared_preferences);
//   2. every start: RumoCaneLink(savedDeviceId: id).start() - it connects and
//      keeps reconnecting by itself;
//   3. listen to the streams (events, status, linkState) and call ack(),
//      sendCommand(), writeConfig(), setSensorStream().
//
// See INTEGRACAO_APP.md for how it plugs into the existing app.
import 'dart:async';
import 'dart:convert';
import 'dart:io' show Platform;

import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import 'rumo_protocol.dart';
import 'rumo_uuids.dart';

enum RumoLinkState {
  /// No device paired yet, or stop() was called.
  idle,

  /// Trying to (re)connect.
  connecting,

  /// Connected, encrypted, subscribed: events arrive.
  connected,

  /// The link dropped unexpectedly (out of range, cane off...).
  /// The app must warn the user by voice now (FR-A01) and notify the
  /// caregivers if it is still lost after 2 minutes.
  lost,

  /// The cane said it was shutting down (battery below 3.0 V): not a loss.
  caneShutdown,
}

class RumoCaneLink {
  RumoCaneLink({String? savedDeviceId}) : _deviceId = savedDeviceId;

  // ---- public streams ------------------------------------------------------
  Stream<RumoLinkState> get linkState => _linkCtrl.stream;
  Stream<CaneStatus> get status => _statusCtrl.stream;

  /// Each event arrives only once (repeats are filtered by seq).
  /// For SOS and POSSIBLE_FALL the app MUST call [ack] after handling it.
  Stream<CaneEvent> get events => _eventCtrl.stream;

  /// Only while [setSensorStream] (true) - 4 Hz.
  Stream<SensorData> get sensor => _sensorCtrl.stream;

  RumoLinkState get currentLinkState => _state;
  CaneStatus? get lastStatus => _lastStatus;
  CaneInfo? get info => _info;
  CaneConfig? get config => _config;

  /// The paired cane's id (Android: MAC address, iOS: UUID). Store it.
  String? get deviceId => _deviceId;

  bool get isConnected => _state == RumoLinkState.connected;

  // ---- tuning --------------------------------------------------------------
  static const Duration connectTimeout = Duration(seconds: 10);
  static const Duration retryDelay = Duration(seconds: 3);
  static const Duration duplicateWindow = Duration(minutes: 10);

  // ---- private -------------------------------------------------------------
  final _linkCtrl = StreamController<RumoLinkState>.broadcast();
  final _statusCtrl = StreamController<CaneStatus>.broadcast();
  final _eventCtrl = StreamController<CaneEvent>.broadcast();
  final _sensorCtrl = StreamController<SensorData>.broadcast();

  String? _deviceId;
  BluetoothDevice? _device;
  BluetoothCharacteristic? _chStatus, _chEvents, _chConfig, _chCommands, _chInfo, _chSensor;
  final List<StreamSubscription> _subs = [];
  StreamSubscription<BluetoothConnectionState>? _connSub;
  RumoLinkState _state = RumoLinkState.idle;
  CaneStatus? _lastStatus;
  CaneInfo? _info;
  CaneConfig? _config;
  bool _running = false;
  bool _loopActive = false;
  bool _sensorWanted = false;

  /// seq -> what we know about that event (to filter repeats and re-ACK).
  final Map<int, _SeenEvent> _seen = {};

  void _setState(RumoLinkState s) {
    if (_state == s) return;
    _state = s;
    _linkCtrl.add(s);
  }

  // ==========================================================================
  // Pairing (first time)

  /// Canes nearby that advertise the RUMO service. The cane only advertises
  /// to unknown phones while its pairing window is open (hold the button
  /// 10 s while charging).
  Future<List<ScanResult>> scanForCanes({Duration timeout = const Duration(seconds: 8)}) async {
    await _waitForBluetoothOn();
    final found = <String, ScanResult>{};
    final sub = FlutterBluePlus.onScanResults.listen((results) {
      for (final r in results) {
        found[r.device.remoteId.str] = r;
      }
    });
    await FlutterBluePlus.startScan(withServices: [RumoUuids.service], timeout: timeout);
    await FlutterBluePlus.isScanning.where((s) => s == false).first;
    await sub.cancel();
    final list = found.values.toList()..sort((a, b) => b.rssi.compareTo(a.rssi));
    return list;
  }

  /// Pair with [device] (from [scanForCanes]) and start the link.
  /// Throws if the cane refuses (pairing window closed) or does not answer.
  Future<void> pair(BluetoothDevice device) async {
    await stop();
    _device = device;
    await device.connect(timeout: connectTimeout, autoConnect: false);
    if (Platform.isAndroid) {
      // Just Works: Android may show a "Pair with RUMO-XXXX?" dialog.
      await device.createBond(timeout: 30);
    }
    await _setup(device); // on iOS the first encrypted read starts pairing
    _deviceId = device.remoteId.str;
    _running = true;
    _watchConnection(device);
    _setState(RumoLinkState.connected);
  }

  /// Forget the cane (the user wants to pair another one). On Android it also
  /// removes the bond; on iOS the user removes it in Settings > Bluetooth.
  Future<void> forget() async {
    final d = _device;
    await stop();
    if (d != null && Platform.isAndroid) {
      try {
        await d.removeBond();
      } catch (_) {}
    }
    _deviceId = null;
    _device = null;
  }

  // ==========================================================================
  // Connection loop

  /// Connect to the saved cane and keep the link up until [stop].
  Future<void> start() async {
    if (_deviceId == null) {
      _setState(RumoLinkState.idle);
      return;
    }
    _running = true;
    _device ??= BluetoothDevice.fromId(_deviceId!);
    unawaited(_reconnectLoop());
  }

  Future<void> stop() async {
    _running = false;
    await _connSub?.cancel();
    _connSub = null;
    await _cancelSubs();
    try {
      await _device?.disconnect();
    } catch (_) {}
    _setState(RumoLinkState.idle);
  }

  Future<void> _reconnectLoop() async {
    if (_loopActive) return;
    _loopActive = true;
    try {
      while (_running && _state != RumoLinkState.connected) {
        if (_state != RumoLinkState.lost && _state != RumoLinkState.caneShutdown) {
          _setState(RumoLinkState.connecting);
        }
        try {
          await _waitForBluetoothOn();
          final d = _device!;
          // Direct connection with a timeout, retried: faster than
          // autoConnect on most Android phones (CHECK on the test phone).
          await d.connect(timeout: connectTimeout, autoConnect: false);
          await _setup(d);
          _watchConnection(d);
          _setState(RumoLinkState.connected);
        } catch (e) {
          try {
            await _device?.disconnect();
          } catch (_) {}
          if (_running) await Future.delayed(retryDelay);
        }
      }
    } finally {
      _loopActive = false;
    }
  }

  void _watchConnection(BluetoothDevice d) {
    _connSub?.cancel();
    _connSub = d.connectionState.listen((s) {
      if (s != BluetoothConnectionState.disconnected) return;
      if (_state != RumoLinkState.connected) return;
      _cancelSubs();
      final shutdown = _lastStatus?.state == CaneState.shutdown;
      _setState(shutdown ? RumoLinkState.caneShutdown : RumoLinkState.lost);
      if (_running) unawaited(_reconnectLoop());
    });
  }

  Future<void> _waitForBluetoothOn() async {
    if (Platform.isAndroid && FlutterBluePlus.adapterStateNow != BluetoothAdapterState.on) {
      try {
        await FlutterBluePlus.turnOn(); // asks the user
      } catch (_) {}
    }
    await FlutterBluePlus.adapterState.where((s) => s == BluetoothAdapterState.on).first;
  }

  // ==========================================================================
  // After each connection: services, encryption, subscriptions

  Future<void> _setup(BluetoothDevice d) async {
    await _cancelSubs();
    final services = await d.discoverServices();
    final svc = services.firstWhere((s) => s.uuid == RumoUuids.service,
        orElse: () => throw StateError('not a RUMO cane'));
    BluetoothCharacteristic ch(Guid u) => svc.characteristics.firstWhere((c) => c.uuid == u,
        orElse: () => throw StateError('characteristic $u missing'));
    _chStatus = ch(RumoUuids.status);
    _chEvents = ch(RumoUuids.events);
    _chConfig = ch(RumoUuids.config);
    _chCommands = ch(RumoUuids.commands);
    _chInfo = ch(RumoUuids.deviceInfo);
    _chSensor = ch(RumoUuids.sensor);

    // Encrypted characteristics: the first read may fail while the phone
    // restores (or creates) the encryption. Retry for a few seconds.
    final infoBytes = await _retry(() => _chInfo!.read());
    _info = CaneInfo.parse(utf8.decode(infoBytes, allowMalformed: true));
    if (!_info!.compatible) {
      throw StateError('cane protocol ${_info!.protocol}, app expects $rumoProtocolVersion');
    }

    _subs.add(_chStatus!.onValueReceived.listen(_onStatus));
    _subs.add(_chEvents!.onValueReceived.listen(_onEvent));
    _subs.add(_chSensor!.onValueReceived.listen((b) {
      final s = SensorData.parse(b);
      if (s != null) _sensorCtrl.add(s);
    }));

    await _chStatus!.setNotifyValue(true);
    await _chEvents!.setNotifyValue(true); // indications: the cane now sends what it kept
    if (_sensorWanted) await _chSensor!.setNotifyValue(true);

    _onStatus(await _chStatus!.read());
    _config = CaneConfig.parse(await _chConfig!.read());
  }

  Future<List<int>> _retry(Future<List<int>> Function() f) async {
    for (var i = 0;; i++) {
      try {
        return await f();
      } catch (e) {
        if (i >= 4) rethrow;
        await Future.delayed(const Duration(seconds: 2));
      }
    }
  }

  Future<void> _cancelSubs() async {
    for (final s in _subs) {
      await s.cancel();
    }
    _subs.clear();
  }

  void _onStatus(List<int> b) {
    final s = CaneStatus.parse(b);
    if (s == null) return;
    _lastStatus = s;
    _statusCtrl.add(s);
  }

  void _onEvent(List<int> b) {
    final e = CaneEvent.parse(b);
    if (e == null) return;
    final now = DateTime.now();
    _seen.removeWhere((_, v) => now.difference(v.at) > duplicateWindow);

    final prev = _seen[e.seq];
    if (prev != null && prev.type == e.type) {
      // Repeat: the cane did not get our ACK (or it was still pending).
      // If the app already answered, answer again; otherwise keep waiting.
      final ack = prev.ack;
      if (ack != null) unawaited(_write(ack.bytes).catchError((_) {}));
      return;
    }
    _seen[e.seq] = _SeenEvent(e.type, now);
    _eventCtrl.add(e);
  }

  // ==========================================================================
  // Actions

  /// Acknowledge an SOS / POSSIBLE_FALL AFTER handling it (alert written to
  /// Firestore, or SMS sent). For an SOS pass [deadlineS] (e.g. 120): if no
  /// caregiver answers in time ([helpOnTheWay]), the cane sounds its siren.
  ///
  /// Never throws: if the link is down right now, the ACK is kept and sent
  /// when the cane repeats the event after reconnecting.
  Future<void> ack(CaneEvent e, {int deadlineS = 0}) async {
    final cmd = RumoCommand.ackEvent(e.seq, deadlineS: deadlineS);
    _seen[e.seq]?.ack = cmd;
    try {
      await _write(cmd.bytes);
    } catch (_) {}
  }

  Future<void> sendCommand(RumoCommand c) => _write(c.bytes);

  Future<void> sirenOn() => sendCommand(RumoCommand.sirenOn);
  Future<void> sirenOff() => sendCommand(RumoCommand.sirenOff);
  Future<void> cancelSos() => sendCommand(RumoCommand.cancelSos);
  Future<void> helpOnTheWay() => sendCommand(RumoCommand.helpOnTheWay);
  Future<void> fallConfirm() => sendCommand(RumoCommand.fallConfirm);
  Future<void> fallCancel() => sendCommand(RumoCommand.fallCancel);

  Future<CaneConfig?> readConfig() async {
    _requireConnected();
    _config = CaneConfig.parse(await _chConfig!.read());
    return _config;
  }

  /// Throws ArgumentError if a value is out of range (the cane would refuse it).
  Future<void> writeConfig(CaneConfig c) async {
    final bad = c.validate();
    if (bad != null) throw ArgumentError('configuration value out of range: $bad');
    _requireConnected();
    await _chConfig!.write(c.encode(), withoutResponse: false);
    _config = c;
  }

  /// Distances for the scene description (4 Hz). Turn on only while needed:
  /// it costs battery on both sides.
  Future<void> setSensorStream(bool on) async {
    _sensorWanted = on;
    if (isConnected) {
      try {
        await _chSensor!.setNotifyValue(on);
      } catch (_) {} // applied again at the next connection
    }
  }

  Future<void> _write(List<int> bytes) async {
    _requireConnected();
    await _chCommands!.write(bytes, withoutResponse: false);
  }

  // Not "isConnected": events can arrive (and be acknowledged) during _setup,
  // just before the state becomes connected.
  void _requireConnected() {
    if (_chCommands == null || _device?.isConnected != true) {
      throw StateError('cane not connected');
    }
  }

  Future<void> dispose() async {
    await stop();
    await _linkCtrl.close();
    await _statusCtrl.close();
    await _eventCtrl.close();
    await _sensorCtrl.close();
  }
}

class _SeenEvent {
  _SeenEvent(this.type, this.at);
  final CaneEventType type;
  final DateTime at;
  RumoCommand? ack; // set when the app acknowledged it
}

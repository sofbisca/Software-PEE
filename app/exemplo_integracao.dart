// Minimal test app for the BLE link (copy to lib/main.dart of an empty
// Flutter project, plus lib/rumo_ble/). In the real app, only the parts
// marked >>> are needed; the hooks call the functions that already exist.
import 'package:flutter/material.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import 'rumo_ble/rumo_ble.dart';

void main() => runApp(const MaterialApp(home: RumoTestPage()));

/// >>> In the real app: implement with the existing functions
/// (TTS service, SOS sending to Firestore/SMS, fall screen, history...).
class TestHooks implements RumoAppHooks {
  TestHooks(this.log);
  final void Function(String) log;

  @override
  Future<void> speak(String text) async => log('TTS: $text');
  @override
  Future<bool> sendSosAlert({required SosOrigin origin, required DateTime happenedAt}) async {
    log('SOS alert (${origin.name}, $happenedAt) -> Firestore / SMS');
    return true;
  }
  @override
  Future<void> sendSosCancelled() async => log('SOS cancelled -> Firestore');
  @override
  Future<bool> showFallPrompt() async {
    log('"Are you OK?" screen');
    return true;
  }
  @override
  Future<void> closeFallPrompt() async => log('close "Are you OK?"');
  @override
  Future<void> logEvent(CaneEvent e) async => log('history: $e');
  @override
  Future<void> describeScene(SensorData? s) async => log('scene description, cane: $s');
  @override
  Future<void> notifyCaregiversLinkLost() async => log('caregivers: link lost > 2 min');
  @override
  Future<void> notifyCaregiversLinkBack() async => log('caregivers: link back');
}

class RumoTestPage extends StatefulWidget {
  const RumoTestPage({super.key});
  @override
  State<RumoTestPage> createState() => _RumoTestPageState();
}

class _RumoTestPageState extends State<RumoTestPage> {
  final _log = <String>[];
  // >>> One link for the whole app. savedDeviceId comes from shared_preferences.
  final link = RumoCaneLink(savedDeviceId: null);
  late final RumoCaneController controller;
  CaneStatus? status;
  RumoLinkState linkState = RumoLinkState.idle;
  List<ScanResult> found = [];

  void log(String s) => setState(() => _log.insert(0, '${TimeOfDay.now().format(context)}  $s'));

  @override
  void initState() {
    super.initState();
    controller = RumoCaneController(link, TestHooks(log))..attach(); // >>>
    link.status.listen((s) => setState(() => status = s));
    link.linkState.listen((s) => setState(() => linkState = s));
    link.events.listen((e) => log('event: $e'));
    link.start(); // >>> does nothing until a cane is paired
  }

  @override
  void dispose() {
    controller.detach();
    link.dispose();
    super.dispose();
  }

  Future<void> _scan() async {
    log('scanning (open the pairing window on the cane)...');
    final r = await link.scanForCanes();
    setState(() => found = r);
    log('${r.length} cane(s) found');
  }

  Future<void> _pair(ScanResult r) async {
    try {
      await link.pair(r.device);
      log('paired with ${link.info}, id ${link.deviceId} (store it!)');
      setState(() => found = []);
    } catch (e) {
      log('pairing failed: $e');
    }
  }

  Future<void> _try(Future<void> Function() f) async {
    try {
      await f();
    } catch (e) {
      log('error: $e');
    }
  }

  @override
  Widget build(BuildContext context) {
    final ok = link.isConnected;
    return Scaffold(
      appBar: AppBar(title: Text('RUMO BLE - ${linkState.name}')),
      body: Column(children: [
        Padding(
          padding: const EdgeInsets.all(8),
          child: Text(status?.toString() ?? 'no status', style: const TextStyle(fontSize: 16)),
        ),
        Wrap(spacing: 8, runSpacing: 4, children: [
          ElevatedButton(onPressed: _scan, child: const Text('Scan')),
          ElevatedButton(onPressed: ok ? () => _try(link.sirenOn) : null, child: const Text('Siren on')),
          ElevatedButton(onPressed: ok ? () => _try(link.sirenOff) : null, child: const Text('Siren off')),
          ElevatedButton(onPressed: ok ? () => _try(controller.cancelSos) : null, child: const Text('Cancel SOS')),
          ElevatedButton(onPressed: ok ? () => _try(controller.caregiverAnswered) : null, child: const Text('Help on the way')),
          ElevatedButton(onPressed: ok ? () => _try(() => controller.answerFall(ok: true)) : null, child: const Text("I'm fine")),
          ElevatedButton(onPressed: ok ? () => _try(() => controller.answerFall(ok: false)) : null, child: const Text('I need help')),
          ElevatedButton(
            onPressed: ok
                ? () => _try(() async {
                      final c = await link.readConfig();
                      if (c == null) return;
                      c.motorIntensityPct = c.motorIntensityPct == 80 ? 60 : 80;
                      await link.writeConfig(c);
                      log('motor intensity -> ${c.motorIntensityPct} %');
                    })
                : null,
            child: const Text('Toggle intensity'),
          ),
        ]),
        for (final r in found)
          ListTile(
            title: Text(r.device.platformName.isEmpty ? r.device.remoteId.str : r.device.platformName),
            subtitle: Text('RSSI ${r.rssi} dBm'),
            trailing: const Icon(Icons.link),
            onTap: () => _pair(r),
          ),
        const Divider(),
        Expanded(child: ListView(children: [for (final l in _log) Text(l, style: const TextStyle(fontSize: 12))])),
      ]),
    );
  }
}

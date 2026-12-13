// Glue between the BLE link and the rest of the user app.
//
// The app implements RumoAppHooks with the functions it ALREADY has (SOS
// alert to Firestore + SMS fallback, TTS, scene description, fall prompt).
// This controller decides when to call them and when to answer the cane,
// following PROTOCOLO_BLE.md sections 9-10 and D2.a section 5.4.
import 'dart:async';

import 'rumo_cane_link.dart';
import 'rumo_protocol.dart';

/// What the app must provide. Each method maps to something the app already
/// does today with its simulation buttons.
abstract class RumoAppHooks {
  /// Read a message aloud in Portuguese (TTS).
  Future<void> speak(String text);

  /// Send the SOS alert (Firestore; SMS if there is no internet) with the GPS
  /// position. Return true once it was written to Firestore OR the SMS left:
  /// only then is the cane acknowledged.
  Future<bool> sendSosAlert({required SosOrigin origin, required DateTime happenedAt});

  /// Tell the caregivers the SOS was cancelled by the user.
  Future<void> sendSosCancelled();

  /// Possible fall: show the "Are you OK?" screen (voice + two big buttons).
  /// The screen calls controller.answerFall(ok: true/false).
  /// Return true when the screen is showing (then the cane is acknowledged).
  Future<bool> showFallPrompt();

  /// Close the "Are you OK?" screen (the cane was picked up / answered on it).
  Future<void> closeFallPrompt();

  /// Record a non-urgent event in the history (dropped, low battery...).
  Future<void> logEvent(CaneEvent e);

  /// Double press on the cane: describe the scene. [sensor] has the cane's
  /// distances when available (may be null).
  Future<void> describeScene(SensorData? sensor);

  /// The link has been lost for 2 minutes: notify the caregivers.
  Future<void> notifyCaregiversLinkLost();

  /// The link came back after notifyCaregiversLinkLost().
  Future<void> notifyCaregiversLinkBack();
}

class RumoCaneController {
  RumoCaneController(this.link, this.hooks);

  final RumoCaneLink link;
  final RumoAppHooks hooks;

  /// Deadline sent with the SOS ACK: the cane sounds the siren if no
  /// caregiver answered (helpOnTheWay) within this time.
  static const int sosDeadlineS = 120;
  static const Duration caregiverLinkLostDelay = Duration(minutes: 2);

  final List<StreamSubscription> _subs = [];
  Timer? _linkLostTimer;
  bool _caregiversToldLinkLost = false;
  SensorData? _lastSensor;

  void attach() {
    _subs.add(link.events.listen(_onEvent));
    _subs.add(link.linkState.listen(_onLinkState));
    _subs.add(link.sensor.listen((s) => _lastSensor = s));
  }

  Future<void> detach() async {
    _linkLostTimer?.cancel();
    for (final s in _subs) {
      await s.cancel();
    }
    _subs.clear();
  }

  // ---- from the cane -------------------------------------------------------
  Future<void> _onEvent(CaneEvent e) async {
    switch (e.type) {
      case CaneEventType.sos:
        await hooks.speak('A enviar alerta SOS.');
        final ok = await hooks.sendSosAlert(
            origin: e.sosOrigin ?? SosOrigin.button, happenedAt: e.happenedAt);
        if (ok) {
          await link.ack(e, deadlineS: sosDeadlineS);
          await hooks.speak('Alerta SOS enviado aos cuidadores.');
        } else {
          // No internet and no SMS: do NOT ack. The cane keeps repeating the
          // SOS (filtered here) and, offline, sounds its siren.
          await hooks.speak('Não foi possível enviar o alerta. A cana vai tocar a sirene.');
          await link.sirenOn().catchError((_) {});
        }
        break;

      case CaneEventType.sosCancelled:
        await hooks.sendSosCancelled();
        await hooks.speak('Alerta SOS cancelado.');
        break;

      case CaneEventType.possibleFall:
        if (await hooks.showFallPrompt()) await link.ack(e);
        break;

      case CaneEventType.userOk:
      case CaneEventType.canePickedUp:
        await hooks.closeFallPrompt();
        await hooks.logEvent(e);
        break;

      case CaneEventType.sceneRequest:
        await link.setSensorStream(true);
        await Future.delayed(const Duration(milliseconds: 600)); // 2 samples at 4 Hz
        await hooks.describeScene(_lastSensor);
        await link.setSensorStream(false);
        break;

      case CaneEventType.batteryRequest:
        await hooks.speak('Bateria da cana a ${e.batteryPct ?? link.lastStatus?.batteryPct ?? 0} por cento.');
        break;

      case CaneEventType.lowBattery:
        await hooks.speak('Bateria da cana fraca, ${e.batteryPct ?? 0} por cento. Carregue a cana.');
        await hooks.logEvent(e);
        break;

      case CaneEventType.sensorFailure:
        await hooks.speak(e.failedSensor == 1
            ? 'Atenção: o sensor de cima da cana não está a funcionar.'
            : 'Atenção: o sensor da frente da cana não está a funcionar.');
        await hooks.logEvent(e);
        break;

      case CaneEventType.magneticDisturbance:
        await hooks.speak('Bússola suspensa por interferência magnética.');
        break;

      case CaneEventType.caneDropped:
        await hooks.speak('A cana caiu.');
        await hooks.logEvent(e);
        break;

      case CaneEventType.unknown:
        break;
    }
  }

  Future<void> _onLinkState(RumoLinkState s) async {
    switch (s) {
      case RumoLinkState.lost:
        await hooks.speak('Ligação à cana perdida.'); // FR-A08: immediately
        _linkLostTimer?.cancel();
        _linkLostTimer = Timer(caregiverLinkLostDelay, () async {
          _caregiversToldLinkLost = true;
          await hooks.notifyCaregiversLinkLost();
        });
        break;
      case RumoLinkState.connected:
        _linkLostTimer?.cancel();
        if (_caregiversToldLinkLost) {
          _caregiversToldLinkLost = false;
          await hooks.notifyCaregiversLinkBack();
        }
        await hooks.speak('Cana ligada.');
        break;
      case RumoLinkState.caneShutdown:
        await hooks.speak('A cana desligou-se por bateria fraca.');
        break;
      case RumoLinkState.idle:
      case RumoLinkState.connecting:
        break;
    }
  }

  // ---- from the app UI -----------------------------------------------------

  /// Answer of the "Are you OK?" screen.
  Future<void> answerFall({required bool ok}) =>
      ok ? link.fallCancel() : link.fallConfirm(); // "I need help" -> the cane sends SOS

  /// SOS cancel button in the app.
  Future<void> cancelSos() => link.cancelSos();

  /// Call when a caregiver answers the alert (e.g. Firestore listener on the
  /// alert document: status == "acknowledged").
  Future<void> caregiverAnswered() async {
    await link.helpOnTheWay();
    await hooks.speak('Um cuidador recebeu o alerta e vem a caminho.');
  }
}

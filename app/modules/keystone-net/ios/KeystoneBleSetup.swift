import CoreBluetooth
import Foundation

/// GATT client for Keystone BLE onboarding (service 8e4f0001-7d68-4a0e-aa1c-5d39ba6bb870).
///
/// Matches firmware/brain-s3/main/ble_setup.cpp:
///   info       8e4f0002-...  READ             HubInfo JSON
///   wifi_scan  8e4f0003-...  WRITE + NOTIFY   {"op":"scan"} -> streamed frames
///   apply      8e4f0004-...  WRITE + NOTIFY   {"ssid","password","token"} -> joining/ok/failed
///   abort      8e4f0005-...  WRITE            {"op":"abort"}
final class BleSetupClient: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
  static let serviceUuid = CBUUID(string: "8E4F0001-7D68-4A0E-AA1C-5D39BA6BB870")
  static let infoUuid = CBUUID(string: "8E4F0002-7D68-4A0E-AA1C-5D39BA6BB870")
  static let scanUuid = CBUUID(string: "8E4F0003-7D68-4A0E-AA1C-5D39BA6BB870")
  static let applyUuid = CBUUID(string: "8E4F0004-7D68-4A0E-AA1C-5D39BA6BB870")
  static let abortUuid = CBUUID(string: "8E4F0005-7D68-4A0E-AA1C-5D39BA6BB870")

  private var central: CBCentralManager?
  private var targetId: UUID?
  private var peripheral: CBPeripheral?
  private var infoChar: CBCharacteristic?
  private var scanChar: CBCharacteristic?
  private var applyChar: CBCharacteristic?
  private var abortChar: CBCharacteristic?
  private var pendingConnect = false
  private var readyEmitted = false

  private let onEvent: ([String: Any?]) -> Void

  init(onEvent: @escaping ([String: Any?]) -> Void) {
    self.onEvent = onEvent
    super.init()
  }

  func connect(peripheralId: String) {
    guard let uuid = UUID(uuidString: peripheralId) else {
      onEvent(["kind": "error", "message": "Invalid Bluetooth device ID"])
      return
    }
    resetConnection()
    targetId = uuid
    pendingConnect = true

    if central == nil {
      central = CBCentralManager(delegate: self, queue: nil,
                                 options: [CBCentralManagerOptionShowPowerAlertKey: true])
      return
    }
    attemptConnectIfPoweredOn()
  }

  func readInfo() {
    guard let p = peripheral, let ch = infoChar else {
      onEvent(["kind": "error", "message": "Hub info characteristic is not ready"])
      return
    }
    p.readValue(for: ch)
  }

  func scanWifi() {
    guard let p = peripheral, let ch = scanChar else {
      onEvent(["kind": "error", "message": "Wi-Fi scan characteristic is not ready"])
      return
    }
    guard let data = "{\"op\":\"scan\"}".data(using: .utf8) else { return }
    p.writeValue(data, for: ch, type: .withResponse)
  }

  func apply(json: String) {
    guard let p = peripheral, let ch = applyChar else {
      onEvent(["kind": "error", "message": "Apply characteristic is not ready"])
      return
    }
    guard let data = json.data(using: .utf8) else { return }
    p.writeValue(data, for: ch, type: .withResponse)
  }

  func abort() {
    guard let p = peripheral, let ch = abortChar else { return }
    if let data = "{\"op\":\"abort\"}".data(using: .utf8) {
      p.writeValue(data, for: ch, type: .withResponse)
    }
  }

  func disconnect() {
    pendingConnect = false
    targetId = nil
    central?.stopScan()
    if let p = peripheral {
      central?.cancelPeripheralConnection(p)
    }
    resetConnection()
  }

  private func resetConnection() {
    peripheral?.delegate = nil
    peripheral = nil
    infoChar = nil
    scanChar = nil
    applyChar = nil
    abortChar = nil
    readyEmitted = false
  }

  private func attemptConnectIfPoweredOn() {
    guard pendingConnect, let central = central, central.state == .poweredOn, let uuid = targetId else {
      return
    }
    let known = central.retrievePeripherals(withIdentifiers: [uuid])
    if let found = known.first {
      pendingConnect = false
      peripheral = found
      found.delegate = self
      central.connect(found, options: nil)
      return
    }
    central.scanForPeripherals(withServices: [Self.serviceUuid], options: nil)
  }

  // MARK: - CBCentralManagerDelegate

  func centralManagerDidUpdateState(_ central: CBCentralManager) {
    switch central.state {
    case .poweredOn:
      attemptConnectIfPoweredOn()
    case .poweredOff:
      onEvent(["kind": "error", "message": "Bluetooth is turned off"])
    case .unauthorized:
      onEvent(["kind": "error", "message": "Bluetooth permission is denied"])
    case .unsupported:
      onEvent(["kind": "error", "message": "Bluetooth is not supported on this device"])
    default:
      break
    }
  }

  func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                      advertisementData: [String: Any], rssi RSSI: NSNumber) {
    guard pendingConnect, let uuid = targetId, peripheral.identifier == uuid else { return }
    pendingConnect = false
    central.stopScan()
    self.peripheral = peripheral
    peripheral.delegate = self
    central.connect(peripheral, options: nil)
  }

  func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
    onEvent([
      "kind": "connected",
      "id": peripheral.identifier.uuidString,
      "name": peripheral.name,
    ])
    peripheral.discoverServices([Self.serviceUuid])
  }

  func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
    resetConnection()
    onEvent(["kind": "error", "message": error?.localizedDescription ?? "Could not connect to hub"])
  }

  func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
    resetConnection()
    onEvent(["kind": "disconnected", "reason": error?.localizedDescription])
  }

  // MARK: - CBPeripheralDelegate

  func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
    if let error = error {
      onEvent(["kind": "error", "message": error.localizedDescription])
      return
    }
    guard let service = peripheral.services?.first(where: { $0.uuid == Self.serviceUuid }) else {
      onEvent(["kind": "error", "message": "Keystone setup service not found on this device"])
      return
    }
    peripheral.discoverCharacteristics([Self.infoUuid, Self.scanUuid, Self.applyUuid, Self.abortUuid], for: service)
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
    if let error = error {
      onEvent(["kind": "error", "message": error.localizedDescription])
      return
    }
    for ch in service.characteristics ?? [] {
      switch ch.uuid {
      case Self.infoUuid:
        infoChar = ch
      case Self.scanUuid:
        scanChar = ch
        peripheral.setNotifyValue(true, for: ch)
      case Self.applyUuid:
        applyChar = ch
        peripheral.setNotifyValue(true, for: ch)
      case Self.abortUuid:
        abortChar = ch
      default:
        break
      }
    }
    if let info = infoChar {
      peripheral.readValue(for: info)
    }
    if !readyEmitted && infoChar != nil && scanChar != nil && applyChar != nil {
      readyEmitted = true
      onEvent(["kind": "ready"])
    }
  }

  func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
    if let error = error {
      onEvent(["kind": "error", "message": error.localizedDescription])
      return
    }
    guard let data = characteristic.value, let text = String(data: data, encoding: .utf8) else { return }
    switch characteristic.uuid {
    case Self.infoUuid:
      onEvent(["kind": "info", "data": text])
    case Self.scanUuid:
      onEvent(["kind": "scanFrame", "data": text])
    case Self.applyUuid:
      onEvent(["kind": "applyStatus", "data": text])
    default:
      break
    }
  }

  func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
    if let error = error {
      onEvent(["kind": "error", "message": error.localizedDescription])
    }
  }
}

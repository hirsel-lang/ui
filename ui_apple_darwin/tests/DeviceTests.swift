// No TCC prompts, active keyboard registrations, data store writes or
// screen, camera, microphone, contacts, calendar or BLE access.
#if HIRSEL_ALL_TESTS
import AppKit
import Contacts
import CoreLocation
import CoreSpotlight

private func word(_ n: Int) -> Data { withUnsafeBytes(of: UInt32(n).littleEndian) { Data($0) } }
private func field(_ s: String) -> Data { word(s.utf8.count) + Data(s.utf8) }

@MainActor private func rejects(_ failure: Failure, _ operation: () async throws -> Void) async throws {
    do {
        try await operation()
        fatalError("Expected \(failure)")
    } catch let error as Failure {
        precondition(error == failure, "Expected \(failure), got \(error)")
    }
}

// Feed raw record bodies to the same parser as the system callback.
// No lookup is made by this test, even when the network is available.
@MainActor private final class ResolverFixture: ServiceResolver {
    var calls: [String] = []
    func records(_ owner: String, mx: Bool) async throws -> [ServiceRecord] {
        calls.append(owner)
        let header = mx ? Data([0, 7]) : Data([0, 1, 0, 40, 3, 225])
        let target = Data([4]) + Data("MAIL".utf8) + Data([7]) + Data("example".utf8) + Data([0])
        return [ServiceRecord.parse(header + target, mx: mx)!]
    }
}

@MainActor private func checkResolver(_ w: NSWindow) async throws {
    let mock = ResolverFixture()
    let service = ResolverService(provider: mock)
    let name = field("EXAMPLE.org")
    let mx = try await service.perform(1, data: name + field(""), window: w)
    let srv = try await service.perform(2, data: name + field("_imaps._tcp"), window: w)
    let first = try JSONDecoder().decode([ServiceRecord].self, from: mx)
    let second = try JSONDecoder().decode([ServiceRecord].self, from: srv)
    precondition(first == [ServiceRecord(target: "mail.example", priority: 7, weight: 0, port: 0)])
    precondition(second == [ServiceRecord(target: "mail.example", priority: 1, weight: 40, port: 993)])
    for malformed in [Data(), Data([0,1,0]), Data([0,1,192,0]), Data([0,1,9,65]), Data([0,0,1,65,0,1]),
                      Data([0,1,1,97,3,98,46,99,0]), Data([0,0,1,97,1,98,0,0])] {
        precondition(ServiceRecord.parse(malformed, mx: true) == nil)
        precondition(ServiceRecord.parse(malformed, mx: false) == nil)
    }
    for domain in ["localhost", "person@example.org", ".com", "a..b", "127.0.0.1", "http://example.org"] {
        try await rejects(.invalid) { _ = try await service.perform(1, data: field(domain) + field(""), window: w) }
    }
    for serviceName in ["", "http", "_smtp._tcp.other", "_smtp._http", "_-bad._udp"] {
        try await rejects(.invalid) { _ = try await service.perform(2, data: name + field(serviceName), window: w) }
    }
    precondition(mock.calls == ["example.org.", "_imaps._tcp.example.org."])
}

// Use a stand-in for every change. The test binary never registers as
// a login item and never changes the user's handler for any URL scheme.
@MainActor
private final class SettingsFixture: ApplicationRegistration {
    var login: RegistrationStatus.Login = .off
    var actions = [String]()
    var selected = false
    var cancelled = false
    func status(for scheme: String) -> RegistrationStatus {
        RegistrationStatus(login: login, can_choose: scheme == "mailto", selected: selected && scheme == "mailto",
                           handler: selected ? "Example" : "Mail")
    }
    func setLogin(_ enabled: Bool) async throws {
        actions.append(enabled ? "enable" : "disable")
        login = enabled ? .needsApproval : .off
    }
    func makeDefault(for scheme: String) async throws {
        if cancelled { throw Failure.cancelled }
        actions.append(scheme)
        selected = true
    }
    func manageLoginItems() { actions.append("settings") }
}

@MainActor
private func checkRegistration(_ w: NSWindow) async throws {
    let mock = SettingsFixture()
    let service = RegistrationService(provider: mock)
    func perform(_ method: UInt32, _ scheme: String) async throws -> RegistrationStatus {
        let data = try await service.perform(method, data: field(scheme), window: w)
        return try JSONDecoder().decode(RegistrationStatus.self, from: data)
    }
    let status = try await perform(1, "mailto")
    precondition(status.login == .off && status.handler == "Mail" && !status.selected && mock.actions.isEmpty)
    try await rejects(.invalid) { _ = try await perform(4, "mailto:") }
    try await rejects(.invalid) { _ = try await perform(4, "") }
    try await rejects(.notAllowed) { _ = try await perform(4, "https") }
    try await rejects(.invalid) { _ = try await service.perform(2, data: field("mailto") + word(1), window: w) }
    mock.cancelled = true
    try await rejects(.cancelled) { _ = try await perform(4, "mailto") }
    precondition(!mock.selected && mock.actions.isEmpty)
    mock.cancelled = false
    let answer = try await perform(4, "mailto")
    precondition(answer.selected && mock.actions == ["mailto"])
    _ = try await perform(4, "mailto")
    let approval = try await perform(2, "")
    precondition(approval.login == .needsApproval)
    _ = try await perform(2, "")
    _ = try await perform(5, "")
    let off = try await perform(3, "")
    precondition(off.login == .off && mock.actions == ["mailto", "enable", "settings", "disable"])
}

@MainActor
private final class Shortcuts: ShortcutRegistry {
    var pressed: (@MainActor () -> Void)?
    var removed = 0

    func register(scan: UInt32, modifiers: UInt32, pressed: @escaping @MainActor () -> Void) throws -> UInt32 {
        precondition(scan == 8 && modifiers != 0 && self.pressed == nil)
        self.pressed = pressed
        return 42
    }

    func unregister(_ token: UInt32) {
        precondition(token == 42 && pressed != nil)
        pressed = nil
        removed += 1
    }
}

@MainActor
private func checkShortcuts(_ w: NSWindow) async throws {
    let fake = Shortcuts()
    let keys = HotKeyService()
    keys.registry = fake
    var actions: [UInt32] = []
    keys.start { action, data in
        precondition(data.length == 0)
        actions.append(action)
    }
    for mask in [0, 1, 16, 255] {
        try await rejects(.invalid) {
            _ = try await keys.perform(1, data: word(17) + word(8) + word(mask), window: w)
        }
    }
    let chord = word(17) + word(8) + word(10)
    _ = try await keys.perform(1, data: chord, window: w)
    try await rejects(.conflict) { _ = try await keys.perform(1, data: chord, window: w) }
    fake.pressed?()
    precondition(actions == [17])
    _ = try await keys.perform(2, data: word(17), window: w)
    precondition(fake.removed == 1)
    _ = try await keys.perform(1, data: chord, window: w)
    keys.invalidate()
    precondition(fake.removed == 2 && fake.pressed == nil)
}

@MainActor
private func checkMedia(_ w: NSWindow) async throws {
    let capture = CapturedData()
    let first = try capture.keep(Data([1, 2, 3]), type: "public.jpeg")
    let info = try JSONDecoder().decode(CapturedData.Info.self, from: first)
    let id = word(Int(info.revision))
    let body = try capture.perform(1001, id + word(1) + word(2))
    precondition(body == Data([2, 3]))
    try await rejects(.invalid) { _ = try capture.perform(1001, id + word(2) + word(2)) }
    try await rejects(.invalid) { _ = try capture.perform(1001, id + word(0) + word(0)) }
    _ = try capture.keep(Data([42]), type: "com.apple.m4a-audio", duration: 10)
    try await rejects(.notFound) { _ = try capture.perform(1002, id) }
    let other = CapturedData()
    try await rejects(.notFound) { _ = try other.perform(1001, id + word(0) + word(1)) }
    let url: URL
    do {
        let file = try RecordingFile(extension: "mp4")
        url = file.url
        try body.write(to: url)
        let chunk = try await file.read()
        precondition(chunk == body)
    }
    precondition(!FileManager.default.fileExists(atPath: url.deletingLastPathComponent().path))
    let screen = ScreenService()
    try await rejects(.invalid) { _ = try await screen.perform(3, data: word(0), window: w) }
    precondition(!w.isVisible)
    try await rejects(.notAllowed) { _ = try await screen.perform(3, data: word(2), window: w) }
    try await rejects(.notFound) { _ = try await screen.perform(4, data: Data(), window: w) }
    try await rejects(.invalid) { _ = try await MicrophoneService().perform(3, data: word(601), window: w) }
    let audio = AudioService()
    try await rejects(.notFound) { _ = try await audio.perform(5, data: Data(), window: w) }
    _ = try await audio.perform(7, data: word(5), window: w)
    _ = try await audio.perform(8, data: word(0) + body, window: w)
    try await rejects(.invalid) { _ = try await audio.perform(8, data: word(1) + body, window: w) }
    try await rejects(.invalid) { _ = try await audio.perform(9, data: Data(), window: w) }
    _ = try await audio.perform(4, data: Data(), window: w)
    try await rejects(.invalid) { _ = try await audio.perform(8, data: word(2) + body, window: w) }
}

// Use synthetic cards and an unprovisioned test app. No Contacts store
// access or permission prompts are needed to exercise the protocol.
@MainActor private func checkContactExchange(_ w: NSWindow) async throws {
    precondition(!AppAccess.description("NSContactsUsageDescription"))
    let service = ContactExchangeService()
    let card = field("Zoë Watanabe") + field("work@example.org") + field("+31 20") + field("Studio")
    let record = try ExchangeCard.input(card)
    let person = CNMutableContact()
    record.fill(person)
    precondition(person.givenName == "Zoë" && person.familyName == "Watanabe")
    person.givenName = "Zoey"
    person.organizationName = "Art school"
    let revised = try ExchangeCard.input(field("Zoe") + field("WORK@example.org") + field("+3-120") + field("New"))
    revised.fill(person)
    precondition(person.phoneNumbers.count == 1 && person.emailAddresses.count == 1)
    precondition(person.givenName == "Zoey" && person.organizationName == "Art school")
    precondition(ExchangeCard.read(person)?.name == "Zoey Watanabe")
    var queue = ExchangeQueue()
    try queue.load(Array(repeating: record, count: 66))
    let first = try queue.page(0)
    precondition(first.cards.count == 64 && first.next == 64)
    let last = try queue.page(64)
    precondition(last.next == 0 && last.cards.count == 2)
    try await rejects(.invalid) { _ = try queue.page(64) }
    try await rejects(.overflow) { try queue.load(Array(repeating: record, count: 10001)) }
    try await rejects(.invalid) { _ = try ExchangeCard.input(field("A") + field("a@@b") + word(0) + word(0)) }
    try await rejects(.invalid) { _ = try await service.perform(1, data: word(0), window: w) }
    try await rejects(.invalid) { _ = try await service.perform(2, data: word(10000), window: w) }
    try await rejects(.invalid) { _ = try await service.perform(3, data: card + word(1), window: w) }
    try await rejects(.notAllowed) { _ = try await service.perform(2, data: word(0), window: w) }
    try await rejects(.notAllowed) { _ = try await service.perform(3, data: card, window: w) }
    service.invalidate()
}

@MainActor
func checkDevices(_ w: NSWindow) async throws {
    try await checkRegistration(w)
    try await checkResolver(w)
    try await checkContactExchange(w)
    let protected: [(Service, String)] = [
        (CameraService(), "NSCameraUsageDescription"), (MicrophoneService(), "NSMicrophoneUsageDescription"),
        (LocationService(), "NSLocationUsageDescription"), (ContactsService(), "NSContactsUsageDescription"),
        (CalendarService(), "NSCalendarsFullAccessUsageDescription"), (BluetoothService(), "NSBluetoothAlwaysUsageDescription"),
    ]
    for (service, description) in protected {
        precondition(!AppAccess.description(description))
        for method in [1, 2] as [UInt32] {
            let code = try await service.perform(method, data: Data(), window: w)
            precondition(code == DeviceAccess.missingDescription.data)
            try await rejects(.invalid) { _ = try await service.perform(method, data: word(0), window: w) }
        }
        service.invalidate()
    }
    let fix = try LocationFix(CLLocation(latitude: 51.4, longitude: 4.1))
    precondition(fix.latitude == 51.4 && fix.longitude == 4.1)
    try await rejects(.unavailable) { _ = try LocationFix(CLLocation(latitude: 91, longitude: 0)) }
    try await rejects(.invalid) { _ = try bluetoothUUID("invalid") }
    for value in ["180F", "0000180F", "0000180f-0000-1000-8000-00805f9b34fb"] { _ = try bluetoothUUID(value) }
    try await rejects(.notFound) {
        _ = try await BluetoothService().perform(4, data: word(43) + field("2A19"), window: w)
    }
    try await rejects(.invalid) { _ = try await ContactsService().perform(3, data: field("  ") + word(8), window: w) }
    try await rejects(.invalid) { _ = try await CalendarService().perform(3, data: Data(count: 20), window: w) }
    try await rejects(.notAllowed) { _ = try await LocationService().perform(3, data: Data(), window: w) }
    let cloud = ICloudService()
    precondition(!ICloudService.hasKVS() && !ICloudService.allows("iCloud.example.fixture"))
    try await rejects(.notAllowed) { _ = try await cloud.perform(2, data: field("test"), window: w) }
    try await rejects(.notAllowed) { _ = try await cloud.perform(10, data: field("iCloud.example.fixture"), window: w) }
    let fields = field("work") + field("Title") + field("A summary")
    let item = try SpotlightService.item(fields + word(10) + word(1) + field("word"))
    precondition(item.uniqueIdentifier == "hirsel.ui.v1.work" && item.attributeSet.title == "Title")
    precondition(item.attributeSet.keywords == ["word"])
    try await rejects(.invalid) { _ = try SpotlightService.item(fields + word(0) + word(0)) }
    let done = Response<Int>()
    let value = try await done.wait(seconds: 1) { done.resolve(31); done.resolve(32) }
    precondition(value == 31)
    let pending = Response<Int>()
    let wait = Task { try await pending.wait(seconds: 30) {} }
    await Task.yield()
    wait.cancel()
    do { _ = try await wait.value; fatalError("Expected cancellation") }
    catch is CancellationError {}
    catch Failure.cancelled {}
    try await checkShortcuts(w)
    try await checkMedia(w)
    print("Device service permission, cleanup and wire tests passed.")
}
#endif

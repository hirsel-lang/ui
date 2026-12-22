#if HIRSEL_REGISTRATION
import AppKit
import ServiceManagement

struct RegistrationStatus: Codable, Equatable, Sendable {
    enum Login: String, Codable, Sendable {
        case off = "Off", on = "On", needsApproval = "NeedsApproval", unavailable = "Unavailable"
    }

    var login: Login = .unavailable
    var can_choose = false
    var selected = false
    var handler = ""
}

@MainActor
protocol ApplicationRegistration {
    func status(for scheme: String) -> RegistrationStatus
    func setLogin(_ enabled: Bool) async throws
    func makeDefault(for scheme: String) async throws
    func manageLoginItems()
}

@MainActor
private struct SystemRegistration: ApplicationRegistration {
    private var bundled: Bool {
        Bundle.main.bundleURL.pathExtension.lowercased() == "app" && Bundle.main.bundleIdentifier != nil
    }

    private func declares(_ scheme: String) -> Bool {
        guard bundled, !scheme.isEmpty,
              let types = Bundle.main.object(forInfoDictionaryKey: "CFBundleURLTypes") as? [[String: Any]] else {
            return false
        }
        return types.contains { value in
            (value["CFBundleURLSchemes"] as? [String])?.contains { $0.lowercased() == scheme } == true
        }
    }

    func status(for scheme: String) -> RegistrationStatus {
        var result = RegistrationStatus()
        guard bundled else { return result }
        switch SMAppService.mainApp.status {
        case .enabled: result.login = .on
        case .requiresApproval: result.login = .needsApproval
        case .notRegistered, .notFound: result.login = .off
        @unknown default: result.login = .unavailable
        }
        result.can_choose = declares(scheme)
        guard result.can_choose, let url = URL(string: "\(scheme):"),
              let app = NSWorkspace.shared.urlForApplication(toOpen: url) else { return result }
        result.selected = app.resolvingSymlinksInPath().standardizedFileURL.path ==
            Bundle.main.bundleURL.resolvingSymlinksInPath().standardizedFileURL.path
        let label = FileManager.default.displayName(atPath: app.path)
        let name = label.hasSuffix(".app") ? String(label.dropLast(4)) : label
        // Display names are supplied by another application. Preserve no
        // path, line breaks, controls or direction overrides in this label.
        let visible = name.unicodeScalars.filter {
            $0.properties.generalCategory != .control && $0.properties.generalCategory != .format &&
            $0.properties.generalCategory != .lineSeparator && $0.properties.generalCategory != .paragraphSeparator
        }
        result.handler = String(visible.prefix(128))
        return result
    }

    func setLogin(_ enabled: Bool) async throws {
        guard bundled else { throw Failure.unavailable }
        if enabled {
            try SMAppService.mainApp.register()
        } else {
            try await SMAppService.mainApp.unregister()
        }
    }

    func makeDefault(for scheme: String) async throws {
        guard declares(scheme) else { throw Failure.notAllowed }
        try await NSWorkspace.shared.setDefaultApplication(at: Bundle.main.bundleURL, toOpenURLsWithScheme: scheme)
    }

    func manageLoginItems() { SMAppService.openSystemSettingsLoginItems() }
}

@MainActor
@objc(happle_RegistrationV1)
public final class RegistrationService: Service {
    private let provider: any ApplicationRegistration
    private var changing = false

    override init() { provider = SystemRegistration(); super.init() }
    init(provider: any ApplicationRegistration) { self.provider = provider; super.init() }

    override func perform(_ method: UInt32, data: Data, window: NSWindow) async throws -> Data {
        guard (1...5).contains(method) else { throw Failure.unsupported }
        var input = Input(data)
        let scheme = try input.string(limit: 63, empty: true)
        try input.end()
        if !scheme.isEmpty || method == 4 {
            guard let first = scheme.utf8.first, (97...122).contains(first),
                  scheme.utf8.allSatisfy({ (97...122).contains($0) || (48...57).contains($0) ||
                      $0 == 43 || $0 == 45 || $0 == 46 }) else { throw Failure.invalid }
        }
        let status = provider.status(for: scheme)
        if method == 1 { return try encoded(status) }
        guard !changing else { throw Failure.busy }
        try Task.checkCancellation()
        changing = true
        defer { changing = false }
        switch method {
        case 2, 3:
            guard status.login != .unavailable else { throw Failure.unavailable }
            if (method == 2) != (status.login != .off) { try await provider.setLogin(method == 2) }
        case 4:
            guard status.can_choose else { throw Failure.notAllowed }
            if !status.selected { try await provider.makeDefault(for: scheme) }
        case 5: provider.manageLoginItems()
        default: throw Failure.unsupported
        }
        return try encoded(provider.status(for: scheme))
    }
}
#endif

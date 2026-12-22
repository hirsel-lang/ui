#if HIRSEL_RESOLVER
import AppKit
import dnssd

// Only expose the structured routing fields of a bounded set of MX/SRV
// answers. Query names are absolute. macOS chooses the resolver, including
// the right resolver for a split-DNS network.
struct ServiceRecord: Codable, Equatable, Sendable {
    let target: String
    let priority: UInt16
    let weight: UInt16
    let port: UInt16

    static func domain(_ value: String) -> Bool {
        guard value.utf8.count <= 253, value.contains(".") else { return false }
        let labels = value.split(separator: ".", omittingEmptySubsequences: false)
        guard labels.last?.utf8.contains(where: letter) == true else { return false }
        return labels.allSatisfy { !($0.isEmpty || $0.utf8.count > 63 || $0.first == "-" || $0.last == "-") &&
            $0.utf8.allSatisfy { letter($0) || (48...57).contains($0) || $0 == 45 } }
    }

    private static func letter(_ c: UInt8) -> Bool { (65...90).contains(c) || (97...122).contains(c) }

    static func label(_ name: String) -> Bool {
        let parts = name.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 2, parts[1] == "_tcp" || parts[1] == "_udp", parts[0].first == "_" else { return false }
        let service = parts[0].dropFirst()
        return (1...15).contains(service.utf8.count) && service.first != "-" && service.last != "-" &&
            service.utf8.allSatisfy { (97...122).contains($0) || (48...57).contains($0) || $0 == 45 }
    }

    // DNSServiceQueryRecord supplies canonical RDATA, without packet
    // compression. Reject compressed names, root-only targets and junk.
    static func parse(_ data: Data, mx: Bool) -> Self? {
        let prefix = mx ? 2 : 6
        guard data.count > prefix, data.count <= prefix + 255 else { return nil }
        let bytes = [UInt8](data)
        func word(_ i: Int) -> UInt16 { UInt16(bytes[i]) << 8 | UInt16(bytes[i + 1]) }
        var offset = prefix
        var labels = [String]()
        while offset < bytes.count {
            let count = Int(bytes[offset])
            offset += 1
            if count == 0 {
                let name = labels.joined(separator: ".").lowercased()
                guard offset == bytes.count, domain(name), mx || word(4) != 0 else { return nil }
                return Self(target: name, priority: word(0), weight: mx ? 0 : word(2), port: mx ? 0 : word(4))
            }
            guard count <= 63, count <= bytes.count - offset else { return nil }
            let label = bytes[offset..<(offset + count)]
            guard !label.contains(46), let text = String(bytes: label, encoding: .ascii) else { return nil }
            labels.append(text)
            offset += count
        }
        return nil
    }
}

@MainActor
protocol ServiceResolver {
    func records(_ owner: String, mx: Bool) async throws -> [ServiceRecord]
}

@MainActor
private final class RecordQuery {
    private var reference: DNSServiceRef?
    private var continuation: CheckedContinuation<[ServiceRecord], Error>?
    private var answers = [ServiceRecord]()
    private var timeout: Task<Void, Never>?
    private let mx: Bool

    init(mx: Bool) { self.mx = mx }

    func run(_ owner: String) async throws -> [ServiceRecord] {
        try await withTaskCancellationHandler {
            try Task.checkCancellation()
            return try await withCheckedThrowingContinuation { pending in
                continuation = pending
                let type = UInt16(mx ? kDNSServiceType_MX : kDNSServiceType_SRV)
                let flags = DNSServiceFlags(kDNSServiceFlagsReturnIntermediates)
                let rc = DNSServiceQueryRecord(&reference, flags, 0, owner, type, UInt16(kDNSServiceClass_IN),
                    { _, flags, _, error, _, type, _, count, pointer, _, context in
                        guard let context else { return }
                        let query = Unmanaged<RecordQuery>.fromOpaque(context).takeUnretainedValue()
                        let data = pointer.map { count <= 261 ? Data(bytes: $0, count: Int(count)) : Data() }
                        MainActor.assumeIsolated {
                            query.receive(flags, error, type, data)
                        }
                    }, Unmanaged.passUnretained(self).toOpaque())
                guard rc == kDNSServiceErr_NoError, let reference else {
                    self.reference = nil
                    finish(.unavailable)
                    return
                }
                guard DNSServiceSetDispatchQueue(reference, .main) == kDNSServiceErr_NoError else {
                    finish(.unavailable)
                    return
                }
                timeout = Task { [weak self] in
                    do { try await Task.sleep(nanoseconds: 1_900_000_000) } catch { return }
                    self?.finish(.failed)
                }
            }
        } onCancel: { Task { @MainActor in self.finish(.cancelled) } }
    }

    private func receive(_ flags: DNSServiceFlags, _ error: DNSServiceErrorType, _ type: UInt16, _ data: Data?) {
        guard error == kDNSServiceErr_NoError else {
            finish(error == kDNSServiceErr_NoSuchRecord || error == kDNSServiceErr_NoSuchName ? nil : .failed)
            return
        }
        guard type == UInt16(mx ? kDNSServiceType_MX : kDNSServiceType_SRV) else { return }
        if flags & DNSServiceFlags(kDNSServiceFlagsAdd) != 0, let data,
           let answer = ServiceRecord.parse(data, mx: mx), !answers.contains(answer) { answers.append(answer) }
        if answers.count >= 32 || flags & DNSServiceFlags(kDNSServiceFlagsMoreComing) == 0 { finish(nil) }
    }

    private func finish(_ failure: Failure?) {
        guard let continuation else { return }
        self.continuation = nil
        timeout?.cancel()
        timeout = nil
        if let reference { DNSServiceRefDeallocate(reference) }
        reference = nil
        if let failure { continuation.resume(throwing: failure) }
        else { continuation.resume(returning: answers) }
    }
}

@MainActor
private final class SystemResolver: ServiceResolver {
    // Hold each callback context through cancellation and deallocation
    // on the same dispatch queue that delivers its answers.
    private var pending: [UUID: RecordQuery] = [:]
    func records(_ owner: String, mx: Bool) async throws -> [ServiceRecord] {
        guard pending.count < 8 else { throw Failure.busy }
        let id = UUID()
        let query = RecordQuery(mx: mx)
        pending[id] = query
        defer { pending[id] = nil }
        return try await query.run(owner)
    }
}

@MainActor
@objc(happle_ResolverV1)
public final class ResolverService: Service {
    private let provider: any ServiceResolver
    override init() { provider = SystemResolver(); super.init() }
    init(provider: any ServiceResolver) { self.provider = provider; super.init() }

    override func perform(_ method: UInt32, data: Data, window: NSWindow) async throws -> Data {
        guard method == 1 || method == 2 else { throw Failure.unsupported }
        var input = Input(data)
        let domain = try input.string(limit: 253)
        let label = try input.string(limit: 21, empty: true)
        try input.end()
        let mx = method == 1
        guard ServiceRecord.domain(domain), mx ? label.isEmpty : ServiceRecord.label(label) else { throw Failure.invalid }
        let owner = mx ? domain : "\(label).\(domain)"
        guard owner.utf8.count <= 253 else { throw Failure.invalid }
        try Task.checkCancellation()
        return try encoded(await provider.records(owner.lowercased() + ".", mx: mx))
    }
}
#endif

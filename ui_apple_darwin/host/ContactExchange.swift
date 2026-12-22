#if HIRSEL_CONTACTS
import AppKit
import Contacts

// This service has its own foreign grant. Contact search and thumbnails
// do not need or acquire permission to enumerate or write cards.
struct ExchangeCard: Codable, Sendable {
    let identifier: String
    let name: String
    let email: String
    let phone: String
    let organization: String

    var valid: Bool {
        guard name != "" || email != "" || phone != "" else { return false }
        for (text, limit) in [(identifier, 256), (name, 512), (email, 320), (phone, 128), (organization, 512)] {
            if text.utf8.count > limit || text.utf8.contains(where: { $0 < 32 || $0 == 127 }) { return false }
        }
        return true
    }

    static func read(_ person: CNContact) -> ExchangeCard? {
        var name = [person.givenName, person.familyName].filter { !$0.isEmpty }.joined(separator: " ")
        if name.isEmpty { name = person.nickname.isEmpty ? person.organizationName : person.nickname }
        let card = ExchangeCard(identifier: person.identifier, name: name,
                                email: (person.emailAddresses.first?.value as String?) ?? "",
                                phone: person.phoneNumbers.first?.value.stringValue ?? "",
                                organization: person.organizationName)
        return card.valid && !card.identifier.isEmpty ? card : nil
    }

    static func input(_ data: Data) throws -> ExchangeCard {
        var input = Input(data)
        func text(_ limit: Int) throws -> String {
            try input.string(limit: limit, empty: true).trimmingCharacters(in: .whitespacesAndNewlines)
        }
        let card = try ExchangeCard(identifier: "", name: text(512), email: text(320),
                                    phone: text(128), organization: text(512))
        try input.end()
        let parts = card.email.split(separator: "@", omittingEmptySubsequences: false)
        let emailOK = parts.count == 2 && !parts.contains(where: { $0.isEmpty }) && !card.email.contains(where: { $0.isWhitespace })
        guard card.valid, card.email.isEmpty || emailOK,
              card.phone.isEmpty || !digits(card.phone).isEmpty else { throw Failure.invalid }
        return card
    }

    static func digits(_ value: String) -> String {
        let numbers = value.filter { $0 >= "0" && $0 <= "9" }
        return !numbers.isEmpty && value.hasPrefix("+") ? "+" + numbers : numbers
    }

    func hasEmail(_ person: CNContact) -> Bool {
        !email.isEmpty && person.emailAddresses.contains {
            ($0.value as String).caseInsensitiveCompare(email) == .orderedSame
        }
    }

    func hasPhone(_ person: CNContact) -> Bool {
        let value = Self.digits(phone)
        return !value.isEmpty && person.phoneNumbers.contains { Self.digits($0.value.stringValue) == value }
    }

    // Only fill missing information. Never replace a contact's other
    // addresses, contact labels or an existing spelling of a name.
    func fill(_ person: CNMutableContact) {
        if person.givenName.isEmpty && person.familyName.isEmpty {
            if let i = name.lastIndex(of: " ") {
                person.givenName = String(name[..<i])
                person.familyName = String(name[name.index(after: i)...])
            } else {
                person.givenName = name
            }
        }
        if person.organizationName.isEmpty { person.organizationName = organization }
        if !email.isEmpty && !hasEmail(person) {
            person.emailAddresses.append(CNLabeledValue(label: CNLabelOther, value: email as NSString))
        }
        if !phone.isEmpty && !hasPhone(person) {
            person.phoneNumbers.append(CNLabeledValue(label: CNLabelOther, value: CNPhoneNumber(stringValue: phone)))
        }
    }
}

struct ExchangePage: Codable, Sendable {
    let next: Int
    let cards: [ExchangeCard]
}

// A snapshot belongs to a single plugin on a single window. Discard it
// on completion, on a stale offset, or on any error or access change.
struct ExchangeQueue {
    private var cards: [ExchangeCard] = []
    private var cursor = 0

    mutating func load(_ records: [ExchangeCard]) throws {
        self = ExchangeQueue()
        guard records.count <= 10000 else { throw Failure.overflow }
        cards = records
    }

    mutating func page(_ offset: Int) throws -> ExchangePage {
        guard offset == cursor else {
            self = ExchangeQueue()
            throw Failure.invalid
        }
        let end = min(offset + 64, cards.count)
        let result = ExchangePage(next: end == cards.count ? 0 : end, cards: Array(cards[offset..<end]))
        cursor = end
        if result.next == 0 { self = ExchangeQueue() }
        return result
    }
}

private actor ExchangeBook {
    private var queue = ExchangeQueue()
    private var keys: [CNKeyDescriptor] {
        [CNContactIdentifierKey, CNContactGivenNameKey, CNContactFamilyNameKey, CNContactNicknameKey,
         CNContactOrganizationNameKey, CNContactEmailAddressesKey, CNContactPhoneNumbersKey] as [CNKeyDescriptor]
    }

    func page(_ offset: Int) throws -> ExchangePage {
        do {
            try Task.checkCancellation()
            try ContactsService.status().require(allowLimited: true)
            if offset == 0 {
                queue = ExchangeQueue()
                let request = CNContactFetchRequest(keysToFetch: keys)
                var cards: [ExchangeCard] = []
                try CNContactStore().enumerateContacts(with: request) { contact, stop in
                    if Task.isCancelled { stop.pointee = true; return }
                    if let card = ExchangeCard.read(contact) { cards.append(card) }
                    if cards.count > 10000 { stop.pointee = true }
                }
                try queue.load(cards)
            }
            try Task.checkCancellation()
            try ContactsService.status().require(allowLimited: true)
            return try queue.page(offset)
        } catch {
            queue = ExchangeQueue()
            throw error
        }
    }

    func save(_ card: ExchangeCard) throws -> Data {
        try Task.checkCancellation()
        try ContactsService.status().require(allowLimited: false)
        let store = CNContactStore()
        var existing: CNContact?
        func match(_ predicate: NSPredicate, _ verify: (CNContact) -> Bool) throws {
            let found = try store.unifiedContacts(matching: predicate, keysToFetch: keys)
            for person in found where verify(person) {
                if let first = existing, first.identifier != person.identifier { throw Failure.conflict }
                existing = person
            }
        }
        if !card.email.isEmpty {
            try match(CNContact.predicateForContacts(matchingEmailAddress: card.email), card.hasEmail)
        }
        if !card.phone.isEmpty {
            let number = CNPhoneNumber(stringValue: card.phone)
            try match(CNContact.predicateForContacts(matching: number), card.hasPhone)
        }
        let person: CNMutableContact
        if let existing {
            guard let copy = existing.mutableCopy() as? CNMutableContact else { throw Failure.failed }
            person = copy
        } else {
            person = CNMutableContact()
        }
        card.fill(person)
        let request = CNSaveRequest()
        if existing == nil { request.add(person, toContainerWithIdentifier: nil) } else { request.update(person) }
        try Task.checkCancellation()
        try ContactsService.status().require(allowLimited: false)
        try store.execute(request)
        return Data([existing == nil ? 1 : 2])
    }
}

@MainActor
@objc(happle_ContactExchangeV1)
public final class ContactExchangeService: Service {
    private let worker = ExchangeBook()

    override func perform(_ method: UInt32, data: Data, window: NSWindow) async throws -> Data {
        var input = Input(data)
        switch method {
        case 1:
            try input.end()
            if ContactsService.status() == .notDetermined {
                _ = try await CNContactStore().requestAccess(for: .contacts)
            }
            return ContactsService.status().data
        case 2:
            let offset = try input.count()
            try input.end()
            guard offset < 10000 else { throw Failure.invalid }
            return try encoded(await worker.page(offset))
        case 3:
            return try await worker.save(ExchangeCard.input(data))
        default: throw Failure.unsupported
        }
    }
}
#endif

import Foundation

// A linked service imports its class from this library, and the loader does
// not start an app that imports a missing one. So every service class is
// public, and installing one left out of this build reports false.
public class Unavailable: Service {
    override class var isAvailable: Bool { false }
}

#if !HIRSEL_CAMERA
@objc(happle_CameraV1)
public final class UnavailableCamera: Unavailable {}
#endif

#if !HIRSEL_MICROPHONE
@objc(happle_MicrophoneV1)
public final class UnavailableMicrophone: Unavailable {}
#endif

#if !HIRSEL_AUDIO
@objc(happle_AudioV1)
public final class UnavailableAudio: Unavailable {}
#endif

#if !HIRSEL_SCREEN
@objc(happle_ScreenCaptureV1)
public final class UnavailableScreenCapture: Unavailable {}
#endif

#if !HIRSEL_LOCATION
@objc(happle_LocationV1)
public final class UnavailableLocation: Unavailable {}
#endif

#if !HIRSEL_BLUETOOTH
@objc(happle_BluetoothV1)
public final class UnavailableBluetooth: Unavailable {}
#endif

#if !HIRSEL_CONTACTS
@objc(happle_ContactsV1)
public final class UnavailableContacts: Unavailable {}
@objc(happle_ContactExchangeV1)
public final class UnavailableContactExchange: Unavailable {}
#endif

#if !HIRSEL_CALENDAR
@objc(happle_CalendarV1)
public final class UnavailableCalendar: Unavailable {}
#endif

#if !HIRSEL_SPOTLIGHT
@objc(happle_SpotlightV1)
public final class UnavailableSpotlight: Unavailable {}
#endif

#if !HIRSEL_ICLOUD
@objc(happle_ICloudV1)
public final class UnavailableICloud: Unavailable {}
#endif

#if !HIRSEL_HOTKEYS
@objc(happle_HotKeysV1)
public final class UnavailableHotKeys: Unavailable {}
#endif

#if !HIRSEL_REGISTRATION
@objc(happle_RegistrationV1)
public final class UnavailableRegistration: Unavailable {}
#endif

#if !HIRSEL_RESOLVER
@objc(happle_ResolverV1)
public final class UnavailableResolver: Unavailable {}
#endif

#if !HIRSEL_GOOGLE
@objc(happle_GoogleV1)
public final class UnavailableGoogle: Unavailable {}
#endif

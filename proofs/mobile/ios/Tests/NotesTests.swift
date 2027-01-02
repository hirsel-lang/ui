import XCTest

@MainActor
final class NotesTests: XCTestCase {
    let app = XCUIApplication()

    func capture(_ name: String) {
        let image = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        image.name = name
        image.lifetime = .keepAlways
        add(image)
    }

    func testRowsAndSheet() {
        app.launch()
        let first = app.staticTexts["row-1"]
        XCTAssertTrue(first.waitForExistence(timeout: 8))
        XCTAssertEqual(app.staticTexts["row-2"].label, "Note 2")
        print("Notes rows", first.label, app.staticTexts["row-2"].label)
        capture("opening")
        app.scrollViews.firstMatch.swipeUp(velocity: .slow)
        app.scrollViews.firstMatch.swipeUp(velocity: .fast)
        app.scrollViews.firstMatch.swipeUp(velocity: .fast)
        capture("scroll")
        XCTAssertFalse(first.isHittable)
        app.scrollViews.firstMatch.swipeDown(velocity: .fast)
        app.scrollViews.firstMatch.swipeDown(velocity: .fast)
        app.scrollViews.firstMatch.swipeDown(velocity: .fast)
        XCTAssertTrue(first.isHittable)
        app.buttons["details"].tap()
        XCTAssertTrue(app.staticTexts["summary"].waitForExistence(timeout: 4))
        print("Notes details", app.staticTexts["summary"].label)
        capture("sheet")
    }

    func testVoiceOver() {
        app.launch()
        XCTAssertTrue(app.staticTexts["row-1"].waitForExistence(timeout: 8))
        let point = { (x: Double, y: Double) in
            self.app.coordinate(withNormalizedOffset: CGVector(dx: x, dy: y))
        }
        point(0.35, 0.275).tap()
        capture("first")
        point(0.35, 0.335).tap()
        capture("next")
        point(0.5, 0.913).tap()
        capture("button")
        point(0.50, 0.913).doubleTap()
        XCTAssertTrue(app.staticTexts["summary"].waitForExistence(timeout: 15))
        capture("activated")
    }

    func testEdit() {
        app.launch()
        let field = app.textFields["draft"]
        XCTAssertTrue(field.waitForExistence(timeout: 6))
        field.tap()
        app.keys["か"].tap()
        app.keys["な"].tap()
        capture("composition")
        app.coordinate(withNormalizedOffset: CGVector(dx: 0.9, dy: 0.835)).tap()
        if !app.keyboards.firstMatch.exists { field.tap() }
        field.typeText("🌱")
        let updated = app.staticTexts["row-1"]
        let value = field.value as? String
        XCTAssertTrue(value?.contains("かな") == true)
        XCTAssertTrue(value?.contains("🌱") == true)
        XCTAssertTrue(updated.wait(for: \.label, toEqual: value ?? "", timeout: 6))
        XCUIDevice.shared.orientation = .landscapeLeft
        XCTAssertEqual(field.value as? String, value)
        XCUIDevice.shared.orientation = .portrait
        XCUIDevice.shared.press(.home)
        app.activate()
        XCTAssertEqual(field.value as? String, value)
        capture("resumed")
        print("Notes editor after rotation and resume", value ?? "")
    }
}

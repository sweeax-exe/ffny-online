// The parts the setup's pages are drawn with: the colours, fonts, panels and buttons of setup/wizard.cpp (Windows) on
// AppKit, in the same 1100 x 680 units. Only what macOS 11 has.
import AppKit
import CoreText

let pageWidth: CGFloat = 1100
let pageHeight: CGFloat = 680

func rgb(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> NSColor {
    NSColor(srgbRed: r / 255, green: g / 255, blue: b / 255, alpha: a)
}
func cream(_ a: CGFloat) -> NSColor { rgb(242, 230, 200, a) }
func light(_ a: CGFloat) -> NSColor { rgb(255, 255, 255, a) }

enum Ink {
    static let white = rgb(255, 245, 230)
    static let red = rgb(200, 16, 46)
    static let gold = rgb(255, 205, 60)
    static let green = rgb(123, 224, 123)
    static let orange = rgb(255, 168, 26)
    static let ground = rgb(11, 7, 8)
    static let accent = rgb(232, 40, 70)
}

enum Face { case anton, body, mono }

struct Style {
    let face: Face
    let size: CGFloat
    let weight: NSFont.Weight
    let spacing: CGFloat        // of the size
    let line: CGFloat           // of the size; 0: the font's own

    init(_ face: Face, _ size: CGFloat, _ weight: NSFont.Weight = .regular, spacing: CGFloat = 0, line: CGFloat = 0) {
        self.face = face
        self.size = size
        self.weight = weight
        self.spacing = spacing
        self.line = line
    }

    var font: NSFont {
        switch face {
        case .anton:
            return NSFont(name: "Anton-Regular", size: size) ?? NSFont(name: "Impact", size: size) ?? NSFont.boldSystemFont(ofSize: size)
        case .body: return NSFont.systemFont(ofSize: size, weight: weight)
        case .mono: return NSFont.monospacedSystemFont(ofSize: size, weight: weight)
        }
    }
}

let headingStyle = Style(.anton, 40)
let introStyle = Style(.body, 16, line: 1.35)
let labelStyle = Style(.body, 13, .bold, spacing: 0.1)

/// Anton (SIL Open Font License, ffny-branding/fonts) comes with the app and is registered for this process only.
func registerFonts() {
    guard let url = Bundle.main.url(forResource: "Anton-Regular", withExtension: "ttf") else { return }
    CTFontManagerRegisterFontsForURL(url as CFURL, .process, nil)
}

enum Align { case left, center, right }
enum ButtonKind { case red, ghost, off }

/// What a click or a key does.
enum Action: Equatable {
    case choose, find, previousFound, nextFound, useFound, change, hd, shortcut, install
    case installTools, showApple, checkTools, byHand, copyCommand, softwareUpdate, openXcode, continueSetup
    case cancel, stop, keepGoing, details, retry, openLog, play, close, back
    case discord, guide, blockedHelp, privacy
}

struct Hit { let rect: NSRect; let action: Action; let label: String }

/// One signature only: NSPoint has several, and long lists of points then take the compiler minutes.
func point(_ x: CGFloat, _ y: CGFloat) -> NSPoint { NSPoint(x: x, y: y) }
func box(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat) -> NSRect { NSRect(x: x, y: y, width: w, height: h) }

/// The window's one view. Its pages are in Pages.swift.
final class SetupView: NSView {
    unowned let wizard: Wizard
    var hits: [Hit] = []
    var hover: Action?
    var focus: Action?
    var time: CGFloat = 0               // seconds; 0 in pictures
    var spins = false                   // the page shows something that turns

    init(wizard: Wizard) {
        self.wizard = wizard
        super.init(frame: box(0, 0, pageWidth, pageHeight))
        registerForDraggedTypes([.fileURL])
    }

    required init?(coder: NSCoder) { return nil }

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    // MARK: text

    private func attributed(_ string: String, _ style: Style, _ color: NSColor, _ align: Align, _ oneLine: Bool) -> NSAttributedString {
        let font = style.font
        let paragraph = NSMutableParagraphStyle()
        switch align {
        case .left: paragraph.alignment = .left
        case .center: paragraph.alignment = .center
        case .right: paragraph.alignment = .right
        }
        if oneLine { paragraph.lineBreakMode = .byTruncatingMiddle }
        var attributes: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: color, .paragraphStyle: paragraph]
        if style.line > 0 {
            let height = style.size * style.line
            paragraph.minimumLineHeight = height
            paragraph.maximumLineHeight = height
            let natural = font.ascender - font.descender
            attributes[.baselineOffset] = max(0, (height - natural) / 2)
        }
        if style.spacing != 0 { attributes[.kern] = style.spacing * style.size }
        return NSAttributedString(string: string, attributes: attributes)
    }

    func measure(_ string: String, _ style: Style, _ width: CGFloat = 4000) -> NSSize {
        let text = attributed(string, style, Ink.white, .left, false)
        let size = text.boundingRect(with: NSSize(width: width, height: 4000), options: [.usesLineFragmentOrigin, .usesFontLeading]).size
        return NSSize(width: ceil(size.width), height: ceil(size.height))
    }

    /// Draws and returns the height used.
    @discardableResult
    func text(_ string: String, _ style: Style, _ x: CGFloat, _ y: CGFloat, _ width: CGFloat, _ color: NSColor,
              _ align: Align = .left, oneLine: Bool = false) -> CGFloat {
        let height = measure(oneLine ? "X" : string, style, width).height
        attributed(string, style, color, align, oneLine).draw(with: box(x, y, width, height + 2), options: [.usesLineFragmentOrigin, .usesFontLeading])
        return height
    }

    // MARK: shapes

    func fill(_ rect: NSRect, _ radius: CGFloat, _ color: NSColor) {
        color.setFill()
        NSBezierPath(roundedRect: rect, xRadius: radius, yRadius: radius).fill()
    }

    func outline(_ rect: NSRect, _ radius: CGFloat, _ color: NSColor, _ width: CGFloat = 1, dash: [CGFloat] = []) {
        let path = NSBezierPath(roundedRect: rect.insetBy(dx: width / 2, dy: width / 2), xRadius: radius, yRadius: radius)
        path.lineWidth = width
        if !dash.isEmpty { path.setLineDash(dash, count: dash.count, phase: 0) }
        color.setStroke()
        path.stroke()
    }

    func disc(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat, _ color: NSColor) {
        color.setFill()
        NSBezierPath(ovalIn: box(x - r, y - r, 2 * r, 2 * r)).fill()
    }

    func ring(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat, _ color: NSColor, _ width: CGFloat) {
        let path = NSBezierPath(ovalIn: box(x - r, y - r, 2 * r, 2 * r))
        path.lineWidth = width
        color.setStroke()
        path.stroke()
    }

    func lines(_ points: [NSPoint], _ color: NSColor, _ width: CGFloat, closed: Bool = false) {
        guard let first = points.first else { return }
        let path = NSBezierPath()
        path.move(to: first)
        for point in points.dropFirst() { path.line(to: point) }
        if closed { path.close() }
        path.lineWidth = width
        path.lineCapStyle = .round
        path.lineJoinStyle = .round
        color.setStroke()
        path.stroke()
    }

    /// The Windows setup's shadow: rings around the shape, never under it.
    func softShadow(_ rect: NSRect, _ radius: CGFloat, _ blur: CGFloat, _ dy: CGFloat, _ color: NSColor) {
        let steps = 10
        for i in stride(from: steps, through: 1, by: -1) {
            let d = blur * CGFloat(i) / CGFloat(steps)
            let path = NSBezierPath(roundedRect: rect.insetBy(dx: -d, dy: -d).offsetBy(dx: 0, dy: dy), xRadius: radius + d, yRadius: radius + d)
            path.append(NSBezierPath(roundedRect: rect, xRadius: radius, yRadius: radius))
            path.windingRule = .evenOdd
            let k = 1 - CGFloat(i - 1) / CGFloat(steps)
            color.withAlphaComponent(color.alphaComponent * k * k * 0.32).setFill()
            path.fill()
        }
    }

    func panel(_ rect: NSRect) {
        softShadow(rect, 18, 50, 18, rgb(0, 0, 0, 0.55))
        fill(rect, 18, rgb(18, 12, 14, 0.62))
        NSGraphicsContext.saveGraphicsState()
        box(rect.minX, rect.minY, rect.width, 11).clip()
        outline(rect, 18, light(0.08))
        NSGraphicsContext.restoreGraphicsState()
    }

    func glow(_ x: CGFloat, _ y: CGFloat, _ rx: CGFloat, _ ry: CGFloat, _ color: NSColor, _ middle: CGFloat) {
        guard let gradient = NSGradient(colors: [color, color.withAlphaComponent(0), color.withAlphaComponent(0)],
                                        atLocations: [0, middle, 1], colorSpace: .sRGB) else { return }
        NSGraphicsContext.saveGraphicsState()
        let ellipse = NSAffineTransform()
        ellipse.translateX(by: x, yBy: y)
        ellipse.scaleX(by: rx, yBy: ry)
        ellipse.concat()
        gradient.draw(fromCenter: .zero, radius: 0, toCenter: .zero, radius: 1, options: [])
        NSGraphicsContext.restoreGraphicsState()
    }

    func background(centred: Bool) {
        Ink.ground.setFill()
        box(0, 0, pageWidth, pageHeight).fill()
        if centred { glow(pageWidth * 0.5, pageHeight * 0.45, pageWidth * 0.55, pageHeight * 0.65, rgb(200, 16, 46, 0.42), 0.7) }
        else { glow(pageWidth * 0.85, pageHeight * 0.3, pageWidth * 0.6, pageHeight * 0.7, rgb(200, 16, 46, 0.38), 0.7) }
        let embers: [[CGFloat]] = centred
            ? [[300, 150, 4, 1], [780, 200, 5, 0.8], [860, 430, 3, 0.6], [220, 470, 4, 0.6], [640, 110, 3, 0.7], [520, 330, 3, 0.4], [930, 290, 3, 0.5]]
            : [[880, 120, 4, 1], [960, 260, 3, 0.7], [1010, 90, 5, 0.8], [820, 420, 3, 0.6], [1050, 360, 4, 0.5], [760, 210, 3, 0.45], [1075, 180, 3, 0.55]]
        for ember in embers {
            let r = ember[2] / 2, x = ember[0] + r, y = ember[1] + r
            glow(x, y, r + 9, r + 9, rgb(255, 120, 40, 0.7 * ember[3]), 0.95)
            disc(x, y, r, rgb(255, 138, 60, ember[3]))
        }
    }

    // MARK: icons, each in a 24 x 24 box scaled to `s`

    func check(_ x: CGFloat, _ y: CGFloat, _ s: CGFloat, _ color: NSColor, _ width: CGFloat) {
        let k = s / 24
        lines([point(x + 5 * k, y + 12.5 * k), point(x + 9.5 * k, y + 17 * k), point(x + 19 * k, y + 7.5 * k)], color, width * k)
    }

    func warning(_ x: CGFloat, _ y: CGFloat, _ s: CGFloat, _ color: NSColor) {
        let k = s / 24
        lines([point(x + 12 * k, y + 3.2 * k), point(x + 21.6 * k, y + 19.6 * k), point(x + 2.4 * k, y + 19.6 * k)], color, 2.2 * k, closed: true)
        lines([point(x + 12 * k, y + 9 * k), point(x + 12 * k, y + 13.5 * k)], color, 2.2 * k)
        disc(x + 12 * k, y + 16.6 * k, 1.3 * k, color)
    }

    func folder(_ x: CGFloat, _ y: CGFloat, _ s: CGFloat, _ color: NSColor) {
        let k = s / 24
        let outline: [[CGFloat]] = [[3, 7], [3.6, 5.6], [5, 5], [9, 5], [11, 7], [19, 7], [20.4, 7.6], [21, 9], [21, 17], [20.4, 18.4], [19, 19], [5, 19], [3.6, 18.4], [3, 17]]
        lines(outline.map { point(x + $0[0] * k, y + $0[1] * k) }, color, 1.8 * k, closed: true)
    }

    func spinner(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat, _ color: NSColor, _ width: CGFloat) {
        spins = true
        ring(x, y, r, color.withAlphaComponent(0.18), width)
        let start = time * 315
        let path = NSBezierPath()
        path.appendArc(withCenter: point(x, y), radius: r, startAngle: start, endAngle: start + 240, clockwise: false)
        path.lineWidth = width
        path.lineCapStyle = .round
        color.setStroke()
        path.stroke()
    }

    // MARK: controls

    private func ringed(_ rect: NSRect, _ radius: CGFloat, _ action: Action) {
        if focus == action { outline(rect.insetBy(dx: -4, dy: -4), radius + 4, Ink.gold, 1.5) }
    }

    func buttonWidth(_ label: String, _ size: CGFloat = 16, _ pad: CGFloat = 26, spacing: CGFloat = 0.06) -> CGFloat {
        measure(label, Style(.body, size, .bold, spacing: spacing)).width + 2 * pad
    }

    func button(_ action: Action, _ rect: NSRect, _ label: String, _ kind: ButtonKind, _ size: CGFloat = 16, spacing: CGFloat = 0.06) {
        let over = hover == action && kind != .off
        switch kind {
        case .red:
            softShadow(rect, 12, 24, 8, rgb(200, 16, 46, over ? 0.6 : 0.45))
            fill(rect, 12, over ? rgb(222, 28, 60) : Ink.red)
        case .ghost: fill(rect, 12, light(over ? 0.13 : 0.07))
        case .off: fill(rect, 12, light(0.05))
        }
        let style = Style(.body, size, .bold, spacing: spacing)
        let height = measure(label, style).height
        text(label, style, rect.minX, rect.midY - height / 2, rect.width,
             kind == .red ? Ink.white : kind == .ghost ? cream(1) : cream(0.35), .center)
        guard kind != .off else { return }
        hits.append(Hit(rect: rect, action: action, label: label))
        ringed(rect, 12, action)
    }

    func link(_ action: Action, _ label: String, _ x: CGFloat, _ y: CGFloat, _ size: CGFloat = 14, _ align: Align = .left) {
        let style = Style(.body, size)
        let m = measure(label, style)
        let left = align == .right ? x - m.width : x
        let color = hover == action ? rgb(255, 224, 138) : Ink.gold
        text(label, style, left, y, m.width + 4, color)
        color.setFill()
        box(left, y + m.height - 1, m.width, 1).fill()
        let rect = box(left, y - 4, m.width, m.height + 8)
        hits.append(Hit(rect: rect, action: action, label: label))
        ringed(rect, 4, action)
    }

    func toggle(_ action: Action, _ x: CGFloat, _ y: CGFloat, _ on: Bool, _ label: String) {
        let rect = box(x, y, 46, 26)
        fill(rect, 13, on ? Ink.red : light(hover == action ? 0.2 : 0.14))
        disc(on ? x + 33 : x + 13, y + 13, 10, on ? Ink.white : cream(0.75))
        hits.append(Hit(rect: rect.insetBy(dx: -4, dy: -4), action: action, label: label + (on ? ": on" : ": off")))
        ringed(rect, 13, action)
    }

    /// The red button at the bottom right.
    func nextButton(_ action: Action, _ label: String, _ on: Bool = true) {
        let width = buttonWidth(label, 18, 40)
        button(action, box(pageWidth - 40 - width, 594, width, 54), label, on ? .red : .off, 18)
    }

    func numberDot(_ x: CGFloat, _ y: CGFloat, _ n: Int) {
        disc(x, y, 15, Ink.red)
        let style = Style(.body, 15, .bold), label = String(n)
        text(label, style, x - 15, y - measure(label, style).height / 2, 30, Ink.white, .center)
    }

    func header(_ active: Int, pills: Bool = true) {
        let logo = Style(.anton, 34, spacing: 0.02), small = Style(.body, 15, .semibold, spacing: 0.18)
        let width = measure("FFNY ONLINE", logo).width
        text("FFNY ONLINE", logo, 40, 54 - logo.font.ascender, 400, Ink.white)
        text("MAC SETUP", small, 40 + width + 14, 54 - small.font.ascender, 300, Ink.red)
        guard pills else { return }
        let pill = Style(.body, 13, .bold, spacing: 0.08)
        var x = pageWidth - 40
        for (i, name) in ["YOUR GAME", "BUILD TOOLS", "INSTALL"].enumerated().reversed() {
            let done = i < active || (i == 1 && active != 1 && wizard.toolsStep == "ready")
            let label = (done ? "\u{2713} " : String(i + 1) + " ") + name
            let m = measure(label, pill)
            x -= m.width + 28
            fill(box(x, 26, m.width + 28, 32), 16, i == active ? Ink.red : done ? rgb(110, 210, 110, 0.16) : light(0.06))
            text(label, pill, x, 42 - m.height / 2, m.width + 28, i == active ? Ink.white : done ? Ink.green : cream(0.55), .center)
            x -= 10
        }
    }

    // MARK: drawing and input

    override func draw(_ dirtyRect: NSRect) {
        hits = []
        spins = false
        drawPage()
        if wizard.confirming { drawConfirm() }
    }

    private func target(_ event: NSEvent) -> Hit? {
        let point = convert(event.locationInWindow, from: nil)
        return hits.last { $0.rect.contains(point) }
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        for area in trackingAreas { removeTrackingArea(area) }
        addTrackingArea(NSTrackingArea(rect: bounds, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow], owner: self, userInfo: nil))
    }

    override func mouseMoved(with event: NSEvent) {
        let now = target(event)?.action
        if now != hover { hover = now; needsDisplay = true }
        (now == nil ? NSCursor.arrow : NSCursor.pointingHand).set()
    }

    override func mouseExited(with event: NSEvent) {
        hover = nil
        needsDisplay = true
        NSCursor.arrow.set()
    }

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func mouseDown(with event: NSEvent) {
        focus = nil
        needsDisplay = true
    }

    override func mouseUp(with event: NSEvent) {
        if let pressed = target(event) { wizard.act(pressed.action) }
    }

    override func keyDown(with event: NSEvent) {
        switch event.keyCode {
        case 48:            // Tab
            let actions = hits.map { $0.action }
            guard !actions.isEmpty else { return }
            let back = event.modifierFlags.contains(.shift)
            if let current = focus, let index = actions.firstIndex(of: current) {
                focus = actions[(index + (back ? actions.count - 1 : 1)) % actions.count]
            } else { focus = back ? actions.last : actions.first }
            needsDisplay = true
        case 36, 76:        // Return, Enter
            if let action = focus ?? wizard.primary { wizard.act(action) }
        case 49:            // Space
            if let action = focus { wizard.act(action) }
        case 53: wizard.escape()
        default: super.keyDown(with: event)
        }
    }

    // MARK: dropping the game onto the window

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation { wizard.takesGame ? .copy : [] }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL]
        guard wizard.takesGame, let url = urls?.first else { return false }
        wizard.identify(url.path)
        return true
    }

    // MARK: VoiceOver

    override func isAccessibilityElement() -> Bool { false }

    override func accessibilityChildren() -> [Any]? {
        var children: [Any] = []
        for hit in hits { children.append(HitElement(hit: hit, view: self)) }
        for view in subviews { children.append(view) }
        return children
    }
}

/// A drawn button, for VoiceOver.
final class HitElement: NSAccessibilityElement {
    private let action: Action
    private weak var view: SetupView?

    init(hit: Hit, view: SetupView) {
        action = hit.action
        self.view = view
        super.init()
        setAccessibilityRole(.button)
        setAccessibilityLabel(hit.label)
        setAccessibilityParent(view)
        setAccessibilityFrameInParentSpace(hit.rect)
    }

    override func accessibilityPerformPress() -> Bool {
        let view = self.view, action = self.action
        DispatchQueue.main.async { view?.wizard.act(action) }
        return true
    }
}

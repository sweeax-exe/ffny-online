// What the setup's window knows and does: the player's choices, the questions to the engine, the install.
import AppKit

/// A copy of the game, as the engine sees it (setup/engine.py game_verdict).
struct Game {
    let ok: Bool
    let path: String
    let name: String
    let headline: String
    let message: String
    let advice: String
    let size: Double

    init(_ answer: [String: Any]) {
        ok = answer["ok"] as? Bool ?? false
        path = answer["path"] as? String ?? ""
        name = answer["name"] as? String ?? URL(fileURLWithPath: path).lastPathComponent
        headline = answer["headline"] as? String ?? ""
        message = answer["message"] as? String ?? ""
        advice = answer["advice"] as? String ?? ""
        size = (answer["size"] as? NSNumber)?.doubleValue ?? 0
    }
}

/// The bar and the time left. The engine counts steps in two of its stages only; in the others the bar goes by time, at
/// the pace of the stages done so far, so it never stands still. Seconds are those of a reference computer.
struct Pace {
    struct Stage { let key: String; let seconds: Double; let from: Double; let to: Double }
    static let stages = [Stage(key: "source", seconds: 10, from: 0, to: 0), Stage(key: "extract", seconds: 10, from: 0, to: 0),
                         Stage(key: "toolchain", seconds: 5, from: 0, to: 0), Stage(key: "analysis", seconds: 97, from: 0, to: 0),
                         Stage(key: "lift", seconds: 61, from: 0, to: 0), Stage(key: "build", seconds: 300, from: 260, to: 950),
                         Stage(key: "hd", seconds: 250, from: 800, to: 960), Stage(key: "activate", seconds: 3, from: 0, to: 0)]
    var stage = ""
    var entered = 0.0, spent = 0.0, planned = 0.0
    var left = -1.0             // seconds; below 0: not known yet

    /// The bar in thousandths. `counted` is the engine's own number, `now` the seconds since the start.
    mutating func advance(_ key: String, _ counted: Double, _ now: Double, hd: Bool) -> Int {
        if key != stage {
            if let last = Pace.stages.first(where: { $0.key == stage }) { spent += now - entered; planned += last.seconds }
            stage = key
            entered = now
        }
        let pace = planned > 10 ? min(30, max(0.3, spent / planned)) : 1
        let passed = now - entered
        var all = 0.0, behind = 0.0, ahead = 0.0, here = 0.0, part = 0.0, rest = 0.0
        var found = false
        for step in Pace.stages where hd || step.key != "hd" {
            all += step.seconds
            if step.key != key {
                if found { ahead += step.seconds } else { behind += step.seconds }
                continue
            }
            found = true
            here = step.seconds
            let expected = here * pace
            if step.to > 0 {
                let to = hd && step.key == "build" ? 800 : step.to
                part = min(1, max(0, (counted - step.from) / (to - step.from)))
            }
            if part > 0.04 { rest = passed * (1 - part) / part }
            else {
                if step.to == 0 {
                    let share: Double = passed / expected
                    part = share < 1 ? 0.9 * share : 1 - 0.1 * exp(1 - share)
                }
                rest = max(expected - passed, expected * 0.1)
            }
        }
        guard found else { return 0 }
        left = planned > 100 ? rest + ahead * pace : -1
        return min(995, Int(1000 * (behind + part * here) / all))
    }

    var words: String {
        guard left >= 0, left < 3 * 3600 else { return "" }
        let minutes = Int(left / 60 + 0.7)
        return minutes < 1 ? "Less than a minute left" : minutes == 1 ? "About 1 minute left" : "About \(minutes) minutes left"
    }
}

final class Wizard: NSObject, NSApplicationDelegate, NSWindowDelegate {
    static let title = "FFNY Online Setup"
    static let launcher = "FFNY Online.app"         // setup/engine.py LAUNCHER_BUNDLE
    static let discord = "https://discord.gg/zCZKVDnKaP"
    static let discGuide = "https://github.com/sweeax-exe/ffny-online/blob/main/docs/dump-your-disc.md"
    static let privacySettings = "x-apple.systempreferences:com.apple.preference.security?General"
    static let updateSettings = "x-apple.systempreferences:com.apple.preferences.softwareupdate"

    // What the pages show.
    var screen = Screen.game
    var returnTo = Screen.game
    var identifying = false, searching = false, searched = false, planning = true
    var game: Game?
    var chosenName = ""
    var found: [Game] = []
    var foundIndex = 0
    var folder = "", installDir = "", dataDir = ""
    var existing = false, planOK = false
    var startFolder: String?            // the installation the game asked to update
    var planProblem: (text: String, fix: String)?
    var planSpace: String?
    var hd = false, shortcut = true
    var toolsStep = "checking"                      // setup/engine.py mac_tools_step
    var byHand = false, copied = false
    var permille = 0
    var stageKey = "", statusText = "", timeLeft = ""
    var details = false, stopping = false, confirming = false
    var exitCode: Int32 = 0
    var failure = ""

    // Set by main.swift.
    var smoke = false
    var smokeResult: Int32 = 4
    var showToolsAnyway = false

    private lazy var session = Session()
    private var window: NSWindow!
    private var view: SetupView!
    private var logScroll: NSScrollView!
    private var logText: NSTextView!
    private var animation: Timer?
    private var toolsTimer: Timer?
    private var installTimer: Timer?
    private var process: Process?
    private var activity: NSObjectProtocol?
    private var pace = Pace()
    private var started = Date()
    private var ticks = 0, preparationTicks = 0
    private var running = false
    private var identifyToken = 0, planToken = 0
    private var toolsAsked = "none", toolsWindow = "none"
    private var toolsBusy = false, toolsPressed = false
    private var installAfterTools = false
    private var sentToTools = false                 // once per install, so it cannot go round in circles

    override init() {
        super.init()
        registerFonts()
        view = SetupView(wizard: self)
        window = NSWindow(contentRect: box(0, 0, pageWidth, pageHeight), styleMask: [.titled, .closable, .miniaturizable],
                          backing: .buffered, defer: false)
        window.title = Wizard.title
        window.delegate = self
        window.isReleasedWhenClosed = false
        window.titlebarAppearsTransparent = true
        window.appearance = NSAppearance(named: .darkAqua)
        window.backgroundColor = Ink.ground
        // A small screen shows the whole page, smaller.
        if let space = window.screen?.visibleFrame ?? NSScreen.main?.visibleFrame {
            let scale = min(1, space.width / pageWidth, (space.height - 32) / pageHeight)
            window.setContentSize(NSSize(width: pageWidth * scale, height: pageHeight * scale))
        }
        window.contentView = view
        view.setBoundsSize(NSSize(width: pageWidth, height: pageHeight))
        logScroll = NSTextView.scrollableTextView()
        logText = logScroll.documentView as? NSTextView
        logText.isEditable = false
        logText.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
        logText.textColor = cream(0.75)
        logText.backgroundColor = rgb(6, 4, 5)
        logScroll.isHidden = true
        view.addSubview(logScroll)
        window.center()
    }

    // MARK: the app

    func applicationDidFinishLaunching(_ notification: Notification) {
        let menu = NSMenu(), item = NSMenuItem(), sub = NSMenu()
        menu.addItem(item)
        sub.addItem(withTitle: "Quit " + Wizard.title, action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        item.submenu = sub
        NSApp.mainMenu = menu
        if smoke {
            let probe = home.appendingPathComponent("Library/Caches/DefJamSetup/probe")
            installDir = probe.path
            dataDir = probe.appendingPathComponent("data").path
            install(dump: "missing.iso")
            return
        }
        if NSEvent.modifierFlags.contains(.option) { showToolsAnyway = true }
        window.makeKeyAndOrderFront(nil)
        window.makeFirstResponder(view)
        NSApp.activate(ignoringOtherApps: true)
        animation = Timer.scheduledTimer(withTimeInterval: 1 / 20, repeats: true) { [weak self] _ in
            guard let self = self, self.view.spins else { return }
            self.view.time += 1 / 20
            self.view.needsDisplay = true
        }
        plan(startFolder)
        if showToolsAnyway {
            screen = .tools
            toolsStep = "missing"
        } else { checkTools() }
        refresh()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard running, !smoke else { return .terminateNow }
        confirming = true
        refresh()
        return .terminateCancel
    }

    func applicationWillTerminate(_ notification: Notification) {
        if !running { try? fs.removeItem(at: session.scratch) }
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        guard running else { return true }
        confirming = true
        refresh()
        return false
    }

    private func refresh() {
        logScroll.isHidden = !(details && !confirming && (screen == .installing || screen == .failed))
        logScroll.frame = screen == .failed ? box(80, 408, 940, 90) : box(80, 288, 940, 222)
        view.needsDisplay = true
    }

    private func go(_ next: Screen) {
        screen = next
        view.focus = nil
        view.hover = nil
        refresh()
    }

    // MARK: what the pages ask

    var takesGame: Bool { screen == .game && !identifying }
    var canInstall: Bool { planOK && !planning && !identifying && (game?.ok ?? existing) }
    var shownFolder: String {
        folder.isEmpty ? "Finding a good place\u{2026}" : (folder as NSString).abbreviatingWithTildeInPath
    }

    /// What Return does when no button has the focus.
    var primary: Action? {
        if confirming { return .keepGoing }
        switch screen {
        case .game: return canInstall ? .install : game?.ok == true ? nil : .choose
        case .tools: return ToolsText.steps[toolsStep]?.button.isEmpty == false ? ToolsText.steps[toolsStep]?.action : nil
        case .done: return .play
        case .failed: return .retry
        case .blockedHelp: return .privacy
        case .installing: return nil
        }
    }

    func escape() {
        if confirming { act(.keepGoing); return }
        switch screen {
        case .installing: act(.cancel)
        case .tools, .blockedHelp: act(.back)
        default: break
        }
    }

    func act(_ action: Action) {
        switch action {
        case .choose: chooseGame()
        case .find: findGames()
        case .previousFound: foundIndex = (foundIndex + found.count - 1) % max(1, found.count)
        case .nextFound: foundIndex = (foundIndex + 1) % max(1, found.count)
        case .useFound: if found.indices.contains(foundIndex) { identify(found[foundIndex].path) }
        case .change: chooseFolder()
        case .hd: hd.toggle(); plan(folder)
        case .shortcut: shortcut.toggle()
        case .install:
            guard canInstall else { return }
            if toolsStep == "ready" { install(dump: game?.path) } else {
                installAfterTools = true
                go(.tools)
                checkTools()
            }
        case .installTools: installTools()
        case .showApple:
            if let apple = appleInstaller() { apple.activate(options: [.activateIgnoringOtherApps]) } else { installTools() }
        case .checkTools: checkTools()
        case .byHand: byHand.toggle(); copied = false
        case .copyCommand:
            NSPasteboard.general.clearContents()
            copied = NSPasteboard.general.setString(toolsCommand, forType: .string)
        case .softwareUpdate: open(Wizard.updateSettings)
        case .openXcode:
            if let xcode = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.apple.dt.Xcode") {
                NSWorkspace.shared.openApplication(at: xcode, configuration: NSWorkspace.OpenConfiguration())
            }
        case .continueSetup: toolsReady()
        case .cancel: confirming = true
        case .stop: stop()
        case .keepGoing: confirming = false
        case .details: details.toggle(); showLog()
        case .retry: retry()
        case .openLog: NSWorkspace.shared.activateFileViewerSelecting([session.log])
        case .play: play()
        case .close: window.performClose(nil)
        case .back:
            installAfterTools = false
            go(screen == .blockedHelp ? returnTo : .game)
        case .discord: open(Wizard.discord)
        case .guide: open(Wizard.discGuide)
        case .blockedHelp: returnTo = screen; go(.blockedHelp)
        case .privacy: open(Wizard.privacySettings)
        }
        refresh()
    }

    private func open(_ address: String) {
        if let url = URL(string: address) { NSWorkspace.shared.open(url) }
    }

    /// Asks the engine in the background; nil when it could not answer.
    private func ask(_ arguments: [String], _ then: @escaping ([String: Any]?) -> Void) {
        let session = self.session
        DispatchQueue.global(qos: .userInitiated).async {
            let answer: [String: Any]?
            do { answer = try session.question(arguments) } catch {
                answer = nil
                let reason = (error as? SetupFailure)?.message ?? error.localizedDescription
                session.note("Setup question failed: " + reason)
                DispatchQueue.main.async { self.unprepared(reason) }
            }
            DispatchQueue.main.async { then(answer) }
        }
    }

    /// The payload itself is damaged, or there is no room to unpack it: nothing else can work.
    private func unprepared(_ reason: String) {
        guard !fs.fileExists(atPath: session.payload.appendingPathComponent("engine/engine.py").path), !running else { return }
        failure = reason
        exitCode = 4
        go(.failed)
    }

    // MARK: the game

    private func chooseGame() {
        let panel = NSOpenPanel()
        panel.message = "Choose your Def Jam: Fight for NY disc image (.iso), or the folder with the extracted game."
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        if panel.runModal() == .OK, let url = panel.url { identify(url.path) }
    }

    func identify(_ path: String) {
        identifyToken += 1
        let token = identifyToken
        identifying = true
        game = nil
        chosenName = URL(fileURLWithPath: path).lastPathComponent
        refresh()
        ask(["--identify", path]) { answer in
            guard token == self.identifyToken else { return }
            self.identifying = false
            if let answer = answer { self.game = Game(answer) }
            self.plan(self.folder.isEmpty ? nil : self.folder)
            self.refresh()
        }
    }

    private func findGames() {
        guard !searching else { return }
        searching = true
        ask(["--find-games"]) { answer in
            self.searching = false
            self.searched = true
            self.foundIndex = 0
            self.found = (answer?["games"] as? [[String: Any]] ?? []).map { Game($0) }
            self.refresh()
        }
    }

    // MARK: the folder

    private func chooseFolder() {
        let panel = NSOpenPanel()
        panel.message = "Choose where FFNY Online goes. It gets its own folder there."
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        if panel.runModal() == .OK, let url = panel.url { plan(url.path) }
    }

    private func plan(_ wanted: String?) {
        planToken += 1
        let token = planToken
        planning = true
        var arguments = ["--plan-folder"]
        if let wanted = wanted, !wanted.isEmpty { arguments += ["--folder", wanted] }
        if let game = game, game.ok { arguments += ["--dump", game.path] }
        if hd { arguments.append("--hd-textures") }
        ask(arguments) { answer in
            guard token == self.planToken else { return }
            self.planning = false
            self.planOK = answer?["ok"] as? Bool ?? false
            self.planProblem = nil
            self.planSpace = nil
            if let answer = answer, let error = answer["error"] as? String {
                self.planProblem = (text: error, fix: "Choose another folder.")
            } else if let answer = answer {
                self.folder = answer["folder"] as? String ?? ""
                self.installDir = answer["install_dir"] as? String ?? ""
                self.dataDir = answer["data_dir"] as? String ?? ""
                self.existing = answer["existing"] as? Bool ?? false
                for check in answer["checks"] as? [[String: Any]] ?? [] {
                    let ok = check["ok"] as? Bool ?? false, text = check["text"] as? String ?? ""
                    if !ok, self.planProblem == nil { self.planProblem = (text: text, fix: check["fix"] as? String ?? "") }
                    if ok, (check["id"] as? String) == "space" { self.planSpace = text }
                }
            }
            self.refresh()
        }
        refresh()
    }

    // MARK: Apple's build tools

    /// Apple's own installer window, when it is open.
    private func appleInstaller() -> NSRunningApplication? {
        NSWorkspace.shared.runningApplications.first { app in
            app.bundleURL?.lastPathComponent.hasPrefix("Install Command Line Developer Tools") ?? false
        }
    }

    private func installTools() { askTools("install") }
    private func checkTools() { askTools("check") }

    private func askTools(_ question: String) {
        guard !toolsBusy else {
            if question == "install" { toolsPressed = true }        // the check that runs finishes first
            return
        }
        toolsBusy = true
        if appleInstaller() != nil { toolsWindow = "open" } else if toolsWindow == "open" { toolsWindow = "closed" }
        if question == "install" { toolsWindow = "none" }
        ask(["--tools", question, "--tools-asked", toolsAsked, "--tools-window", toolsWindow]) { answer in
            self.toolsBusy = false
            if question == "install" { self.toolsAsked = answer?["asked"] as? String ?? "failed" }
            let before = self.toolsStep
            self.toolsStep = answer?["step"] as? String ?? "failed"
            if self.toolsStep == "ready" && before != "ready" && self.installAfterTools && self.screen == .tools {
                // A moment for the green tick, then on.
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.2) { if self.screen == .tools && self.installAfterTools { self.toolsReady() } }
                NSApp.activate(ignoringOtherApps: true)
            }
            if self.toolsPressed {
                self.toolsPressed = false
                if self.toolsStep != "ready" { self.installTools(); return }
            }
            self.watchTools()
            self.refresh()
        }
        refresh()
    }

    /// While Apple's installer is at it, looks every three seconds whether the tools have come.
    private func watchTools() {
        toolsTimer?.invalidate()
        toolsTimer = nil
        guard toolsAsked != "none", toolsStep != "ready" else { return }
        toolsTimer = Timer.scheduledTimer(withTimeInterval: 3, repeats: false) { [weak self] _ in self?.checkTools() }
    }

    private func toolsReady() {
        if installAfterTools && canInstall {
            installAfterTools = false
            install(dump: game?.path)
        } else { go(.game) }
    }

    // MARK: the install

    private func install(dump: String?) {
        guard !running else { return }
        running = true
        toolsTimer?.invalidate()
        permille = 0
        stageKey = ""
        statusText = "Preparing setup files\u{2026}"
        timeLeft = ""
        failure = ""
        exitCode = 0
        stopping = false
        confirming = false
        ticks = 0
        pace = Pace()
        started = Date()
        session.forgetAttempt()
        var arguments = ["--install-dir", installDir, "--data-dir", dataDir, "--status-file", session.status.path,
                         "--cancel-file", session.cancel.path, "--bundled-only"]
        // An update without a new copy of the game uses the files the installation already has.
        if let dump = dump { arguments += ["--dump", dump] } else { arguments += ["--operation", "update"] }
        if hd { arguments.append("--hd-textures") }
        if !shortcut { arguments.append("--no-desktop-shortcut") }
        activity = ProcessInfo.processInfo.beginActivity(options: [.userInitiated, .idleSystemSleepDisabled], reason: "Building FFNY Online")
        go(.installing)
        let timer = Timer(timeInterval: 0.4, repeats: true) { [weak self] _ in self?.tick() }
        RunLoop.main.add(timer, forMode: .common)
        installTimer = timer
        let session = self.session, command = arguments
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                try session.prepare()
                if fs.fileExists(atPath: session.cancel.path) {
                    session.note("Setup cancelled during preparation.")
                    throw SetupFailure(message: "Setup cancelled.", code: 6)
                }
                let process = session.engineProcess(command)
                process.terminationHandler = { ended in
                    let code = ended.terminationStatus
                    DispatchQueue.main.async { self.finish(code) }
                }
                try process.run()
                DispatchQueue.main.async { self.process = process; self.preparationTicks = self.ticks }
            } catch {
                let failure = error as? SetupFailure ?? SetupFailure(message: error.localizedDescription, code: 4)
                session.note("Setup stopped: " + failure.message)
                DispatchQueue.main.async { self.failure = failure.message; self.finish(failure.code) }
            }
        }
    }

    private func read(_ suffix: String) -> String {
        ((try? String(contentsOfFile: session.status.path + suffix, encoding: .utf8)) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func tick() {
        ticks += 1
        guard process != nil else { return }
        let status = read(""), stage = read(".stage").split(separator: " ")
        if !status.isEmpty { statusText = status }
        if stage.count > 2 { stageKey = String(stage[2]) }      // "<step> <steps> <key> <name>"
        if !stageKey.isEmpty {
            permille = max(permille, pace.advance(stageKey, Double(read(".progress")) ?? 0, Date().timeIntervalSince(started), hd: hd))
            timeLeft = Date().timeIntervalSince(started) > 20 ? pace.words : ""
        }
        if details && ticks % 3 == 0 { showLog() }
        refresh()
    }

    /// The end of the session's log, for "Show details".
    private func showLog() {
        guard details, let handle = try? FileHandle(forReadingFrom: session.log) else { return }
        let end = handle.seekToEndOfFile()
        handle.seek(toFileOffset: end > 40_000 ? end - 40_000 : 0)
        let data = handle.readDataToEndOfFile()
        handle.closeFile()
        logText.string = String(decoding: data, as: UTF8.self)
        logText.scrollToEndOfDocument(nil)
    }

    private func stop() {
        confirming = false
        guard running else { return }       // it may have finished while the question was open
        stopping = true
        fs.createFile(atPath: session.cancel.path, contents: Data("cancel".utf8))
    }

    private func finish(_ code: Int32) {
        installTimer?.invalidate()
        installTimer = nil
        process = nil
        running = false
        confirming = false
        stopping = false
        if let activity = activity { ProcessInfo.processInfo.endActivity(activity) }
        activity = nil
        if smoke {
            let log = (try? String(contentsOf: session.log, encoding: .utf8)) ?? ""
            smokeResult = code == 2 && preparationTicks >= 1 && log.contains("separate, non-nested") ? 0 : 4
            exit(smokeResult)       // terminate would answer 0 whatever came out
        }
        exitCode = code
        NSApp.requestUserAttention(.criticalRequest)
        if code == 0 {
            sentToTools = false
            permille = 1000
            go(.done)
            return
        }
        if code == 3 && !sentToTools {      // Apple's tools went missing or do not work: back to their step
            sentToTools = true
            installAfterTools = true
            toolsStep = "checking"
            go(.tools)
            checkTools()
            return
        }
        let status = read(""), prefix = "Setup stopped: "
        if failure.isEmpty { failure = status.hasPrefix(prefix) ? String(status.dropFirst(prefix.count)) : status }
        if failure.isEmpty { failure = "Setup stopped (exit \(code)). The log has the details." }
        showLog()
        go(.failed)
    }

    private func retry() {
        if installDir.isEmpty {     // the setup's own files could not be prepared: start over
            planning = true
            go(.game)
            plan(nil)
            checkTools()
        } else if game?.ok == true || existing { install(dump: game?.path) } else { go(.game) }
    }

    private func play() {
        let app = URL(fileURLWithPath: installDir).appendingPathComponent(Wizard.launcher)
        NSWorkspace.shared.openApplication(at: app, configuration: NSWorkspace.OpenConfiguration()) { _, error in
            DispatchQueue.main.async {
                if let error = error {
                    self.failure = "FFNY Online could not be started: " + error.localizedDescription
                    self.exitCode = 4
                    self.go(.failed)
                } else { NSApp.terminate(nil) }
            }
        }
    }

    // MARK: pictures and checks without a player (CI)

    static let samples = ["game", "game-searching", "game-found", "checking", "recognized", "wrong", "update", "folder-problem",
                          "tools-missing", "tools-waiting", "tools-closed", "tools-failed", "tools-broken", "tools-license", "tools-ready",
                          "tools-by-hand", "installing", "confirm", "done", "failed", "blocked-help"]

    private func sample(_ name: String) -> Bool {
        guard Wizard.samples.contains(name) else { return false }
        let copy: [String: Any] = ["ok": true, "path": "/Volumes/USB/game.iso", "name": "Def Jam - Fight for NY (USA).iso", "headline": "DEF JAM: FIGHT FOR NY",
                                   "message": "Xbox \u{00B7} USA \u{00B7} complete and undamaged", "size": 7_838_315_315]
        screen = .game
        identifying = name == "checking"
        searching = name == "game-searching"
        found = name == "game-found" ? [Game(copy)] : []
        foundIndex = 0
        chosenName = "Def Jam - Fight for NY (USA).iso"
        game = ["recognized", "folder-problem"].contains(name) ? Game(copy) : nil
        if name == "wrong" {
            game = Game(["ok": false, "headline": "THIS IS THE EUROPEAN (PAL) VERSION", "message": "FFNY Online needs the USA Xbox version.",
                         "advice": "Pick the USA Xbox version if you have it."])
        }
        planning = false
        existing = name == "update"
        folder = home.appendingPathComponent("Games/FFNY Online").path
        planOK = name != "folder-problem"
        planSpace = "Enough free space on this drive (412 GB free, needs about 25 GB)"
        planProblem = planOK ? nil : (text: "Not enough free space on your Mac (9 GB free, needs about 25 GB)", fix: "Free up space on your Mac, or choose a folder on another drive.")
        toolsStep = "ready"
        byHand = name == "tools-by-hand"
        confirming = name == "confirm"
        details = false
        if name.hasPrefix("tools-") {
            screen = .tools
            toolsStep = byHand ? "missing" : String(name.dropFirst("tools-".count))
        }
        if name == "installing" || name == "confirm" {
            screen = .installing
            permille = 430
            stageKey = "build"
            statusText = "Build in progress: 812 of 1764"
            timeLeft = "About 12 minutes left"
        }
        if name == "done" { screen = .done }
        if name == "failed" { screen = .failed; exitCode = 4; failure = "Not enough free space on the drive." }
        if name == "blocked-help" { screen = .blockedHelp }
        refresh()
        return true
    }

    private func picture() -> NSBitmapImageRep? {
        view.layoutSubtreeIfNeeded()
        guard let image = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { return nil }
        view.cacheDisplay(in: view.bounds, to: image)
        return image
    }

    /// --ui-snapshot STATE|all OUT: pictures of the pages, drawn without showing the window.
    func snapshot(_ name: String, to out: String) -> Int32 {
        if name == "all" { try? fs.createDirectory(atPath: out, withIntermediateDirectories: true) }
        let states = name == "all" ? Wizard.samples : [name]
        for state in states {
            guard sample(state) else { return 2 }
            let path = name == "all" ? out + "/" + state + ".png" : out
            guard let png = picture()?.representation(using: .png, properties: [:]),
                  (try? png.write(to: URL(fileURLWithPath: path))) != nil else { return 4 }
        }
        return 0
    }

    /// Hardware-free CI probe: every page draws, fits the window and has the buttons it should, without Python, a
    /// compiler or the payload.
    func uiSmoke() -> Int32 {
        var problems: [String] = []
        if window.title != Wizard.title { problems.append("title") }
        if NSFont(name: "Anton-Regular", size: 20) == nil { problems.append("Anton is not in the app") }
        if hd || !shortcut { problems.append("defaults") }
        let needed: [String: Action] = ["game": .choose, "game-found": .useFound, "recognized": .install, "wrong": .choose, "update": .install,
                                        "tools-missing": .installTools, "tools-waiting": .showApple, "tools-closed": .installTools,
                                        "tools-failed": .installTools, "tools-broken": .softwareUpdate, "tools-license": .openXcode,
                                        "tools-ready": .continueSetup, "tools-by-hand": .copyCommand, "installing": .cancel, "confirm": .keepGoing,
                                        "done": .play, "failed": .retry, "blocked-help": .privacy]
        for state in Wizard.samples {
            guard sample(state), picture() != nil else { problems.append(state + " does not draw"); continue }
            if let action = needed[state], !view.hits.contains(where: { $0.action == action }) { problems.append(state + " misses its button") }
            if view.hits.contains(where: { !view.bounds.contains($0.rect) }) { problems.append(state + " has a button outside the window") }
            if state == "folder-problem", view.hits.contains(where: { $0.action == .install }) { problems.append("installs into a bad folder") }
        }
        var clock = Pace(), last = 0
        let run: [(Double, String)] = [(0, "source"), (10, "extract"), (20, "toolchain"), (25, "analysis"), (120, "lift"), (180, "build"), (500, "activate")]
        for (second, key) in run {
            let now = clock.advance(key, key == "build" ? 300 : 0, second, hd: false)
            if now < last || now > 995 { problems.append("the bar goes back at " + key) }
            last = now
        }
        if clock.words.isEmpty { problems.append("no time left") }
        for problem in problems { FileHandle.standardError.write(Data(("ui-smoke: " + problem + "\n").utf8)) }
        return problems.isEmpty ? 0 : 4
    }
}

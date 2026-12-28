// The setup's pages: the same words, colours and places as the Windows and Linux setups, and one page of its own for
// Apple's build tools. Each draws from the wizard's state and lists what can be clicked (hits).
import AppKit

enum Screen { case game, tools, installing, done, failed, blockedHelp }

/// Apple's tools, step by step (setup/engine.py mac_tools_step): the headline, what to do, and the button.
struct ToolsText {
    let headline: String
    let message: String
    let button: String
    let action: Action

    static let steps: [String: ToolsText] = [
        "checking": ToolsText(headline: "Checking your Mac\u{2026}", message: "This takes a few seconds.", button: "", action: .checkTools),
        "missing": ToolsText(headline: "The tools are not on this Mac yet",
                             message: "Press the red button. Apple's own window opens.",
                             button: "INSTALL APPLE TOOLS", action: .installTools),
        "waiting": ToolsText(headline: "Waiting for Apple's installer",
                             message: "Press Install and then Agree in Apple's window. Setup goes on by itself when it is done.",
                             button: "SHOW APPLE'S WINDOW", action: .showApple),
        "closed": ToolsText(headline: "Apple's window was closed",
                            message: "The tools are not there yet. Check your internet connection and press the button again.",
                            button: "TRY AGAIN", action: .installTools),
        "failed": ToolsText(headline: "Apple's installer did not open",
                            message: "Press the button again. If it still does not open, restart your Mac or do it by hand.",
                            button: "TRY AGAIN", action: .installTools),
        "broken": ToolsText(headline: "The tools are there, but they do not work",
                            message: "Open Software Update and install what Apple offers for the Command Line Tools.",
                            button: "OPEN SOFTWARE UPDATE", action: .softwareUpdate),
        "license": ToolsText(headline: "Xcode is waiting for you",
                             message: "Open Xcode once and press Agree. Then come back here.",
                             button: "OPEN XCODE", action: .openXcode),
        "ready": ToolsText(headline: "Apple's build tools are ready", message: "There is nothing left to do here.",
                           button: "CONTINUE", action: .continueSetup),
    ]
}

let toolsCommand = "xcode-select --install"

func sizeText(_ bytes: Double) -> String {
    let gb = bytes / 1_073_741_824
    return gb >= 10 ? String(format: "%.0f GB", gb) : gb >= 1 ? String(format: "%.1f GB", gb) : String(format: "%.0f MB", bytes / 1_048_576)
}

extension SetupView {
    func drawPage() {
        background(centred: wizard.screen == .done)
        switch wizard.screen {
        case .game: drawGame()
        case .tools: drawTools()
        case .installing: drawInstalling()
        case .done: drawDone()
        case .failed: drawFailed()
        case .blockedHelp: drawBlockedHelp()
        }
    }

    func backButton() { button(.back, box(40, 600, buttonWidth("BACK"), 48), "BACK", .ghost) }

    private func card(_ rect: NSRect, _ color: NSColor, _ fillAlpha: CGFloat, _ lineAlpha: CGFloat) {
        fill(rect, 16, color.withAlphaComponent(fillAlpha))
        outline(rect, 16, color.withAlphaComponent(lineAlpha))
    }

    // MARK: 1. your game, and where it goes

    private func drawGame() {
        header(0)
        panel(box(40, 104, 620, 476))
        let x: CGFloat = 76, w: CGFloat = 548
        var y: CGFloat = 128
        y += text("YOUR GAME", headingStyle, x, y, w, Ink.white) + 2
        if wizard.identifying || wizard.game != nil { drawChosen(x, y, w) } else { drawChoose(x, y, w) }
        drawPlace()
        link(.discord, "Need help? Ask in our Discord", 40, 614)
        link(.blockedHelp, "Did macOS block something?", 40 + measure("Need help? Ask in our Discord", Style(.body, 14)).width + 28, 614)
        let updates = wizard.existing && wizard.game == nil
        nextButton(.install, updates ? "UPDATE" : "INSTALL", wizard.canInstall)
    }

    private func drawChoose(_ x: CGFloat, _ top: CGFloat, _ w: CGFloat) {
        var y = top
        y += text(wizard.existing ? "FFNY Online is already on this Mac. Press Update, or choose your game file again."
                                  : "FFNY Online is built from your own copy of Def Jam: Fight for NY for the Xbox (USA).",
                  introStyle, x, y, w, cream(0.75)) + 16
        let zone = box(x, y, w, 146)
        fill(zone, 14, Ink.gold.withAlphaComponent(0.04))
        outline(zone, 14, Ink.gold.withAlphaComponent(0.45), 2, dash: [5, 5])
        ring(zone.midX, y + 36, 16, Ink.gold, 2.6)
        ring(zone.midX, y + 36, 4.5, Ink.gold, 2.6)
        text("Drag your game file (.iso) here", Style(.body, 18, .semibold), x, y + 62, w, Ink.white, .center)
        let width = buttonWidth("CHOOSE\u{2026}", 14)
        button(.choose, box(zone.midX - width / 2, y + 95, width, 38), "CHOOSE\u{2026}", .ghost, 14)
        y = zone.maxY + 18
        text("NOT SURE WHERE IT IS?", labelStyle, x, y, w, cream(0.6))
        if wizard.found.count > 1 {
            let counter = "\(wizard.foundIndex + 1) of \(wizard.found.count)", small = Style(.body, 13, .semibold)
            button(.nextFound, box(x + w - 30, y - 7, 30, 28), "\u{203A}", .ghost, 18, spacing: 0)
            button(.previousFound, box(x + w - 66, y - 7, 30, 28), "\u{2039}", .ghost, 18, spacing: 0)
            text(counter, small, x + w - 176, y - 1, 100, cream(0.6), .right)
        }
        y += 24
        let row = box(x, y, w, 64)
        fill(row, 12, light(0.06))
        let strong = Style(.body, 15, .semibold), small = Style(.body, 13)
        if wizard.searching {
            spinner(x + 30, row.midY, 9, Ink.gold, 2.5)
            text("Looking in Downloads and on your USB drives\u{2026}", strong, x + 52, y + 22, w - 70, cream(0.8), oneLine: true)
        } else if wizard.found.indices.contains(wizard.foundIndex) {
            let game = wizard.found[wizard.foundIndex]
            let label = game.ok ? "USE THIS" : "CHECK IT", bw = buttonWidth(label, 14)
            text(game.name, strong, x + 16, y + 12, w - 48 - bw, Ink.white, oneLine: true)
            text(game.ok ? sizeText(game.size) + " \u{00B7} USA Xbox version" : "This is not the USA Xbox version", small, x + 16, y + 35, w - 48 - bw,
                 game.ok ? cream(0.6) : Ink.orange, oneLine: true)
            button(.useFound, box(x + w - 16 - bw, y + 12, bw, 40), label, game.ok ? .red : .ghost, 14)
        } else {
            let bw = buttonWidth("LOOK FOR IT", 14)
            text(wizard.searched ? "No copy found there" : "Setup can look for it", strong, x + 16, y + 12, w - 48 - bw, Ink.white, oneLine: true)
            text("In Downloads and on your USB drives.", small, x + 16, y + 35, w - 48 - bw, cream(0.6), oneLine: true)
            if !wizard.searched { text("macOS may ask if setup may look there. Press Allow.", small, x, y + 74, w, cream(0.55)) }
            button(.find, box(x + w - 16 - bw, y + 12, bw, 40), "LOOK FOR IT", .ghost, 14)
        }
        let help = Style(.body, 13)
        text("No PlayStation 2, GameCube or European (PAL) version.", help, x, 551, 350, cream(0.55), oneLine: true)
        link(.guide, "Only have the disc?", x + w, 551, 13, .right)
    }

    private func drawChosen(_ x: CGFloat, _ top: CGFloat, _ w: CGFloat) {
        var y = top
        let checking = wizard.identifying, game = wizard.game
        let ok = !checking && game?.ok == true
        y += text(checking ? "Checking the file you chose\u{2026}" : ok ? "We checked the file. It's the right one." : "This one will not work.",
                  introStyle, x, y, w, cream(0.75)) + 18
        let color = checking ? Ink.gold : ok ? rgb(110, 210, 110) : Ink.orange
        let title = Style(.anton, 23), body = Style(.body, 15, line: 1.4), small = Style(.body, 13)
        let headline = checking ? "CHECKING YOUR GAME" : ok ? "DEF JAM: FIGHT FOR NY" : game?.headline ?? ""
        let message = checking ? "This takes a few seconds." : game?.message ?? ""
        let tx = x + 92, tw = w - 92 - 22
        let words = measure(headline, title, tw).height + measure(message, body, tw).height
        let height = words + 70
        card(box(x, y, w, height), color, 0.08, 0.35)
        disc(x + 52, y + 52, 28, color.withAlphaComponent(0.16))
        if checking { spinner(x + 52, y + 52, 13, Ink.gold, 3) }
        else if ok { check(x + 37, y + 37, 30, Ink.green, 2.4) }
        else { warning(x + 37, y + 36, 30, Ink.orange) }
        var ty = y + 18
        ty += text(headline, title, tx, ty, tw, Ink.white) + 4
        ty += text(message, body, tx, ty, tw, checking ? Ink.gold : ok ? Ink.green : cream(0.85)) + 6
        text(wizard.chosenName, small, tx, ty, tw, cream(0.6), oneLine: true)
        y += height + 18
        if checking { return }
        let note = ok ? "Setup reads this file once while installing. You can keep it where it is; it is never changed." : game?.advice ?? ""
        y += text(note, body, x, y, w, cream(0.75)) + 18
        button(.choose, box(x, y, buttonWidth("CHOOSE ANOTHER", 14), 42), "CHOOSE ANOTHER", ok ? .ghost : .red, 14)
    }

    private func drawPlace() {
        panel(box(692, 104, 368, 476))
        let x: CGFloat = 720, w: CGFloat = 312
        var y: CGFloat = 126
        y += text("SETUP DOES THE REST", Style(.anton, 22), x, y, w, Ink.white) + 8
        text("INSTALLS TO", labelStyle, x, y, w, cream(0.6))
        y += 22
        fill(box(x, y, w, 58), 12, light(0.06))
        folder(x + 12, y + 17, 24, Ink.gold)
        let bw = buttonWidth("CHANGE", 13, 14)
        text(wizard.shownFolder, Style(.body, 14, .semibold), x + 42, y + 20, w - 42 - bw - 16, Ink.white, oneLine: true)
        button(.change, box(x + w - bw - 10, y + 11, bw, 36), "CHANGE", wizard.planning ? .off : .ghost, 13)
        y += 70
        let small = Style(.body, 13, line: 1.35)
        if wizard.planning {
            spinner(x + 8, y + 9, 7, Ink.gold, 2.2)
            text("Checking this folder\u{2026}", small, x + 26, y, w - 26, cream(0.85))
            y += 40
        } else if let problem = wizard.planProblem {
            y += text(problem.text + ".", Style(.body, 13, .semibold, line: 1.35), x, y, w, Ink.orange) + 2
            y += text(problem.fix, small, x, y, w, cream(0.7)) + 12
        } else if let space = wizard.planSpace {
            check(x - 3, y - 1, 18, Ink.green, 3)
            y += text(space, small, x + 22, y, w - 22, cream(0.75)) + 14
        }
        let options: [(Action, Bool, String, String)] = [
            (.hd, wizard.hd, "HD textures", "Sharper fighters and venues. Takes longer and adds about 6 GB."),
            (.shortcut, wizard.shortcut, "Desktop shortcut", "Start FFNY Online from your desktop.")]
        for (action, on, title, help) in options {
            let strong = Style(.body, 15, .semibold), tw = w - 60
            let height = measure(title, strong, tw).height + 2 + measure(help, small, tw).height
            text(title, strong, x, y, tw, Ink.white)
            text(help, small, x, y + measure(title, strong, tw).height + 2, tw, cream(0.6))
            toggle(action, x + w - 46, y + height / 2 - 13, on, title)
            y += height + 14
        }
        let ready = wizard.toolsStep == "ready", asking = wizard.toolsStep == "checking"
        if ready { check(x - 3, 500, 18, Ink.green, 3) } else if asking { spinner(x + 7, 509, 6, Ink.gold, 2) } else { disc(x + 7, 509, 4, Ink.gold) }
        text(ready ? "Apple's build tools are ready" : asking ? "Looking for Apple's build tools\u{2026}" : "Setup installs what is missing with you",
             Style(.body, 13), x + 22, 501, w - 22, cream(0.75), oneLine: true)
        text("Online you meet other Mac players for now.", Style(.body, 13, line: 1.35), x, 528, w, cream(0.6))
    }

    // MARK: 2. Apple's build tools

    private func drawTools() {
        header(1)
        panel(box(40, 104, 620, 476))
        let x: CGFloat = 76, w: CGFloat = 548
        var y: CGFloat = 128
        y += text("APPLE'S BUILD TOOLS", headingStyle, x, y, w, Ink.white) + 2
        y += text("Your Mac needs Apple's free build tools once. They come from Apple, and you need no account.", introStyle, x, y, w, cream(0.75)) + 18
        let step = wizard.toolsStep, words = ToolsText.steps[step] ?? ToolsText.steps["missing"]!
        let ready = step == "ready", busy = step == "checking" || step == "waiting"
        let trouble = ["closed", "failed", "broken", "license"].contains(step)
        let color = ready ? rgb(110, 210, 110) : trouble ? Ink.orange : Ink.gold
        let body = Style(.body, 15, line: 1.4)
        let height = max(84, measure(words.message, body, w - 100).height + 60)
        card(box(x, y, w, height), color, 0.07, 0.35)
        if ready { check(x + 24, y + height / 2 - 16, 32, Ink.green, 2.6) }
        else if busy { spinner(x + 40, y + height / 2, 13, Ink.gold, 3) }
        else if trouble { warning(x + 25, y + height / 2 - 16, 30, Ink.orange) }
        else { lines([point(x + 40, y + height / 2 - 13), point(x + 40, y + height / 2 + 10)], Ink.gold, 3)
               lines([point(x + 31, y + height / 2 + 2), point(x + 40, y + height / 2 + 11), point(x + 49, y + height / 2 + 2)], Ink.gold, 3) }
        text(words.headline, Style(.body, 17, .semibold), x + 80, y + 16, w - 100, Ink.white)
        text(words.message, body, x + 80, y + 40, w - 100, cream(0.8))
        y += height + 22
        if wizard.byHand && !ready {
            text("DO IT BY HAND", labelStyle, x, y, w, cream(0.6))
            y += 24
            y += text("Open the app Terminal (press Command and Space, type Terminal, press Return). Paste this line and press Return:",
                      body, x, y, w, cream(0.8)) + 10
            fill(box(x, y, w, 52), 12, rgb(0, 0, 0, 0.4))
            text(toolsCommand, Style(.mono, 16), x + 18, y + 16, w - 160, Ink.gold)
            let label = wizard.copied ? "COPIED" : "COPY", bw = buttonWidth("COPIED", 13, 16)
            button(.copyCommand, box(x + w - bw - 8, y + 8, bw, 36), label, .ghost, 13)
        } else if !ready && step != "broken" && step != "license" {
            let todo = ["Press the red button below. Apple's window opens.",
                        "In Apple's window press Install, then Agree. The buttons are in your Mac's language.",
                        "Leave Apple's window open until it is done. Setup notices it and goes on by itself."]
            for (i, line) in todo.enumerated() {
                let h = measure(line, body, w - 46).height
                numberDot(x + 15, y + 15, i + 1)
                text(line, body, x + 46, h < 30 ? y + 15 - h / 2 : y - 3, w - 46, cream(0.88))
                y += max(30, h) + 14
            }
        }
        if !ready { link(.byHand, wizard.byHand ? "Hide this" : "Do it by hand", x, 548, 13) }

        panel(box(692, 104, 368, 476))
        let sx: CGFloat = 720, sw: CGFloat = 312
        var sy: CGFloat = 126
        sy += text("GOOD TO KNOW", Style(.anton, 22), sx, sy, sw, Ink.white) + 12
        let facts = [("What are they?", "Apple's own programs that build software. Setup builds your game with them, here on your Mac."),
                     ("How long does it take?", "Apple's window shows the time left. It depends on your internet connection."),
                     ("No Apple window?", "It can be behind this one or in the Dock. Press the red button again to bring it to the front."),
                     ("\"Not available\"?", "Then your Mac could not reach Apple. Check your internet connection and try again.")]
        for (title, help) in facts {
            sy += text(title, Style(.body, 15, .semibold), sx, sy, sw, Ink.white) + 2
            sy += text(help, Style(.body, 13, line: 1.4), sx, sy, sw, cream(0.7)) + 14
        }
        backButton()
        if step == "broken" || step == "license" || step == "closed" {
            let bw = buttonWidth("CHECK AGAIN"), next = buttonWidth(words.button, 18, 40)
            button(.checkTools, box(pageWidth - 56 - next - bw, 600, bw, 48), "CHECK AGAIN", .ghost)
        }
        if words.button.isEmpty { nextButton(.installTools, "INSTALL APPLE TOOLS", false) } else { nextButton(words.action, words.button) }
    }

    // MARK: 3. installing

    private func drawInstalling() {
        header(2)
        panel(box(40, 104, 1020, 476))
        let x: CGFloat = 80, w: CGFloat = 940
        let percent = "\(wizard.permille / 10)%", big = Style(.anton, 56)
        let pw = measure(percent, big).width
        text(wizard.existing ? "UPDATING YOUR GAME" : "BUILDING YOUR GAME", headingStyle, x, 124, w - pw - 20, Ink.white)
        text("This takes a while the first time. You can leave it running and use your Mac.", introStyle, x, 186, w - pw - 20, cream(0.75))
        text(percent, big, x + w - pw, 212 - big.font.ascender, pw + 4, Ink.gold)
        fill(box(x, 234, w, 14), 7, light(0.08))
        let bar = box(x, 234, max(14, w * CGFloat(wizard.permille) / 1000), 14)
        softShadow(bar, 7, 18, 0, rgb(200, 16, 46, 0.7))
        fill(bar, 7, Ink.red)
        text(wizard.statusText, Style(.body, 13), x, 260, w, cream(0.5), oneLine: true)
        if !wizard.details {
            var steps: [(String, Int, Int)] = [("Checking your game", 0, 0), ("Copying game files", 1, 1), ("Building the game (the longest part)", 2, 5)]
            if wizard.hd { steps.append(("Adding HD textures", 6, 6)) }
            steps.append(("Finishing up", 7, 7))
            let current = Pace.stages.firstIndex { $0.key == wizard.stageKey } ?? -1
            for (i, step) in steps.enumerated() {
                let sx = i < 3 ? x : x + 490, sy = 300 + CGFloat(i < 3 ? i : i - 3) * 36
                if current > step.2 {
                    check(sx - 2, sy - 1, 20, Ink.green, 3)
                    text(step.0, Style(.body, 16), sx + 26, sy, 420, cream(0.85))
                } else if current >= step.1 {
                    disc(sx + 7, sy + 9.5, 5, Ink.gold)
                    text(step.0, Style(.body, 16, .semibold), sx + 26, sy, 420, Ink.white)
                } else {
                    ring(sx + 7, sy + 9.5, 4.5, cream(0.45), 1.3)
                    text(step.0, Style(.body, 16), sx + 26, sy, 420, cream(0.45))
                }
            }
        }
        let left = wizard.stopping ? "Stopping\u{2026}" : wizard.timeLeft
        if !left.isEmpty { text(left, Style(.body, 17, .semibold), x, 522, 420, Ink.gold) }
        text("The Dock icon jumps when it's done.", Style(.body, 15), x, 548, 500, cream(0.65))
        link(.details, wizard.details ? "Hide details" : "Show details", x + w, 548, 14, .right)
        link(.discord, "Join our Discord while you wait", 40, 614)
        let cw = buttonWidth("CANCEL")
        button(.cancel, box(pageWidth - 40 - cw, 600, cw, 48), "CANCEL", wizard.stopping ? .off : .ghost)
    }

    private func drawDone() {
        header(3, pills: false)
        text(wizard.existing ? "\u{2713} UPDATED" : "\u{2713} INSTALLED", Style(.body, 15, .bold, spacing: 0.22), 0, 130, pageWidth, Ink.green, .center)
        let huge = Style(.anton, 84)
        text("READY TO FIGHT", huge, 0, 246 - huge.font.ascender, pageWidth, Ink.white, .center)
        text("Offline and online are ready. Online you meet other Mac players for now.", Style(.body, 17), 0, 278, pageWidth, cream(0.8), .center)
        let pw = buttonWidth("PLAY", 26, 70, spacing: 0.12)
        button(.play, box(pageWidth / 2 - pw / 2, 338, pw, 72), "PLAY", .red, 26, spacing: 0.12)
        let bar = box(250, 544, 600, 96)
        panel(bar)
        text(wizard.shortcut ? "Next time: FFNY Online on your desktop" : "Next time: search for FFNY Online", Style(.body, 15), bar.minX + 28, bar.minY + 27, 340, cream(0.85), oneLine: true)
        text("New version? The launcher tells you and opens its setup.", Style(.body, 13), bar.minX + 28, bar.minY + 51, 340, cream(0.55), oneLine: true)
        let jw = buttonWidth("JOIN THE DISCORD", 14)
        button(.discord, box(bar.maxX - 28 - jw, bar.minY + 26, jw, 44), "JOIN THE DISCORD", .ghost, 14)
    }

    private func drawFailed() {
        header(2)
        panel(box(40, 104, 1020, 476))
        let x: CGFloat = 80, w: CGFloat = 940, cancelled = wizard.exitCode == 6
        text("SETUP STOPPED", headingStyle, x, 124, w, Ink.white)
        let title = Style(.anton, 25), body = Style(.body, 16, line: 1.4), small = Style(.body, 13)
        let message = cancelled ? "Completed steps are kept. Try again to continue where it stopped." : wizard.failure
        let mh = min(92, measure(message, body, 800).height)
        card(box(x, 200, w, 104 + mh), Ink.orange, 0.08, 0.4)
        disc(x + 60, 258, 32, Ink.orange.withAlphaComponent(0.16))
        warning(x + 43, 240, 34, Ink.orange)
        text(cancelled ? "YOU STOPPED SETUP" : "SETUP COULDN'T FINISH", title, x + 116, 216, 800, Ink.white)
        NSGraphicsContext.saveGraphicsState()
        box(x + 116, 258, 800, mh).clip()
        text(message, body, x + 116, 258, 800, cream(0.85))
        NSGraphicsContext.restoreGraphicsState()
        text("The log file has the details.", small, x + 116, 268 + mh, 800, cream(0.55))
        if !wizard.details {
            text("WHAT YOU CAN DO", labelStyle, x, 410, w, cream(0.6))
            text(wizard.exitCode == 5 ? "\u{2022} Close the game and any other setup, then press Try again."
                                      : "\u{2022} Press Try again: setup continues where it stopped.", body, x, 434, w, cream(0.85))
            text("\u{2022} Still stuck? Ask in our Discord and attach the log file.", body, x, 460, w, cream(0.85))
        }
        var bx = x
        let buttons: [(Action, String, ButtonKind)] = [(.retry, "TRY AGAIN", .red), (.details, wizard.details ? "HIDE DETAILS" : "SHOW DETAILS", .ghost),
                                                       (.openLog, "SHOW LOG FILE", .ghost)]
        for (action, label, kind) in buttons {
            let bw = buttonWidth(label, 14)
            button(action, box(bx, 510, bw, 44), label, kind, 14)
            bx += bw + 12
        }
        link(.discord, "Need help? Ask in our Discord", 40, 614)
        link(.blockedHelp, "Did macOS block something?", 40 + measure("Need help? Ask in our Discord", Style(.body, 14)).width + 28, 614)
        let cw = buttonWidth("CLOSE")
        button(.close, box(pageWidth - 40 - cw, 600, cw, 48), "CLOSE", .ghost)
    }

    // MARK: Open Anyway

    private func drawBlockedHelp() {
        header(-1, pills: false)
        text("IF MACOS BLOCKS SOMETHING", headingStyle, 40, 84, 1020, Ink.white)
        text("FFNY Online is a free fan project without a paid Apple certificate, so macOS asks you once. You allow it like this:",
             introStyle, 40, 148, 1020, cream(0.75))
        let cards = [("CLOSE THE MESSAGE", "macOS says it could not check the app. Press Done, not Move to Trash."),
                     ("OPEN SETTINGS", "Open System Settings, then Privacy & Security. The button below takes you there."),
                     ("OPEN ANYWAY", "Scroll down to Security. Next to the name of the app press Open Anyway, and confirm with your password or Touch ID.")]
        for (i, item) in cards.enumerated() {
            let left = 40 + CGFloat(i) * 348
            panel(box(left, 204, 324, 260))
            numberDot(left + 36, 240, i + 1)
            text(item.0, Style(.anton, 24), left + 28, 268, 268, Ink.white)
            text(item.1, Style(.body, 16, line: 1.42), left + 28, 314, 268, cream(0.8))
        }
        text("You do this once for each app. After that it opens like any other.", Style(.body, 15), 40, 492, 1020, cream(0.65))
        backButton()
        nextButton(.privacy, "OPEN PRIVACY & SECURITY")
    }

    func drawConfirm() {
        hits = []       // only the question can be clicked
        fill(box(0, 0, pageWidth, pageHeight), 0, rgb(0, 0, 0, 0.55))
        let rect = box(pageWidth / 2 - 280, pageHeight / 2 - 120, 560, 240)
        softShadow(rect, 18, 50, 18, rgb(0, 0, 0, 0.6))
        fill(rect, 18, rgb(24, 16, 18, 0.97))
        text("STOP SETUP?", Style(.anton, 30), rect.minX + 36, rect.minY + 24, 488, Ink.white)
        text("Completed steps are kept. Run setup again to continue where it stopped.", introStyle, rect.minX + 36, rect.minY + 76, 488, cream(0.8))
        let sw = buttonWidth("STOP SETUP", 14), kw = buttonWidth("KEEP GOING", 14)
        button(.stop, box(rect.maxX - 36 - sw, rect.maxY - 80, sw, 44), "STOP SETUP", .ghost, 14)
        button(.keepGoing, box(rect.maxX - 48 - sw - kw, rect.maxY - 80, kw, 44), "KEEP GOING", .red, 14)
    }
}

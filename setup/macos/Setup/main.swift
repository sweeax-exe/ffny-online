// FFNY Online setup for the Mac (Apple Silicon): the window and the silent entry point.
//
// A thin shell around the same engine the Windows setup runs. Session.swift unpacks the SHA-256-checked payload this
// app carries and starts the bundled Python engine; Wizard.swift asks the player two things and shows the progress;
// Pages.swift draws the window with the parts in Canvas.swift.
import AppKit
import Foundation

let arguments = Array(CommandLine.arguments.dropFirst())
if arguments.contains("--help") {
    print(helpText())
    exit(0)
}
if arguments.contains("--silent") {
    exit(runSilent(arguments))
}
// The game's own update (src/hooks/updater.c) opens the new setup with the folder to update, as a user default: AppKit
// takes a plain path among the arguments for a document to open.
let windowModes = ["--ui-smoke", "--ui-preparation-smoke", "--ui-snapshot", "--show-tools", "-FFNYUpdateFolder"]
if let first = arguments.first, !first.hasPrefix("-psn"), !first.hasPrefix("-NS"), !windowModes.contains(first) {
    FileHandle.standardError.write(Data("Command-line installation requires --silent; use --help for options.\n".utf8))
    exit(2)
}
let application = NSApplication.shared
application.setActivationPolicy(.regular)
let wizard = Wizard()
if arguments.first == "--ui-smoke" { exit(wizard.uiSmoke()) }
if arguments.count == 3 && arguments[0] == "--ui-snapshot" { exit(wizard.snapshot(arguments[1], to: arguments[2])) }
if arguments.first == "--ui-preparation-smoke" { wizard.smoke = true }
// Apple's build tools are on most Macs that build things: this shows their step anyway, for a look at it. So does
// holding Option while the setup opens.
if arguments.first == "--show-tools" { wizard.showToolsAnyway = true }
wizard.startFolder = UserDefaults.standard.string(forKey: "FFNYUpdateFolder")
application.delegate = wizard
application.run()

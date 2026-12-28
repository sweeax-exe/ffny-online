// The setup's files, its payload and its engine: everything the window (Wizard.swift) and a silent run share.
//
// Verification, extraction, the build and the install all happen in setup/engine.py, which checks the payload's
// complete file inventory before running a stage. Nothing from the player's copy of the game leaves the Mac.
import CryptoKit
import Foundation

let fs = FileManager.default
let home = fs.homeDirectoryForCurrentUser

struct SetupFailure: Error { let message: String; let code: Int32 }

// MARK: - Session (scratch, status, cancel and log files)

final class Session {
    let id = UUID().uuidString
    let scratch: URL
    let payload: URL
    let status: URL
    let cancel: URL
    var log: URL
    private let lock = NSLock()
    private var prepared = false

    init(logOverride: String? = nil) {
        scratch = home.appendingPathComponent("Library/Caches/DefJamSetup/\(id)")
        payload = scratch.appendingPathComponent("payload")
        status = scratch.appendingPathComponent("status.txt")
        cancel = scratch.appendingPathComponent("cancel")
        log = home.appendingPathComponent("Library/Logs/DefJamSetup/\(id).log")
        if let override = logOverride { log = URL(fileURLWithPath: override) }
        try? fs.createDirectory(at: log.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? fs.createDirectory(at: scratch, withIntermediateDirectories: true)
        note("Preparing setup files. Diagnostics remain here even if validation fails.")
    }

    func note(_ message: String) {
        guard let data = (message + "\n").data(using: .utf8) else { return }
        if let handle = try? FileHandle(forWritingTo: log) {
            handle.seekToEndOfFile(); handle.write(data); try? handle.close()
        } else {
            try? data.write(to: log)
        }
    }

    /// Unpacks once, whoever asks first; the others wait for it.
    func prepare() throws {
        lock.lock()
        defer { lock.unlock() }
        if prepared { return }
        try unpack()
        prepared = true
    }

    /// One of the wizard's questions to the engine (--identify, --find-games, --plan-folder, --tools), answered as JSON.
    func question(_ arguments: [String]) throws -> [String: Any] {
        try prepare()
        let out = scratch.appendingPathComponent("answer-" + UUID().uuidString + ".json")
        defer { try? fs.removeItem(at: out) }
        let process = engineProcess(arguments + ["--out", out.path])
        let words = Pipe()
        process.standardOutput = FileHandle.nullDevice
        process.standardError = words
        try process.run()
        let said = words.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        if let text = String(data: said, encoding: .utf8), !text.isEmpty { note(text.trimmingCharacters(in: .newlines)) }
        guard let data = try? Data(contentsOf: out),
              let answer = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw SetupFailure(message: "The setup engine did not answer.", code: 4)
        }
        return answer
    }

    /// The engine's files of an earlier attempt, so that a new one starts clean.
    func forgetAttempt() {
        for suffix in ["", ".progress", ".stage"] { try? fs.removeItem(atPath: status.path + suffix) }
        try? fs.removeItem(at: cancel)
    }

    /// Verify the embedded payload against the digest compiled into this app, then unpack it.
    func unpack() throws {
        guard let archive = Bundle.main.url(forResource: "payload", withExtension: "zip") else {
            throw SetupFailure(message: "Installer payload missing", code: 4)
        }
        var hasher = SHA256()
        guard let stream = try? FileHandle(forReadingFrom: archive) else {
            throw SetupFailure(message: "Installer payload cannot be read", code: 4)
        }
        while let chunk = try? stream.read(upToCount: 1 << 20), !chunk.isEmpty { hasher.update(data: chunk) }
        try? stream.close()
        let actual = hasher.finalize().map { String(format: "%02x", $0) }.joined()
        guard actual == payloadSHA256 else {
            throw SetupFailure(message: "Installer payload verification failed. Download it again.", code: 4)
        }
        // A downloaded copy runs from a quarantined disk image, and plain ditto copies that
        // quarantine onto every unpacked file. Gatekeeper then refuses the bundled python3,
        // CMake, Ninja and libraries, which are signed ad hoc, not notarized (issue #59).
        // The player has already approved this app and the payload matches the digest
        // compiled into it, so the unpacked files are not quarantined again.
        guard tool("/usr/bin/ditto", ["-x", "-k", "--noqtn", archive.path, payload.path]) else {
            throw SetupFailure(message: "Cannot unpack setup payload. Check the free disk space.", code: 4)
        }
        guard tool("/usr/bin/xattr", ["-d", "-r", "com.apple.quarantine", payload.path]) else {
            throw SetupFailure(message: "Cannot clear the download quarantine from the setup payload.", code: 4)
        }
        note("Setup payload prepared.")
    }

    private func tool(_ path: String, _ arguments: [String]) -> Bool {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: path)
        process.arguments = arguments
        guard (try? process.run()) != nil else { return false }
        process.waitUntilExit()
        return process.terminationStatus == 0
    }

    func engineProcess(_ arguments: [String]) -> Process {
        let process = Process()
        process.executableURL = payload.appendingPathComponent("python/bin/python3")
        var all = ["-B", payload.appendingPathComponent("engine/engine.py").path, "--payload", payload.path] + arguments
        if !arguments.contains("--log") { all += ["--log", log.path] }
        process.arguments = all
        process.environment = ["HOME": home.path, "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
                               "TMPDIR": NSTemporaryDirectory(), "LANG": "en_US.UTF-8"]
        return process
    }
}

// MARK: - Silent mode

func helpText() -> String {
    "Silent setup:\n  DefJamSetup --silent --dump PATH --install-dir PATH --data-dir PATH "
    + "[--release TAG|latest] [--operation install|repair|update|downgrade|rebuild] [--bundled-only] [--no-shortcuts] [--no-desktop-shortcut] [--hd-textures] [--log PATH]\n"
    + "Remove the app (keeps your copy of the game, saves and settings):\n  DefJamSetup --silent --uninstall --install-dir PATH\n\n"
    + "Exit codes: 0 success, 2 invalid input, 3 prerequisites missing (Apple's Command Line Tools), 4 failure, "
    + "5 busy, 6 cancelled."
}

func runSilent(_ arguments: [String]) -> Int32 {
    var logOverride: String?
    if let index = arguments.firstIndex(of: "--log"), index + 1 < arguments.count { logOverride = arguments[index + 1] }
    let session = Session(logOverride: logOverride)
    do {
        try session.unpack()
        let process = session.engineProcess(arguments.filter { $0 != "--silent" })
        try process.run()
        process.waitUntilExit()
        let code = process.terminationStatus
        if code == 0 { try? fs.removeItem(at: session.scratch) }
        return code
    } catch let failure as SetupFailure {
        session.note("Setup stopped: " + failure.message)
        FileHandle.standardError.write(Data(("Setup stopped: " + failure.message + "\n").utf8))
        return failure.code
    } catch {
        session.note("Setup stopped: \(error.localizedDescription)")
        return 4
    }
}

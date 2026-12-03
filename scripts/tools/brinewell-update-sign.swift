#!/usr/bin/env swift
// Ed25519 key generation, signing, and verification helper for Brinewell update manifests.
//
// Usage:
//   brinewell-update-sign.swift keygen --out <private-key-path> [--force]
//   brinewell-update-sign.swift pubkey --key <private-key-path>
//   brinewell-update-sign.swift sign --key <private-key-path> --key-id <id> --payload <payload.json> --out <update.json>
//   brinewell-update-sign.swift verify --public-key <base64-pubkey> [--key-id <id>] --in <update.json>

import CryptoKit
import Darwin
import Foundation

struct Envelope: Codable {
    let schemaVersion: Int
    let keyID: String
    let payload: String
    let signature: String
}

func fail(_ message: String) -> Never {
    fputs("error: \(message)\n", stderr)
    exit(1)
}

func writePrivateKey(_ data: Data, to path: String, force: Bool) throws {
    let url = URL(fileURLWithPath: path)
    let parent = url.deletingLastPathComponent()
    try FileManager.default.createDirectory(at: parent, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
    if FileManager.default.fileExists(atPath: path) {
        if !force {
            fail("private key already exists at \(path); pass --force to overwrite")
        }
        try FileManager.default.removeItem(atPath: path)
    }
    let fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0o600)
    guard fd >= 0 else {
        fail("could not create key file at \(path): \(String(cString: strerror(errno)))")
    }
    let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
    try handle.write(contentsOf: data)
    try handle.close()
}

func loadPrivateKey(from path: String) throws -> Curve25519.Signing.PrivateKey {
    let text = try String(contentsOfFile: path, encoding: .utf8)
        .trimmingCharacters(in: .whitespacesAndNewlines)
    guard let raw = Data(base64Encoded: text) else {
        fail("invalid base64 private key in \(path)")
    }
    return try Curve25519.Signing.PrivateKey(rawRepresentation: raw)
}

func parseArgs(_ args: [String]) -> (command: String, options: [String: String], flags: Set<String>) {
    guard let command = args.first else {
        fail("usage: brinewell-update-sign.swift <keygen|pubkey|sign|verify> [options]")
    }
    var options: [String: String] = [:]
    var flags: Set<String> = []
    var i = 1
    while i < args.count {
        let arg = args[i]
        if arg == "--force" {
            flags.insert(arg)
            i += 1
        } else if arg.hasPrefix("--") {
            guard i + 1 < args.count else { fail("missing value for \(arg)") }
            options[arg] = args[i + 1]
            i += 2
        } else {
            fail("unexpected argument: \(arg)")
        }
    }
    return (command, options, flags)
}

do {
    let (command, options, flags) = parseArgs(Array(CommandLine.arguments.dropFirst()))
    switch command {
    case "keygen":
        guard let outPath = options["--out"] else { fail("keygen requires --out <path>") }
        let key = Curve25519.Signing.PrivateKey()
        let encoded = Data((key.rawRepresentation.base64EncodedString() + "\n").utf8)
        try writePrivateKey(encoded, to: outPath, force: flags.contains("--force"))
        print(key.publicKey.rawRepresentation.base64EncodedString())

    case "pubkey":
        guard let keyPath = options["--key"] else { fail("pubkey requires --key <path>") }
        let key = try loadPrivateKey(from: keyPath)
        print(key.publicKey.rawRepresentation.base64EncodedString())

    case "sign":
        guard let keyPath = options["--key"],
              let keyID = options["--key-id"], !keyID.isEmpty,
              let payloadPath = options["--payload"],
              let outPath = options["--out"] else {
            fail("sign requires --key, --key-id, --payload, and --out")
        }
        let key = try loadPrivateKey(from: keyPath)
        let payloadData = try Data(contentsOf: URL(fileURLWithPath: payloadPath))
        // Sanity check that payload is valid UTF-8 JSON object.
        guard let json = try? JSONSerialization.jsonObject(with: payloadData), json is [String: Any] else {
            fail("payload is not a valid JSON object: \(payloadPath)")
        }
        let signature = try key.signature(for: payloadData)
        let envelope = Envelope(
            schemaVersion: 1,
            keyID: keyID,
            payload: payloadData.base64EncodedString(),
            signature: signature.base64EncodedString()
        )
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        var output = try encoder.encode(envelope)
        output.append(0x0A)
        try output.write(to: URL(fileURLWithPath: outPath), options: .atomic)

    case "verify":
        guard let pubBase64 = options["--public-key"],
              let inPath = options["--in"] else {
            fail("verify requires --public-key and --in")
        }
        guard let pubData = Data(base64Encoded: pubBase64.trimmingCharacters(in: .whitespacesAndNewlines)) else {
            fail("invalid base64 public key")
        }
        let pubKey = try Curve25519.Signing.PublicKey(rawRepresentation: pubData)
        let data = try Data(contentsOf: URL(fileURLWithPath: inPath))
        let envelope = try JSONDecoder().decode(Envelope.self, from: data)
        guard envelope.schemaVersion == 1 else { fail("unsupported envelope schemaVersion \(envelope.schemaVersion)") }
        if let expectedKeyID = options["--key-id"], envelope.keyID != expectedKeyID {
            fail("keyID mismatch: got \(envelope.keyID), expected \(expectedKeyID)")
        }
        guard let payloadData = Data(base64Encoded: envelope.payload),
              let sigData = Data(base64Encoded: envelope.signature) else {
            fail("invalid base64 payload or signature")
        }
        guard pubKey.isValidSignature(sigData, for: payloadData) else {
            fail("Ed25519 signature verification failed")
        }
        print("OK keyID=\(envelope.keyID) payloadBytes=\(payloadData.count)")

    default:
        fail("unknown command: \(command)")
    }
} catch {
    fail(error.localizedDescription)
}

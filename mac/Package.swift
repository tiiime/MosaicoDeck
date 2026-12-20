// swift-tools-version:5.9
import PackageDescription

let package = Package(
    name: "MosaicoDeck",
    platforms: [.macOS(.v13)],
    products: [
        .executable(name: "MosaicoDeck", targets: ["MosaicoDeck"]),
    ],
    targets: [
        .executableTarget(
            name: "MosaicoDeck",
            path: "Sources/MosaicoDeck",
            linkerSettings: [
                .linkedFramework("AppKit"),
                .linkedFramework("SwiftUI"),
                .linkedFramework("Network"),
                .linkedFramework("CoreText"),
                .linkedFramework("CoreGraphics"),
                .linkedFramework("ImageIO"),
                .linkedFramework("CryptoKit"),
                .linkedFramework("ServiceManagement"),
                .linkedLibrary("sqlite3"),
            ]
        ),
    ]
)

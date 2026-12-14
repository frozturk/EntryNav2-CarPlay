// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "InstallerCore",
    platforms: [
        .iOS(.v17),
        .macOS(.v14)
    ],
    products: [
        .library(
            name: "InstallerCore",
            targets: ["InstallerCore"]
        )
    ],
    targets: [
        .target(
            name: "InstallerCore",
            path: "Sources/InstallerCore"
        ),
        .testTarget(
            name: "InstallerCoreTests",
            dependencies: ["InstallerCore"],
            path: "Tests/InstallerCoreTests"
        )
    ]
)

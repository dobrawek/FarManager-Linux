// swift-tools-version:6.2
import PackageDescription
let package = Package(
    name: "FarApp",
    platforms: [.macOS(.v13)],
    products: [.executable(name: "FarApp", targets: ["FarApp"])],
    dependencies: [.package(path: "../mac-build/vendor/SwiftTerm")],
    targets: [
        .target(name: "FarTouchBar"),
        .executableTarget(name: "FarApp", dependencies: ["FarTouchBar", .product(name: "SwiftTerm", package: "SwiftTerm")]),
        .testTarget(name: "FarTouchBarTests", dependencies: ["FarTouchBar"])
    ],
    swiftLanguageModes: [.v5]
)

// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "GivoiceNative",
    platforms: [.macOS(.v13)],
    products: [.executable(name: "Givoice", targets: ["Givoice"])],
    dependencies: [
        .package(path: "../shared/audio"),
        .package(url: "https://github.com/sparkle-project/Sparkle", exact: "2.10.0"),
    ],
    targets: [
        .executableTarget(
            name: "Givoice",
            dependencies: [.product(name: "Sparkle", package: "Sparkle"),
                           .product(name: "GivoiceAudio", package: "audio")],
            linkerSettings: [
                // 앱 번들의 Contents/Frameworks에 넣은 Sparkle.framework를 찾는다.
                .unsafeFlags(["-Xlinker", "-rpath", "-Xlinker", "@executable_path/../Frameworks"]),
                .linkedFramework("AppKit"),
                .linkedFramework("AVFoundation"),
                .linkedFramework("Speech"),
                .linkedFramework("ApplicationServices"),
                .linkedFramework("CoreGraphics"),
                .linkedFramework("QuartzCore"),
            ]
        ),
        .testTarget(name: "GivoiceTests", dependencies: ["Givoice"]),
    ]
)

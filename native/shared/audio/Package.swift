// swift-tools-version: 5.9
import PackageDescription
let package = Package(
    name: "GivoiceAudio",
    products: [.library(name: "GivoiceAudio", targets: ["GivoiceAudio"])],
    targets: [.target(name: "GivoiceAudio", path: ".",
        sources: ["audio_trim.c", "vendor/libfvad/src"], publicHeadersPath: "include",
        cSettings: [.headerSearchPath("vendor/libfvad/include")])],
    cLanguageStandard: .c11
)

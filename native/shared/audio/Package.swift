// swift-tools-version: 5.9
import PackageDescription
let package = Package(
    name: "GivoiceAudio",
    products: [.library(name: "GivoiceAudio", targets: ["GivoiceAudio"])],
    targets: [.target(name: "GivoiceAudio", path: ".",
        sources: ["audio_trim.c", "audio_upload.c", "vendor/libfvad/src",
                  "vendor/opus/src", "vendor/opus/celt", "vendor/opus/silk"], publicHeadersPath: "include",
        cSettings: [.define("HAVE_CONFIG_H"), .headerSearchPath("vendor/libfvad/include"),
                    .headerSearchPath("vendor/opus"), .headerSearchPath("vendor/opus/include"),
                    .headerSearchPath("vendor/opus/celt"), .headerSearchPath("vendor/opus/silk"),
                    .headerSearchPath("vendor/opus/silk/float")],
        linkerSettings: [.linkedLibrary("m")])],
    cLanguageStandard: .c11
)

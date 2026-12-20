import XCTest
@testable import Givoice

final class ModelCatalogTests: XCTestCase {
    func testPublicUploadModels() {
        let data = Data("""
        {
          "paths": {"/v1/speech-to-text":{"post":{"requestBody":{"content":{
            "multipart/form-data":{"schema":{"$ref":"#/components/schemas/Upload"}}
          }}}}},
          "components":{"schemas":{"Upload":{"properties":{"model_id":{
            "enum":["scribe_v4"],"examples":["scribe_v4","scribe_v5","scribe_v4_live","scribe_v4_realtime","eleven_v3"]
          }}}}}
        }
        """.utf8)
        XCTAssertEqual(ModelCatalog.parse(data: data, provider: .elevenLabs),
                       ["scribe_v1", "scribe_v2", "scribe_v2_medical", "scribe_v3", "scribe_v4", "scribe_v5"])
        XCTAssertNil(ModelCatalog.parse(data: Data("{}".utf8), provider: .elevenLabs))
    }
}

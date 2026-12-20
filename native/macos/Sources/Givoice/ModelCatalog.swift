import Foundation

enum TranscriptionProvider {
    case openAI
    case elevenLabs
    case groq

    init?(apiKey: String) {
        if apiKey.hasPrefix("sk-") { self = .openAI }
        else if apiKey.hasPrefix("sk_") { self = .elevenLabs }
        else if apiKey.hasPrefix("gsk_") { self = .groq }
        else { return nil }
    }
}

enum ModelCatalogError: LocalizedError {
    case invalidKey
    case noModels
    case invalidResponse
    case server(Int)

    var errorDescription: String? {
        switch self {
        case .invalidKey: return "OpenAI(sk-), ElevenLabs(sk_) 또는 Groq(gsk_) API 키를 입력해 주세요."
        case .noModels: return "사용 가능한 전사 모델이 없습니다."
        case .invalidResponse: return "모델 목록 응답을 읽을 수 없습니다."
        case .server(let status): return "모델 목록 요청에 실패했습니다 (HTTP \(status))."
        }
    }
}

enum ModelCatalog {
    static func fetch(apiKey: String, provider: TranscriptionProvider, completion: @escaping (Result<[String], Error>) -> Void) {
        guard TranscriptionProvider(apiKey: apiKey) == provider else {
            completion(.failure(ModelCatalogError.invalidKey))
            return
        }
        let endpoint: String
        switch provider {
        case .openAI: endpoint = "https://api.openai.com/v1/models"
        case .elevenLabs: endpoint = "https://api.elevenlabs.io/openapi.json"
        case .groq: endpoint = "https://api.groq.com/openai/v1/models"
        }
        var request = URLRequest(url: URL(string: endpoint)!)
        request.timeoutInterval = 10
        if provider == .openAI || provider == .groq {
            request.setValue("Bearer \(apiKey)", forHTTPHeaderField: "Authorization")
        } else {
            request.httpShouldHandleCookies = false
        }
        URLSession.shared.dataTask(with: request) { data, response, error in
            let result: Result<[String], Error>
            if let error {
                result = .failure(error)
            } else if let response = response as? HTTPURLResponse,
                      !(200...299).contains(response.statusCode) {
                result = .failure(ModelCatalogError.server(response.statusCode))
            } else if let data, let models = parse(data: data, provider: provider) {
                result = models.isEmpty ? .failure(ModelCatalogError.noModels) : .success(models)
            } else {
                result = .failure(ModelCatalogError.invalidResponse)
            }
            DispatchQueue.main.async { completion(result) }
        }.resume()
    }

    static let scribeModels = ["scribe_v3", "scribe_v2", "scribe_v2_medical", "scribe_v1"]

    private static func scribeCatalog(_ root: [String: Any]) -> [String]? {
        func lookup(_ path: [String]) -> [String: Any]? {
            var object = root
            for key in path {
                guard let next = object[key] as? [String: Any] else { return nil }
                object = next
            }
            return object
        }
        guard var schema = lookup(["paths", "/v1/speech-to-text", "post", "requestBody",
                                   "content", "multipart/form-data", "schema"]) else { return nil }
        let prefix = "#/components/schemas/"
        if let ref = schema["$ref"] as? String, ref.hasPrefix(prefix) {
            guard let upload = lookup(["components", "schemas", String(ref.dropFirst(prefix.count))])
                else { return nil }
            schema = upload
        }
        guard let properties = schema["properties"] as? [String: Any],
              let model = properties["model_id"] as? [String: Any] else { return nil }
        var ids = Set<String>()
        for field in ["enum", "examples"] {
            for case let id as String in (model[field] as? [Any] ?? []) {
                if id.range(of: "^scribe_[a-z0-9_]+$", options: .regularExpression) != nil,
                   !id.hasSuffix("_live"), !id.contains("realtime") {
                    ids.insert(id)
                }
            }
        }
        return ids.isEmpty ? nil : ids.union(scribeModels).sorted()
    }

    static func parse(data: Data, provider: TranscriptionProvider) -> [String]? {
        guard let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return nil }
        if provider == .elevenLabs { return scribeCatalog(root) }
        guard let objects = root["data"] as? [[String: Any]] else { return nil }
        return Array(Set(objects.compactMap { $0["id"] as? String }.filter { id in
            let supported = provider == .openAI
                ? id.contains("transcribe") || id == "whisper-1"
                : id.hasPrefix("whisper-")
            return supported && id.range(of: "-[0-9]{4}-[0-9]{2}-[0-9]{2}$",
                                         options: .regularExpression) == nil
        })).sorted()
    }
}

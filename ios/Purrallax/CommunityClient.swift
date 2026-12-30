import CryptoKit
import Foundation

struct CommunityWallpaper: Identifiable, Decodable {
    let id: String
    let title: String
    let author: String
    let kind: String
    let width: Int?
    let height: Int?
    let fps: Int?
    let aspect: String?
    let upvotes: Int?
    let media_filename: String
    let media_url: String?
    let media_sha256: String
    let depth_filename: String?
    let depth_url: String?
    let depth_sha256: String?
    let thumb_url: String?

    func isCompatible(width screenW: Double, height screenH: Double) -> Bool {
        guard let asp = aspect, asp != "square", screenW > 0, screenH > 0 else { return true }
        let dev = (screenW / screenH) >= 1.15 ? "landscape" : ((screenW / screenH) <= 0.87 ? "portrait" : "square")
        return dev == "square" || asp == dev
    }
}

struct CommunityListResponse: Decodable {
    let wallpapers: [CommunityWallpaper]
}

final class CommunityClient {
    var baseURL: String

    init(baseURL: String) {
        self.baseURL = baseURL.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    }

    private var isGitHubFeed: Bool {
        baseURL.hasSuffix(".json") || baseURL.contains("raw.githubusercontent.com")
    }

    func fetchList(query: String = "", kind: String = "all") async throws -> [CommunityWallpaper] {
        let url: URL
        if isGitHubFeed {
            url = URL(string: baseURL)!
        } else {
            var comps = URLComponents(string: "\(baseURL)/api/wallpapers")!
            comps.queryItems = [
                URLQueryItem(name: "q", value: query),
                URLQueryItem(name: "kind", value: kind),
            ]
            url = comps.url!
        }
        let (data, _) = try await URLSession.shared.data(from: url)
        let list = try JSONDecoder().decode(CommunityListResponse.self, from: data).wallpapers
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()
        return list.filter {
            (kind == "all" || $0.kind == kind)
                && (q.isEmpty || $0.title.lowercased().contains(q) || $0.author.lowercased().contains(q))
        }
    }

    func download(_ item: CommunityWallpaper, to directory: URL) async throws -> URL {
        let dl = item.media_url ?? "\(baseURL)/api/wallpapers/\(item.id)/media"
        let (data, _) = try await URLSession.shared.data(from: URL(string: dl)!)
        let digest = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        guard item.media_sha256.isEmpty || digest == item.media_sha256 else {
            throw NSError(domain: "Purrallax", code: 1, userInfo: [NSLocalizedDescriptionKey: "SHA-256 mismatch"])
        }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let dest = directory.appendingPathComponent(item.media_filename)
        try data.write(to: dest)
        return dest
    }
}

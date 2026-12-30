import SwiftUI

// Purrallax iOS app (Live Photo export for Lock/Home Screen wallpapers).
// Link against `blood build core_abi --target ios-arm64 --emit staticlib`.

@main
struct PurrallaxApp: App {
    var body: some Scene {
        WindowGroup {
            RootView()
                .preferredColorScheme(.dark)
        }
    }
}

struct RootView: View {
    private let communityURL = "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json"
    @AppStorage("pause_battery") private var pauseBattery = true
    @State private var communityItems: [CommunityWallpaper] = []
    @State private var upvotedIDs: Set<String> = Set(UserDefaults.standard.stringArray(forKey: "upvoted_ids") ?? [])
    @State private var statusText = ""

    var body: some View {
        // Single Settings tab — no redundant top-right gear icon
        TabView {
            libraryView
                .tabItem { Label("Library", systemImage: "photo.on.rectangle") }
            communityView
                .tabItem { Label("Community", systemImage: "globe") }
            settingsView
                .tabItem { Label("Settings", systemImage: "gearshape") }
        }
        .tint(Color(white: 0.96))
        .background(Color(red: 0.067, green: 0.067, blue: 0.075))
    }

    private var libraryView: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Purrallax").font(.title2.weight(.medium))
            Text("Download packs from Community or import photos to export as iOS Live Photos (0 MB background RAM).")
                .font(.footnote)
                .foregroundStyle(.secondary)
            Spacer()
        }
        .padding(20)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(Color(red: 0.067, green: 0.067, blue: 0.075))
    }

    private var communityView: some View {
        List {
            if !statusText.isEmpty {
                Text(statusText).font(.footnote).foregroundStyle(.secondary)
            }
            ForEach(communityItems.sorted { (($0.upvotes ?? 0) + (upvotedIDs.contains($0.id) ? 1 : 0)) > (($1.upvotes ?? 0) + (upvotedIDs.contains($1.id) ? 1 : 0)) }) { item in
                HStack {
                    VStack(alignment: .leading) {
                        Text(item.title)
                        Text("@\(item.author) · \(item.kind)").font(.caption).foregroundStyle(.secondary)
                    }
                    Spacer()
                    let votes = (item.upvotes ?? 0) + (upvotedIDs.contains(item.id) ? 1 : 0)
                    Button("▲ \(votes)") {
                        if upvotedIDs.contains(item.id) { upvotedIDs.remove(item.id) } else { upvotedIDs.insert(item.id) }
                        UserDefaults.standard.set(Array(upvotedIDs), forKey: "upvoted_ids")
                    }
                    .buttonStyle(.borderless)
                    Button("Download") {
                        Task {
                            let client = CommunityClient(baseURL: communityURL)
                            let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
                            do {
                                let saved = try await client.download(item, to: docs.appendingPathComponent("community"))
                                statusText = "Saved \(saved.lastPathComponent)"
                            } catch {
                                statusText = "Download failed: \(error.localizedDescription)"
                            }
                        }
                    }
                }
            }
        }
        .task {
            let client = CommunityClient(baseURL: communityURL)
            do {
                let bounds = UIScreen.main.bounds
                let all = try await client.fetchList()
                communityItems = all.filter { $0.isCompatible(width: bounds.width, height: bounds.height) }
                statusText = all.isEmpty
                    ? "No community wallpapers uploaded yet."
                    : (communityItems.isEmpty ? "No wallpapers compatible with this screen orientation yet." : "")
            } catch {
                statusText = "Server unreachable: \(error.localizedDescription)"
            }
        }
    }

    private var settingsView: some View {
        Form {
            Section("Playback") {
                Toggle("Pause on battery saver", isOn: $pauseBattery)
            }
        }
    }
}

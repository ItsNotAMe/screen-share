#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace screenshare::media {
struct AudioProcessIdentity {
    uint32_t id = 0, parent = 0;
    uint64_t created = 0;
};
// Only follow live, age-ordered parent links. A recycled parent PID must not
// attach an unrelated process to the selected application's capture scope.
inline std::vector<uint32_t> ApplicationAudioFamily(uint32_t root, std::span<const AudioProcessIdentity> processes) {
    const auto find = [&](uint32_t id) {
        return std::find_if(processes.begin(), processes.end(), [=](const auto& p) { return p.id == id; });
    };
    const auto owner = find(root);
    if (owner == processes.end() || !owner->created) return {};
    std::vector<uint32_t> family{root};
    for (size_t i = 0; i < family.size(); ++i) {
        const auto parent = find(family[i]);
        for (const auto& child : processes) {
            if (child.parent == parent->id && child.created >= parent->created &&
                std::find(family.begin(), family.end(), child.id) == family.end()) family.push_back(child.id);
        }
    }
    return family;
}
// Capture the smallest process subtree containing the app's render sessions.
// Windows can omit WebView2 audio when loopback targets its non-rendering host.
inline uint32_t ApplicationAudioTarget(uint32_t root, std::span<const AudioProcessIdentity> processes,
                                       std::span<const uint32_t> renderers, uint32_t excludePlayback = 0) {
    const auto family = ApplicationAudioFamily(root, processes);
    // A launcher (including Explorer) can own both the shared window and
    // ScreenShare as a descendant. Loopback includes the entire target tree.
    const auto excluded = excludePlayback && std::find(family.begin(), family.end(), excludePlayback) != family.end()
        ? ApplicationAudioFamily(excludePlayback, processes) : std::vector<uint32_t>{};
    std::vector<std::vector<uint32_t>> paths;
    for (const auto id : renderers) {
        if (std::find(excluded.begin(), excluded.end(), id) != excluded.end()) continue;
        if (std::find(family.begin(), family.end(), id) == family.end()) continue;
        auto& path = paths.emplace_back();
        auto current = id;
        while (true) {
            path.push_back(current);
            if (current == root) break;
            const auto process = std::find_if(processes.begin(), processes.end(), [=](const auto& p) { return p.id == current; });
            current = process->parent; // Membership above guarantees a path to root.
        }
    }
    // Never fall back to an ancestor which would pick up the call, even
    // before voice playback starts. A separate renderer branch is still safe.
    if (paths.empty()) return excluded.empty() ? root : 0;
    for (const auto candidate : paths.front()) {
        if (std::all_of(paths.begin(), paths.end(), [&](const auto& path) {
            return std::find(path.begin(), path.end(), candidate) != path.end();
        })) {
            if (!excluded.empty()) {
                const auto scope = ApplicationAudioFamily(candidate, processes);
                if (std::find(scope.begin(), scope.end(), excludePlayback) != scope.end()) return 0;
            }
            return candidate;
        }
    }
    return excluded.empty() ? root : 0;
}
}

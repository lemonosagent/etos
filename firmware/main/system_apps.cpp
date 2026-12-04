#include "system_apps.hpp"

extern "C" {
extern const char files_manifest[] asm("_binary_watch_files_manifest_start");
extern const char files_profile[] asm("_binary_watch_files_profile_start");
extern const char files_entry[] asm("_binary_watch_files_entry_start");
extern const char config_manifest[] asm("_binary_watch_config_manifest_start");
extern const char config_profile[] asm("_binary_watch_config_profile_start");
extern const char photos_manifest[] asm("_binary_watch_photos_manifest_start");
extern const char photos_profile[] asm("_binary_watch_photos_profile_start");
extern const char photos_entry[] asm("_binary_watch_photos_entry_start");
extern const char config_entry[] asm("_binary_watch_config_entry_start");
}

namespace watch::system_apps {
std::optional<std::string_view> resource(std::string_view path)
{
    if (!path.starts_with(root)) return {};
    path.remove_prefix(root.size());
    const auto slash = path.find('/');
    if (slash == path.npos) return {};
    const auto id = path.substr(0, slash);
    const auto file = path.substr(slash + 1);
    struct Package { std::string_view id; const char *manifest, *profile, *entry; };
    static constexpr Package packages[]{
        {bundled[0], files_manifest, files_profile, files_entry},
        {bundled[1], config_manifest, config_profile, config_entry},
        {bundled[2], photos_manifest, photos_profile, photos_entry},
    };
    for (const auto &package : packages) {
        if (package.id != id) continue;
        if (file == "manifest.json") return package.manifest;
        if (file == "res/profile.json") return package.profile;
        if (file == "app/app.lua") return package.entry;
    }
    return {};
}
}

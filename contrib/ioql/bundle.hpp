// SPDX-License-Identifier: MIT
// Linux frontend glue, compiled with ioql-headless 0.1.3. No game-loop hooks.
#pragma once

static void require_game(const Config& c) {
    auto check = [&](const fs::path& file, int mode) {
        if (!fs::is_regular_file(file) || access(file.c_str(), mode) != 0 ||
            fs::file_size(file) == 0)
            throw std::runtime_error("Missing or unusable game file: " + display_path(file.string()));
    };
    fs::path root(c.game);
    check(c.executable(), X_OK);
    for (const char* name : {"libSDL3.so.0", "baseq3/pak00.pk3", "baseq3/pak01.pk3", "baseq3/iobin.pk3"})
        check(root / name, R_OK);
    if (c.renderer == "vulkan") {
        check(root / "vulkanx86_64.so", R_OK);
    } else {
        check(root / "opengl1x86_64.so", R_OK);
        check(root / "opengl2x86_64.so", R_OK);
    }
}

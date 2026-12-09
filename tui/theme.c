#include "ui.h"
#include <errno.h>
#include <string.h>

/* Palette data: Copyright (c) 2025 opencode. MIT License.
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE. */

// OpenCode packages/tui/src/theme/assets at 2204311ec6e966db8d67988ab3638ad95a811a46.
// background, backgroundPanel, backgroundElement, border, textMuted, text, primary, diffAdded,
// diffRemoved.
const Theme themes[] = {
    {"Aura",
     {0x0f0f0f, 0x15141b, 0x15141b, 0x2d2d2d, 0x6d6d6d, 0xedecee, 0xa277ff, 0x61ffca, 0xff6767,
      0x6d6d6d, 0xf694ff, 0xa277ff, 0x61ffca, 0x9dff65, 0xa277ff, 0xa277ff, 0xf694ff, 0x61ffca,
      0xffca85}},
    {"Catppuccin",
     {0x1e1e2e, 0x181825, 0x11111b, 0x313244, 0x9399b2, 0xcdd6f4, 0x89b4fa, 0xa6e3a1, 0xf38ba8,
      0x9399b2, 0xcba6f7, 0x89b4fa, 0xa6e3a1, 0xfab387, 0xf9e2af, 0xcba6f7, 0x89b4fa, 0xa6e3a1,
      0xf9e2af}},
    {"Dracula",
     {0x282a36, 0x21222c, 0x44475a, 0x44475a, 0x6272a4, 0xf8f8f2, 0xbd93f9, 0x50fa7b, 0xff5555,
      0x6272a4, 0xff79c6, 0x50fa7b, 0xf1fa8c, 0xbd93f9, 0x8be9fd, 0xbd93f9, 0x8be9fd, 0x50fa7b,
      0xf1fa8c}},
    {"Nord",
     {0x2e3440, 0x3b4252, 0x434c5e, 0x434c5e, 0x8b95a7, 0xeceff4, 0x88c0d0, 0xa3be8c, 0xbf616a,
      0x8b95a7, 0x81a1c1, 0x88c0d0, 0xa3be8c, 0xb48ead, 0x8fbcbb, 0x88c0d0, 0x81a1c1, 0xa3be8c,
      0xd08770}},
    {"Gruvbox",
     {0x282828, 0x3c3836, 0x504945, 0x665c54, 0x928374, 0xebdbb2, 0x83a598, 0x98971a, 0xcc241d,
      0x928374, 0xfb4934, 0xb8bb26, 0xfabd2f, 0xd3869b, 0x8ec07c, 0x83a598, 0x8ec07c, 0xfabd2f,
      0xd3869b}},
    {"Tokyo Night",
     {0x1a1b26, 0x1e2030, 0x222436, 0x737aa2, 0x828bb8, 0xc8d3f5, 0x82aaff, 0x4fd6be, 0xc53b53,
      0x828bb8, 0xc099ff, 0x82aaff, 0xc3e88d, 0xff966c, 0xffc777, 0xc099ff, 0x82aaff, 0xc3e88d,
      0xffc777}},
    {"GitHub Light",
     {0xffffff, 0xf6f8fa, 0xf0f3f6, 0xd0d7de, 0x57606a, 0x24292f, 0x0969da, 0x1a7f37, 0xcf222e,
      0x57606a, 0xcf222e, 0x8250df, 0x0969da, 0x1b7c83, 0xbc4c00, 0x0969da, 0x0969da, 0xbf3989,
      0x9a6700}},
    {"Solarized",
     {0x002b36, 0x073642, 0x073642, 0x073642, 0x586e75, 0x839496, 0x268bd2, 0x859900, 0xdc322f,
      0x586e75, 0x859900, 0x268bd2, 0x2aa198, 0xd33682, 0xb58900, 0x268bd2, 0x2aa198, 0x859900,
      0xb58900}},
};
const int theme_count = G_N_ELEMENTS(themes);
int blend(int a, int b, double amount) {
    int result = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        int from = (a >> shift) & 255, to = (b >> shift) & 255;
        result |= (int)(from + (to - from) * amount) << shift;
    }
    return result;
}
static const char *theme_config_base(void) {
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    return (xdg && *xdg) ? xdg : g_get_user_config_dir();
}
int theme_load(void) {
    g_autofree char *file = g_build_filename(theme_config_base(), "colosseum", "theme", NULL);
    g_autofree char *name = NULL;
    if (g_file_get_contents(file, &name, NULL, NULL)) {
        g_strstrip(name);
        for (int i = 0; i < theme_count; i++) {
            if (!strcmp(name, themes[i].name)) {
                return i;
            }
        }
    }
    return 0;
}
bool theme_save(int index, GError **error) {
    g_autofree char *dir = g_build_filename(theme_config_base(), "colosseum", NULL);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        g_set_error_literal(error, G_FILE_ERROR, g_file_error_from_errno(errno), g_strerror(errno));
        return false;
    }
    g_autofree char *file = g_build_filename(dir, "theme", NULL);
    return g_file_set_contents_full(file, themes[index].name, -1, G_FILE_SET_CONTENTS_CONSISTENT,
                                    0600, error);
}

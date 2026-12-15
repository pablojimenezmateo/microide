The built-in colour themes. Each `.theme` file is compiled into the binary at
build time (`cmake/EmbedThemes.cmake`); the copies installed with the assets are
there to copy from.

A user theme is a `.theme` file in `$XDG_CONFIG_HOME/microide/themes/`
(`~/.config/microide/themes/`); one with a built-in's name replaces it. The
format is in `dev-docs/design/themes.md`.

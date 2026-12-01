# Not installed. Rebuild the committed Windows icon from the vector ship:
#   meson compile -C build make-icon
#   ./build/tools/make-icon data/windows/lunduke-space.ico
make_icon = executable(
  'make-icon',
  'make-icon.cpp',
  dependencies: [lunduke_space_core_dep],
)

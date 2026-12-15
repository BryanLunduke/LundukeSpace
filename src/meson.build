# Game rules and drawing, shared by the game and the tests.
lunduke_space_core = static_library(
  'lunduke-space-core',
  'game.cpp',
  'models.cpp',
  'hitshape.cpp',
  'stroke_font.cpp',
  'highscores.cpp',
  'synth.cpp',
  'sfx.cpp',
  'app.cpp',
  'draw.cpp',
  'crt.cpp',
  'input.cpp',
  dependencies: [cairo_dep, thread_dep],
)
lunduke_space_core_dep = declare_dependency(
  link_with: lunduke_space_core,
  include_directories: include_directories('.'),
  dependencies: [cairo_dep, thread_dep],
)

lunduke_space_src = ['main.cpp']
lunduke_space_link_args = []
lunduke_space_win_subsystem = 'console'
if host_machine.system() == 'windows'
  windows = import('windows')
  lunduke_space_src += windows.compile_resources(
    '../data/windows/lunduke-space.rc',
    depend_files: files('../data/windows/lunduke-space.ico', '../data/windows/lunduke-space.manifest'),
  )
  # The bundled MSYS2 DLLs come from a newer GCC than the cross compiler;
  # keep this exe's own C++ runtime static so the two never mix (as City 2).
  lunduke_space_link_args += ['-static-libgcc', '-static-libstdc++']
  lunduke_space_win_subsystem = 'windows'
endif

lunduke_space_exe = executable(
  'lunduke-space',
  lunduke_space_src,
  dependencies: [lunduke_space_core_dep, sdl3_dep],
  cpp_args: ['-DLUNDUKE_SPACE_VERSION="' + lunduke_space_version + '"'],
  link_args: lunduke_space_link_args,
  win_subsystem: lunduke_space_win_subsystem,
  install: true,
)

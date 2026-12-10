project(
  'lunduke-space',
  'cpp',
  version: '0.1.1',
  default_options: ['cpp_std=c++17', 'warning_level=2'],
  meson_version: '>= 0.60',
)

# Same toolkit as Lunduke City 2: SDL3 for the window, input and audio, and
# cairo for drawing. Every picture is vector lines stroked at run time; the
# text is the game's own stroke font, so Pango is not needed.
lunduke_space_version = meson.project_version()
sdl3_dep = dependency('sdl3', version: '>= 3.2.0')
cairo_dep = dependency('cairo')
thread_dep = dependency('threads')

subdir('src')
subdir('tests')
subdir('tools')

install_data(
  'data/lunduke-space.desktop',
  install_dir: get_option('datadir') / 'applications',
)
install_data(
  'data/com.lunduke.LundukeSpace.metainfo.xml',
  install_dir: get_option('datadir') / 'metainfo',
)
install_data(
  'data/lunduke-space.svg',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
)
# The Debian package installs debian/copyright (DEP-5, pointing at
# /usr/share/common-licenses/GPL-3) instead of the full GPL text.
install_data(
  'README.md',
  install_dir: get_option('datadir') / 'doc' / 'lunduke-space',
)
appstreamcli = find_program('appstreamcli', required: false)
if appstreamcli.found()
  test(
    'metainfo',
    appstreamcli,
    args: ['validate', '--no-net', files('data/com.lunduke.LundukeSpace.metainfo.xml')],
  )
endif

# Unit tests for the game rules and drawing, plus the built game's own
# smoke and UI self-tests (the same modes the windows-smoke CI job runs).
foreach t : ['wrap_collide', 'split_score', 'waves', 'highscores', 'vector_art', 'app_flow', 'render', 'synth', 'crt', 'retro', 'sectors', 'boss', 'look', 'audio', 'modes', 'testpass']
  # crt also links the pre-speed-up filter, kept as the reference for the pixel-diff tests.
  srcs = t == 'crt' ? [t + '.cpp', 'crt_reference.cpp'] : [t + '.cpp']
  exe = executable(t, srcs, dependencies: [lunduke_space_core_dep])
  test(t, exe, timeout: 120)
endforeach

python3 = find_program('python3', required: false)
if python3.found()
  test('vector_only', python3, args: [files('vector_only.py'), meson.project_source_root()])
endif

headless = ['SDL_VIDEODRIVER=dummy', 'SDL_AUDIODRIVER=dummy', 'SDL_RENDER_DRIVER=software']
test('smoke', lunduke_space_exe, env: headless + ['LUNDUKE_SPACE_SMOKE=1'], timeout: 120)
test('ui_test', lunduke_space_exe, env: headless + ['LUNDUKE_SPACE_UI_TEST=1'], timeout: 300)
if python3.found()
  test('steam_input', python3, args: [files('steam_input_test.py'), meson.project_source_root()])
endif

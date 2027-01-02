# vibeos-npu: language, seeing, hearing and speaking models on a phone's own chip, behind a socket (API.md).  arm64 only: the server has one engine for
# each phone it knows and chooses when it starts.
#   server/     the socket, the chat protocol, LFM3's own text, pictures
#   engine/     the models in portable C, integers only
#   speech/     hearing and speaking in portable C, integers only
#   dsp/        the POCO X3 NFC's compute DSP: the engine, and the programs that run on the DSP itself (clang's Hexagon target)
#   convert/    the models as their makers publish them -> the engine's files, on the phone
project('vibeos-npu', 'c', version: '0.1.0', license: 'GPL-3.0-or-later', meson_version: '>= 1.0',
        default_options: ['warning_level=1', 'c_std=gnu11', 'buildtype=release'])

libm = meson.get_compiler('c').find_library('m')
prefix = get_option('prefix')
programs = prefix / 'lib' / 'vibeos-npu' / 'dsp'
tables = prefix / get_option('datadir') / 'vibeos-npu'
libexec = prefix / get_option('libexecdir')
add_project_arguments('-DPROGRAMS="@0@"'.format(programs), '-DTABLES="@0@"'.format(tables),
                      '-DCONVERTER="@0@"'.format(libexec / 'vibeos-npu-convert'), language: 'c')

executable('vibeos-npu', 'server/main.c', 'server/prompt.c', 'server/names.c', 'server/facts.c', 'server/picture.c', 'dsp/engine.c', 'engine/tok.c',
           dependencies: [dependency('gdk-pixbuf-2.0'), libm], install: true, install_dir: libexec)
# the same bits on every phone: no fused multiply-adds
convert = executable('vibeos-npu-convert', 'convert/convert.c', 'convert/hear.c', 'convert/say.c', dependencies: libm, c_args: '-ffp-contract=off', install: true, install_dir: libexec)
install_data('convert/tables/classes.u32', 'convert/tables/order.i32', 'convert/tables/ranges.f64', 'convert/tables/mel.bin', 'convert/tables/hear.f32',
             'convert/tables/say-ru.f64', 'convert/tables/say-en.f64', install_dir: tables)
# what the language model's inside tells, learnt from it on a phone (test/inside/)
install_data('server/lines/order.f32', 'server/lines/truth.f32', install_dir: tables)

clang = find_program('clang')
lld = find_program('ld.lld')
python = find_program('python3')
# all that the DSP's programs are made from: a file missing here means that an old program stays in the phone after a change
made_from = files('dsp/program.sh', 'dsp/hexver.py', 'dsp/mkq4.py', 'dsp/mkq4n.py', 'dsp/two.ld', 'dsp/llm_hvx.h', 'dsp/ops_hvx.h',
                  'engine/draft.c', 'engine/draft.h', 'engine/eye.c', 'engine/eye.h', 'engine/llm.c', 'engine/llm.h', 'engine/ops.c', 'engine/ops.h', 'engine/optest.c',
                  'speech/hear.c', 'speech/hear.h', 'speech/hearfile.h', 'speech/letters.h', 'speech/ops.c', 'speech/ops.h', 'speech/say.c', 'speech/say.h', 'speech/sayfile.h')
foreach name : ['llm', 'hear', 'say']
  custom_target(name, output: 'lib@0@_skel.so'.format(name), depend_files: files('dsp/@0@_skel.c'.format(name)) + made_from,
                command: [files('dsp/program.sh'), clang, lld, python, meson.current_source_dir(), '@PRIVATE_DIR@', name, '@OUTPUT@'],
                install: true, install_dir: programs)
endforeach

install_data('data/vibeos-npu.socket', install_dir: prefix / 'lib' / 'systemd' / 'user')
configure_file(input: 'data/vibeos-npu.service.in', output: 'vibeos-npu.service', configuration: {'path': libexec / 'vibeos-npu'},
               install_dir: prefix / 'lib' / 'systemd' / 'user')
install_data('data/72-vibeos-npu.rules', install_dir: prefix / 'lib' / 'udev' / 'rules.d')

# a chat request as LFM3's own text and back, without a model
# facts out of a table instead of out of the model: a small one from invented things, so the test needs no download
test('facts', find_program('test/facts.sh'), args: [executable('pack-facts', 'tools/facts.c'), executable('test-facts', 'test/test-facts.c', c_args: '-D_GNU_SOURCE'), files('test/facts')])
test('names', executable('test-names', 'test/test-names.c'))
test('prompt', executable('test-prompt', 'test/test-prompt.c', 'server/facts.c', 'engine/tok.c'))
# every operation of the engine against its check sum: the DSP's vector code gives the same bits
test('operations', find_program('test/same.sh'),
     args: [executable('optest', 'engine/optest.c', 'engine/ops.c', dependencies: libm, c_args: '-ffp-contract=off'), files('engine/optest.txt')])

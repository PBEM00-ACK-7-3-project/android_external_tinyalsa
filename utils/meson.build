utils = ['tinyplay', 'tinycap', 'tinymix', 'tinypcminfo', 'tinyhostless']

foreach util : utils
  executable(util, '@0@.c'.format(util),
    include_directories: tinyalsa_includes,
    link_with: tinyalsa,
    install: true)
  if util != 'tinyhostless'
    install_man('@0@.1'.format(util))
  endif
endforeach

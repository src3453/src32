srcs = [
    'sgc.c',
    'sgcdraw.c',
    'sgctext.c',
    'sgcinput.c',
]

xsgc_server = executable(
    'Xsgc',
    srcs,
    include_directories: [
        inc,
        include_directories('../src'),
        include_directories('../../../exa'),
    ],
    dependencies: common_dep,
    link_with: [
        libxserver_main,
        libxserver_exa,
        kdrive,
        libxserver_fb,
        libxserver,
        libxserver_config,
        libxserver_xkb_stubs,
        libxserver_xi_stubs,
    ],
    install: true,
)

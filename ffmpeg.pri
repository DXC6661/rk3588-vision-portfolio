FFMPEG_ROOT = $$PWD/third_party/ffmpeg
INCLUDEPATH += $$FFMPEG_ROOT/include
# Qt 5.13 emits lossy absolute paths under a Chinese workspace; use relative import libs.
FFMPEG_LIB_DIR = $$relative_path($$FFMPEG_ROOT/lib, $$OUT_PWD)
LIBS += $$FFMPEG_LIB_DIR/avformat.lib $$FFMPEG_LIB_DIR/avcodec.lib $$FFMPEG_LIB_DIR/avutil.lib $$FFMPEG_LIB_DIR/swscale.lib
